// The Switch program file: devkitPro's nacptool --create and elf2nro, byte for byte.

const NACP_SIZE = 0x4000;
const LANGUAGES = 12;
const PAGE = 0x1000;
const NRO_START = 0x10;
const ICON_OFFSET = 0x38;

function putText(target, offset, room, text) {
  const bytes = new TextEncoder().encode(text);
  if (bytes.length >= room) throw new Error(`"${text.slice(0, 40)}" is too long for the program's metadata`);
  target.set(bytes, offset);
}

export function makeNacp({ title, author, version }) {
  const nacp = new Uint8Array(NACP_SIZE);
  for (let i = 0; i < LANGUAGES; i++) {
    putText(nacp, i * 0x300, 0x200, title);
    putText(nacp, i * 0x300 + 0x200, 0x100, author);
  }
  const view = new DataView(nacp.buffer);
  nacp[0x3025] = 1;
  view.setUint32(0x302c, 0xbff, true); // supported languages
  nacp[0x3036] = 1;
  nacp.fill(0xff, 0x3040, 0x3060); // age ratings: none, except these
  nacp.set([12, 255, 255, 10, 255, 12, 12, 12, 12, 12, 13, 13], 0x3040);
  putText(nacp, 0x3060, 0x10, version);
  view.setUint32(0x3080, 0x03e00000, true); // user save data, 62 MB
  view.setUint32(0x3088, 0x00180000, true); // and its journal
  view.setUint16(0x30f0, 0x0102, true);
  return nacp;
}

const pages = (size) => Math.ceil(size / PAGE) * PAGE;

export function makeNro(elf, nacp, icon) {
  const view = new DataView(elf.buffer, elf.byteOffset, elf.byteLength);
  if (elf.length < 0x40 || view.getUint32(0) !== 0x7f454c46 || elf[4] !== 2 || view.getUint16(0x12, true) !== 183) {
    throw new Error('not an AArch64 ELF');
  }
  const segments = [];
  const headers = Number(view.getBigUint64(0x20, true));
  for (let i = 0; i < view.getUint16(0x38, true); i++) {
    const at = headers + i * view.getUint16(0x36, true);
    const type = view.getUint32(at, true);
    const [offset, address, , fileSize, memorySize] =
      [8, 16, 24, 32, 40].map((field) => Number(view.getBigUint64(at + field, true)));
    if (type === 1) segments.push({ offset, address, fileSize, memorySize });
  }
  if (segments.length !== 3) throw new Error(`the program has ${segments.length} loaded parts instead of 3`);

  const [, , data] = segments;
  const size = data.address + pages(data.fileSize);
  const asset = new Uint8Array(ICON_OFFSET);
  const assetView = new DataView(asset.buffer);
  assetView.setUint32(0, 0x41534554); // ASET
  let next = ICON_OFFSET;
  [icon, nacp].forEach((part, index) => {
    if (!part) return;
    assetView.setBigUint64(8 + index * 16, BigInt(next), true);
    assetView.setBigUint64(16 + index * 16, BigInt(part.length), true);
    next += part.length;
  });

  const nro = new Uint8Array(size + next);
  for (const part of segments) nro.set(elf.subarray(part.offset, part.offset + part.fileSize), part.address);
  const header = new DataView(nro.buffer, NRO_START, 0x70);
  nro.fill(0, NRO_START, 0x80);
  header.setUint32(0, 0x4e524f30); // NRO0
  header.setUint32(8, size, true);
  segments.forEach((part, index) => {
    header.setUint32(0x10 + index * 8, part.address, true);
    header.setUint32(0x14 + index * 8, pages(part.fileSize), true);
  });
  header.setUint32(0x28, pages(data.memorySize) - pages(data.fileSize), true);
  const buildId = findBuildId(elf, view);
  if (buildId) nro.set(buildId.subarray(0, 0x20), 0x40);
  nro.set(asset, size);
  if (icon) nro.set(icon, size + ICON_OFFSET);
  if (nacp) nro.set(nacp, nro.length - nacp.length);
  return nro;
}

function findBuildId(elf, view) {
  const sections = Number(view.getBigUint64(0x28, true));
  for (let i = 0; i < view.getUint16(0x3c, true); i++) {
    const section = sections + i * view.getUint16(0x3a, true);
    if (view.getUint32(section + 4, true) !== 7) continue; // notes
    const start = Number(view.getBigUint64(section + 0x18, true));
    const end = start + Number(view.getBigUint64(section + 0x20, true));
    for (let at = start; at + 12 <= end;) {
      const [name, length, type] = [0, 4, 8].map((field) => view.getUint32(at + field, true));
      const value = at + 12 + ((name + 3) & ~3);
      if (type === 3) return elf.subarray(value, value + length);
      at = value + ((length + 3) & ~3);
    }
  }
  return null;
}
