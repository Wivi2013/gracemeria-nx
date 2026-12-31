import { chunks, listFiles, readFile } from './xdvdfs.js';
import { ZipWriter } from './zip64.js';
import { readXexHeader } from './xex.js';
import { CONTENT_MARKETPLACE, CONTENT_TITLE_UPDATE, readStfsFiles, readStfsHeader, repairStfs, stfsIntact } from './stfs.js';

export const ROOT = 'switch/gracemeria-nx/';
const TITLE_ID = 0x4E4D07D1;
// The discs the port is made for. xex: SHA-256 of the disc's default.xex, xexp: of the one in its title update 2.
export const EDITIONS = {
  us: { id: 'us', name: 'USA', mediaId: '531C30BE',
    xex: '6eefba42cdfe9121207e534d8d290009c98b1a8c60ae5334a33a4f15167cbbbc',
    xexp: 'a1921839a1e15f4bc81666705dda51b8b8d7d1cd55965eaaf8f6e66fe9956dc7' },
  eu: { id: 'eu', name: 'Europe', mediaId: '36D871BC',
    xex: 'da24e4186717198547a71782c9dc00ecad77a93ebae7569c1666b7b856b7cd17',
    xexp: '94ab47cbd0d7d88d0d3c5e7dfca9b7de25ee5f570c6ce352d433f89bb1254867' },
};
const editionName = (mediaId) => {
  const edition = Object.values(EDITIONS).find((one) => one.mediaId === mediaId);
  return mediaId + (edition ? ' (' + edition.name + ')' : '');
};
const REQUIRED = ['data.tbl', 'data00.pac', 'data01.pac'];

