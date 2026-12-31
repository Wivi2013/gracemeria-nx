const BLOCK = 0x1000;
const HASHES_PER_TABLE = 0xAA;
const LEVEL_BASES = [0xAA, 0x70E4, 0x4AF768];
export const CONTENT_MARKETPLACE = 0x00000002;
export const CONTENT_TITLE_UPDATE = 0x000B0000;

async function slice(file, start, end) {
  return new Uint8Array(await file.slice(start, end).arrayBuffer());
}

export async function readStfsHeader(file) {
  const h = await slice(file, 0, 0x971A);
  const magic = String.fromCharCode(...h.subarray(0, 4));
  if (!['CON ', 'LIVE', 'PIRS'].includes(magic) || h.length < 0x971A) return null;
  const view = new DataView(h.buffer);
  const name = new TextDecoder('utf-16be').decode(h.subarray(0x411, 0x511)).split('\0')[0];
  return {
    magic,
    headerSize: view.getUint32(0x340),
    contentType: view.getUint32(0x344),
    titleId: view.getUint32(0x360),
    mediaId: view.getUint32(0x354).toString(16).toUpperCase().padStart(8, '0'),
    svod: h[0x3A9] !== 0,
    displayName: name,
    volume: h.subarray(0x379, 0x379 + 0x24),
  };
}

// Where a package's blocks and the tables of their SHA-1 hashes are, in blocks after the header.
function layout(header) {
  const singleTables = Boolean(header.volume[2] & 1);
  const tablesPerLevel = singleTables ? 1 : 2;
  const base = (header.headerSize + BLOCK - 1) & ~(BLOCK - 1);
  const backing = (block) => {
    let out = block;
    for (const level of LEVEL_BASES) {
      out += Math.floor((block + level) / level) * tablesPerLevel;
      if (block < level) break;
    }
    return out;
  };
  const hashBlock = (block) => {
    if (block < HASHES_PER_TABLE) return 0;
    let num = Math.floor(block / HASHES_PER_TABLE) * (singleTables ? 0xAB : 0xAC);
    num += (Math.floor(block / 0x70E4) + 1) * tablesPerLevel;
    return block < 0x70E4 ? num : num + tablesPerLevel;
  };
  return { singleTables, base, backing, hashBlock };
}

// Whether every block matches the hash the package holds for it. Packages as sold have one set of tables; others are not checked.
export async function stfsIntact(file, header) {
  const { singleTables, base, backing, hashBlock } = layout(header);
  if (header.svod || !singleTables) return true;
  const count = new DataView(header.volume.buffer, header.volume.byteOffset).getUint32(0x1C);
  for (let first = 0; first < count; first += HASHES_PER_TABLE) {
    const blocks = Math.min(HASHES_PER_TABLE, count - first);
    const tableAt = base + hashBlock(first) * BLOCK, dataAt = base + backing(first) * BLOCK;
    const [table, data] = await Promise.all([slice(file, tableAt, tableAt + BLOCK), slice(file, dataAt, dataAt + blocks * BLOCK)]);
    if (table.length < BLOCK || data.length < blocks * BLOCK) return false;
    const good = await Promise.all(Array.from({ length: blocks }, async (_, i) => {
      const hash = new Uint8Array(await crypto.subtle.digest('SHA-1', data.subarray(i * BLOCK, (i + 1) * BLOCK)));
      return hash.every((value, at) => value === table[i * 0x18 + at]);
    }));
    if (good.includes(false)) return false;
  }
  return true;
}

// Damage seen in copies of a package that players have: bits that flipped ([byte, bit] from the offset of a block).
const KNOWN_DAMAGE = [
  // AIRCRAFT DATA PACK08: one block of the Su-47 GRABACR EMBLEM.
  { offset: 7561216, flips: [[66, 1], [194, 1], [258, 1], [274, 1], [514, 1], [658, 1], [738, 2], [1362, 1], [1378, 2],
    [1442, 2], [3554, 2], [3618, 2], [3842, 1], [4002, 2]] },
];

// The package with its bits put back, or null. Only a package that then matches all its own hashes counts as repaired.
export async function repairStfs(file, header, known = KNOWN_DAMAGE) {
  for (const { offset, flips } of known) {
    const block = await slice(file, offset, offset + BLOCK);
    if (block.length < BLOCK) continue;
    for (const [at, bit] of flips) block[at] ^= 1 << bit;
    const repaired = new Blob([file.slice(0, offset), block, file.slice(offset + BLOCK)]);
    if (await stfsIntact(repaired, header)) return repaired;
  }
  return null;
}

export async function readStfsFiles(file) {
  const header = await readStfsHeader(file);
  if (!header) throw new Error(file.name + ' is not an Xbox 360 package.');
  if (header.svod) throw new Error(file.name + ' is an SVOD package, which is not supported.');
  const data = new Uint8Array(await file.arrayBuffer());
  const volume = new DataView(header.volume.buffer, header.volume.byteOffset, header.volume.byteLength);
  const { singleTables, base, backing, hashBlock } = layout(header);
  const tableBlocks = volume.getUint16(3, true);
  const tableStart = header.volume[5] | (header.volume[6] << 8) | (header.volume[7] << 16);

  const readBlock = (block) => {
    const at = base + backing(block) * BLOCK;
    if (at + BLOCK > data.length && at >= data.length) throw new Error(file.name + ' is truncated.');
    return data.subarray(at, at + BLOCK);
  };
  const nextBlock = (block) => {
    if (!singleTables) throw new Error(file.name + ' uses an unsupported fragmented layout.');
    const at = base + hashBlock(block) * BLOCK + (block % HASHES_PER_TABLE) * 0x18 + 0x15;
    return (data[at] << 16) | (data[at + 1] << 8) | data[at + 2];
  };
  function* blocks(start, count, contiguous) {
    let block = start;
    for (let i = 0; i < count; i++) {
      yield block;
      block = contiguous ? block + 1 : nextBlock(block);
    }
  }

  const table = [];
  for (const block of blocks(tableStart, tableBlocks, false)) table.push(readBlock(block));
  const entries = [];
  for (const raw of table) {
    for (let i = 0; i + 0x40 <= raw.length; i += 0x40) {
      const e = raw.subarray(i, i + 0x40);
      const flags = e[0x28];
      const nameLength = flags & 0x3F;
      if (!nameLength) break;
      const view = new DataView(e.buffer, e.byteOffset, 0x40);
      entries.push({
        name: String.fromCharCode(...e.subarray(0, nameLength)),
        directory: Boolean(flags & 0x80),
        contiguous: Boolean(flags & 0x40),
        blocks: e[0x29] | (e[0x2A] << 8) | (e[0x2B] << 16),
        start: e[0x2F] | (e[0x30] << 8) | (e[0x31] << 16),
        parent: view.getInt16(0x32),
        size: view.getUint32(0x34),
      });
    }
  }
  const files = new Map();
  for (const entry of entries) {
    if (entry.directory) continue;
    if (entry.parent !== -1) throw new Error(file.name + ' contains folders, which a title update does not.');
    const out = new Uint8Array(entry.size);
    let done = 0;
    for (const block of blocks(entry.start, entry.blocks, entry.contiguous)) {
      if (done >= entry.size) break;
      const part = readBlock(block).subarray(0, Math.min(BLOCK, entry.size - done));
      out.set(part, done);
      done += part.length;
    }
    if (done !== entry.size) throw new Error(file.name + ': ' + entry.name + ' is incomplete.');
    files.set(entry.name, out);
  }
  return { header, files };
}
