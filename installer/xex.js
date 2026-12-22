const RETAIL_KEY = new Uint8Array([0x20, 0xB1, 0x85, 0xA5, 0x9D, 0x28, 0xFD, 0xC3,
  0x40, 0x58, 0x3F, 0xBB, 0x08, 0x96, 0xBF, 0x91]);
const KEY_EXECUTION_INFO = 0x00040006;
const KEY_FILE_FORMAT = 0x000003FF;
const KEY_RESOURCES = 0x000002FF;
const TITLE_IMAGE = 0x8000;

const hex8 = (value) => value.toString(16).toUpperCase().padStart(8, '0');

function invalid(detail) {
  return new Error('The disc executable is not a valid XEX2 file (' + detail + ').');
}

export function readXexHeader(bytes) {
  if (bytes.length < 0x18 || String.fromCharCode(...bytes.subarray(0, 4)) !== 'XEX2') throw invalid('magic');
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const header = {
    headerSize: view.getUint32(8),
    securityOffset: view.getUint32(0x10),
    optional: new Map(),
  };
  const count = view.getUint32(0x14);
  for (let i = 0; i < count; i++) {
    const at = 0x18 + i * 8;
    if (at + 8 > bytes.length) throw invalid('header table');
    header.optional.set(view.getUint32(at), view.getUint32(at + 4));
  }
  const execution = header.optional.get(KEY_EXECUTION_INFO);
  if (execution !== undefined && execution + 16 <= bytes.length) {
    header.mediaId = hex8(view.getUint32(execution));
    header.version = view.getUint32(execution + 4);
    header.titleId = hex8(view.getUint32(execution + 12));
  }
  return header;
}

async function aesCbcDecrypt(keyBytes, data) {
  if (data.length % 16) throw invalid('encrypted size');
  if (!data.length) return new Uint8Array(0);
  const key = await crypto.subtle.importKey('raw', keyBytes, 'AES-CBC', false, ['encrypt', 'decrypt']);
  const last = data.subarray(data.length - 16);
  const pad = new Uint8Array(await crypto.subtle.encrypt({ name: 'AES-CBC', iv: last }, key,
    new Uint8Array(16).fill(16))).subarray(0, 16);
  const padded = new Uint8Array(data.length + 16);
  padded.set(data);
  padded.set(pad, data.length);
  return new Uint8Array(await crypto.subtle.decrypt({ name: 'AES-CBC', iv: new Uint8Array(16) }, key, padded));
}

export async function loadXexImage(bytes) {
  const header = readXexHeader(bytes);
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const format = header.optional.get(KEY_FILE_FORMAT);
  if (format === undefined) throw invalid('no file format header');
  const encryption = view.getUint16(format + 4);
  const compression = view.getUint16(format + 6);
  if (encryption > 1 || compression !== 1) throw invalid('unsupported encryption ' + encryption + ' / compression ' + compression);
  const security = header.securityOffset;
  const imageSize = view.getUint32(security + 4);
  const loadAddress = view.getUint32(security + 0x110);

  let payload = bytes.subarray(header.headerSize);
  if (encryption === 1) {
    const sessionKey = await aesCbcDecrypt(RETAIL_KEY, bytes.subarray(security + 0x150, security + 0x160));
    payload = await aesCbcDecrypt(sessionKey, payload.subarray(0, payload.length & ~15));
  }

  // The image is stored in parts, each followed by zeros that are left out.
  const image = new Uint8Array(imageSize), end = format + view.getUint32(format);
  let from = 0, to = 0;
  for (let at = format + 8; at + 8 <= end; at += 8) {
    const size = view.getUint32(at);
    if (from + size > payload.length || to + size > imageSize) throw invalid('image parts');
    image.set(payload.subarray(from, from + size), to);
    from += size;
    to += size + view.getUint32(at + 4);
  }
  return { header, loadAddress, image };
}

export async function extractTitleIcon(bytes) {
  const { header, loadAddress, image } = await loadXexImage(bytes);
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const resources = header.optional.get(KEY_RESOURCES);
  if (resources === undefined) throw new Error('The disc executable has no resources.');
  const end = resources + view.getUint32(resources);
  for (let at = resources + 4; at + 16 <= end; at += 16) {
    const name = String.fromCharCode(...bytes.subarray(at, at + 8)).replace(/\0+$/u, '');
    if (name !== header.titleId) continue;
    const start = view.getUint32(at + 8) - loadAddress;
    const size = view.getUint32(at + 12);
    if (start < 0 || start + size > image.length) break;
    const xdbf = new DataView(image.buffer, image.byteOffset + start, size);
    if (xdbf.getUint32(0) !== 0x58444246) break;
    const entryMax = xdbf.getUint32(8);
    const entryCount = xdbf.getUint32(12);
    const freeMax = xdbf.getUint32(16);
    const data = 0x18 + entryMax * 18 + freeMax * 8;
    for (let i = 0; i < entryCount; i++) {
      const entry = 0x18 + i * 18;
      const namespace = xdbf.getUint16(entry);
      const id = xdbf.getBigUint64(entry + 2);
      if (namespace !== 2 || id !== BigInt(TITLE_IMAGE)) continue;
      const offset = data + xdbf.getUint32(entry + 10);
      const length = xdbf.getUint32(entry + 14);
      if (offset + length > size) break;
      return image.slice(start + offset, start + offset + length);
    }
    break;
  }
  throw new Error('The game icon was not found in the disc executable.');
}
