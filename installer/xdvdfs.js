const SECTOR = 0x800;
const MAGIC = 'MICROSOFT*XBOX*MEDIA';
const PARTITION_OFFSETS = [0x0, 0xFD90000, 0x2080000, 0x18300000, 0x89D80000];
const SKIP_DIRS = ['/$SystemUpdate'];

async function readBytes(file, offset, length) {
  return new Uint8Array(await file.slice(offset, offset + length).arrayBuffer());
}

export async function findPartition(file) {
  for (const base of PARTITION_OFFSETS) {
    const at = base + 32 * SECTOR;
    if (at + 28 > file.size) continue;
    const head = await readBytes(file, at, 28);
    if (String.fromCharCode(...head.subarray(0, 20)) === MAGIC) {
      const view = new DataView(head.buffer);
      return { base, rootSector: view.getUint32(20, true), rootSize: view.getUint32(24, true) };
    }
  }
  return null;
}

async function walk(file, base, sector, dirSize, path, out, depth, visited) {
  if (depth > 32) throw new Error('The disc image has a directory loop.');
  const offset = base + sector * SECTOR;
  if (!dirSize || dirSize > (8 << 20) || offset + dirSize > file.size || visited.has(offset)) {
    throw new Error('The disc image has an invalid directory table.');
  }
  visited.add(offset);
  const data = await readBytes(file, offset, dirSize);
  const view = new DataView(data.buffer);
  const stack = [0];
  const seen = new Set();
  while (stack.length) {
    const entry = stack.pop();
    if (seen.has(entry)) continue;
    seen.add(entry);
    const off = entry * 4;
    if (off + 14 > data.length) throw new Error('The disc directory is truncated.');
    const left = view.getUint16(off, true);
    if (left === 0xFFFF) continue;
    const right = view.getUint16(off + 2, true);
    const sec = view.getUint32(off + 4, true);
    const size = view.getUint32(off + 8, true);
    const attr = data[off + 12];
    const nameLen = data[off + 13];
    if (!nameLen || off + 14 + nameLen > data.length) throw new Error('The disc directory has a truncated name.');
    const name = String.fromCharCode(...data.subarray(off + 14, off + 14 + nameLen));
    if (name.includes('/') || name.includes(String.fromCharCode(92))) throw new Error('The disc contains an invalid filename.');
    const full = `${path}/${name}`;
    if (attr & 0x10) {
      if (size && !SKIP_DIRS.includes(full)) await walk(file, base, sec, size, full, out, depth + 1, visited);
    } else {
      if (base + sec * SECTOR + size > file.size) throw new Error('The disc image is incomplete.');
      out.push({ path: full, offset: base + sec * SECTOR, size });
    }
    if (left) stack.push(left);
    if (right) stack.push(right);
  }
}

export async function listFiles(file) {
  const part = await findPartition(file);
  if (!part) return null;
  const out = [];
  await walk(file, part.base, part.rootSector, part.rootSize, '', out, 0, new Set());
  out.sort((a, b) => (a.path < b.path ? -1 : a.path > b.path ? 1 : 0));
  return out;
}

export async function readFile(file, entry) {
  return readBytes(file, entry.offset, entry.size);
}

export function xexTitleId(bytes) {
  if (bytes.length < 0x18 || String.fromCharCode(...bytes.subarray(0, 4)) !== 'XEX2') return null;
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const count = view.getUint32(0x14, false);
  for (let i = 0; i < count && 0x18 + i * 8 + 8 <= bytes.length; i++) {
    const key = view.getUint32(0x18 + i * 8, false);
    const value = view.getUint32(0x18 + i * 8 + 4, false);
    if (key === 0x00040006 && value + 16 <= bytes.length) return view.getUint32(value + 12, false);
  }
  return null;
}

export async function* chunks(file, offset, size, chunkSize = 8 << 20) {
  let done = 0;
  while (done < size) {
    const n = Math.min(chunkSize, size - done);
    const part = await readBytes(file, offset + done, n);
    if (part.length !== n) throw new Error('The disc image ended early: it may be incomplete.');
    yield part;
    done += n;
  }
}