function validatePath(path) {
  for (const part of path.split('/')) {
    if (!part || /[<>:"\\|?*\u0000-\u001f\u007f]/u.test(part) || /[. ]$/u.test(part) ||
        /^(con|prn|aux|nul|com[1-9]|lpt[1-9])(?:\.|$)/iu.test(part)) {
      throw new Error('The file name ' + path + ' cannot be written to an SD card.');
    }
  }
  return path;
}

function fileEntry(path, file, offset = 0, size = file.size) {
  return { path: ROOT + path, size, read: () => chunks(file, offset, size) };
}

export function bytesEntry(path, bytes) {
  return { path: ROOT + path, size: bytes.length, read: async function* read() { yield bytes; } };
}

async function sha256(bytes) {
  const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
  return Array.from(digest, (b) => b.toString(16).padStart(2, '0')).join('');
}

export async function readDisc(file) {
  const files = await listFiles(file);
  if (!files) throw new Error('This is not an Xbox 360 disc image.');
  const xexItem = files.find((item) => item.path.toLowerCase() === '/default.xex');
  if (!xexItem) throw new Error('This disc image has no game executable.');
  const xex = await readFile(file, xexItem);
  let header;
  try {
    header = readXexHeader(xex);
  } catch {
    throw new Error('The disc executable could not be read.');
  }
  if (header.titleId !== TITLE_ID.toString(16).toUpperCase()) {
    throw new Error('This is not Ace Combat 6 (title ID ' + (header.titleId ?? 'unknown') + ').');
  }
  const digest = await sha256(xex), edition = Object.values(EDITIONS).find((one) => one.xex === digest);
  if (!edition) {
    throw new Error('This is Ace Combat 6, but not a disc version the port is made for (USA or Europe).');
  }
  const entries = [];
  const names = new Set();
  for (const item of files) {
    const path = validatePath(item.path.slice(1));
    const key = path.toLowerCase();
    if (names.has(key)) throw new Error('The disc image contains conflicting filenames.');
    names.add(key);
    entries.push(fileEntry('game_root/' + path, file, item.offset, item.size));
  }
  for (const name of REQUIRED) {
    if (!names.has(name)) throw new Error('The disc image is missing ' + name.toUpperCase() + '.');
  }
  const size = entries.reduce((sum, item) => sum + item.size, 0);
  const itemOf = (name) => files.find((item) => item.path.toLowerCase() === '/' + name);
  // For the shaders (pac.js): a part of DATA00.PAC or DATA01.PAC.
  const readPac = async (archive, offset, length) => {
    const item = itemOf('data0' + archive + '.pac');
    if (!item || offset + length > item.size) throw new Error('DATA0' + archive + '.PAC on the disc is incomplete.');
    return readFile(file, { offset: item.offset + offset, size: length });
  };
  return { entries, edition, xex, table: await readFile(file, itemOf('data.tbl')), readPac, mediaId: header.mediaId, size };
}

export async function readTitleUpdate(file, disc) {
  const header = await readStfsHeader(file);
  if (!header || header.titleId !== TITLE_ID || header.contentType !== CONTENT_TITLE_UPDATE) {
    throw new Error(file.name + ' is not an Ace Combat 6 title update package.');
  }
  if (disc && header.mediaId !== disc.mediaId) {
    throw new Error('This title update is for media ID ' + editionName(header.mediaId) + '. Your disc is media ID ' +
      editionName(disc.mediaId) + '.');
  }
  const { files } = await readStfsFiles(file);
  const names = [...files.keys()];
  if (names.length !== 1 || names[0].toLowerCase() !== 'default.xexp') {
    throw new Error('This is not the title update the port is made for (it contains ' + names.join(', ') + ').');
  }
  const xexp = files.get(names[0]);
  const digest = await sha256(xexp);
  if (disc ? digest !== disc.edition.xexp : !Object.values(EDITIONS).some((one) => one.xexp === digest)) {
    throw new Error('This is a different Ace Combat 6 title update. The port needs title update 2 (v2.0.8).');
  }
  return { entries: [bytesEntry('update/default.xexp', xexp)], xexp, mediaId: header.mediaId };
}

// The packages stay as they are, except for known damage, which is repaired: the port installs them from dlc when it starts.
export async function readDlc(files, knownDamage) {
  const names = new Set(), damaged = [];
  const entries = await Promise.all(files.map(async (file) => {
    const header = await readStfsHeader(file);
    if (!header || header.titleId !== TITLE_ID || header.contentType !== CONTENT_MARKETPLACE) {
      throw new Error(file.name + ' is not an Ace Combat 6 DLC package.');
    }
    const key = validatePath(file.name).toLowerCase();
    if (names.has(key)) throw new Error('Two DLC packages are named ' + file.name + '.');
    names.add(key);
    if (await stfsIntact(file, header)) return fileEntry('dlc/' + file.name, file);
    const repaired = await repairStfs(file, header, knownDamage);
    if (repaired) return { ...fileEntry('dlc/' + file.name, repaired), repaired: header.displayName };
    damaged.push(header.displayName + ' (' + file.name + ')');
    return null;
  }));
  if (damaged.length) {
    throw new Error(damaged.join(', ') + (damaged.length > 1 ? ' are' : ' is') +
      ' damaged, and the game can freeze on it. Get a clean copy, or leave it out.');
  }
  return entries;
}

export async function writeZip(entries, write, signal, onFile, onBytes) {
  const zip = new ZipWriter((data) => {
    signal.throwIfAborted();
    return write(data);
  });
  for (const item of entries) {
    onFile(item.path);
    if (item.directory) await zip.addDirectory(item.path);
    else await zip.addFile(item.path, item.size, item.read(), onBytes);
  }
  await zip.finish();
}

export async function writeDirectory(entries, root, signal, onFile, onBytes) {
  const folders = new Map([['', root]]);
  for (const item of entries) {
    signal.throwIfAborted();
    onFile(item.path);
    const parts = item.path.split('/');
    const name = item.directory ? null : parts.pop();
    let path = '';
    let folder = root;
    for (const part of parts) {
      path += '/' + part;
      if (!folders.has(path)) folders.set(path, await folder.getDirectoryHandle(part, { create: true }));
      folder = folders.get(path);
    }
    if (item.directory) continue;
    const handle = await folder.getFileHandle(name, { create: true });
    const writer = await handle.createWritable();
    try {
      for await (const data of item.read()) {
        signal.throwIfAborted();
        await writer.write(data);
        onBytes(data.length);
      }
      signal.throwIfAborted();
      await writer.close();
    } catch (error) {
      await writer.abort().catch(() => {});
      throw error;
    }
  }
}
