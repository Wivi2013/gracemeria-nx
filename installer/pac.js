// The game's archives: DATA.TBL lists the files in DATA00.PAC and DATA01.PAC. A file is XORed with an 8-byte key, made
// of two words of pi in binary and chosen by the file's number, and below that it is raw Deflate or stored.
import { inflate } from './build/unzip.js';

const WORD = 32n;

// 32-bit words of the arctangent series as the game computes it: every division is truncated.
function arctangent(x, words) {
  let term = (1n << (WORD * BigInt(words - 1))) / x, sum = term;
  for (let k = 3n, sign = -1n; ; k += 2n, sign = -sign) {
    term /= x * x;
    if (term / k === 0n) return sum;
    sum += sign * (term / k);
  }
}

export function fileKey(index) {
  const n = index & 255, words = 2 * n + 5;
  const pi = (4n * arctangent(5n, words) - arctangent(239n, words)) * 4n;
  const word = (i) => Number((pi >> (WORD * BigInt(words - 1 - i))) & 0xffffffffn);
  const key = new Uint8Array(8), view = new DataView(key.buffer);
  view.setUint32(0, word(2 * n + 2));
  view.setUint32(4, word(2 * n + 3));
  return key;
}

// `read(archive, offset, length)` resolves to bytes of DATA<archive>.PAC.
export async function packedFile(table, read, index) {
  const view = new DataView(table.buffer, table.byteOffset, table.length), at = 8 + 16 * index;
  const archive = view.getUint8(at), mode = view.getInt8(at + 1), size = view.getUint32(at + 12);
  const data = (await read(archive, view.getUint32(at + 4), view.getUint32(at + 8))).slice();
  const key = fileKey(index);
  for (let i = 0; i < data.length; i++) data[i] ^= key[i & 7];
  const file = mode === 1 ? await inflate(data) : data;
  if (file.length !== size) throw new Error(`file ${index} of the disc's archives has ${file.length} bytes instead of ${size}`);
  return file;
}
