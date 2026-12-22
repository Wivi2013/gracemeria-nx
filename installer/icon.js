// The menu icon: the player's own picture, in place of the one the build took from the disc.

const SIZE = 256;
const HEADER = 0x38;

function canvasOf(size) {
  const canvas = new OffscreenCanvas(size, size), context = canvas.getContext('2d');
  context.imageSmoothingQuality = 'high';
  return { canvas, context };
}

// The middle of the picture as a 256x256 JPEG. `small`: it had to be scaled up. `cropped`: it was not square.
export async function customIcon(file) {
  let bitmap;
  try {
    bitmap = await createImageBitmap(file);
  } catch {
    throw new Error(file.name + ' is not an image this browser can read. Use a PNG or JPEG.');
  }
  const { width, height } = bitmap, side = Math.min(width, height);
  let { canvas: source, context } = canvasOf(side);
  context.drawImage(bitmap, (width - side) / 2, (height - side) / 2, side, side, 0, 0, side, side);
  bitmap.close();
  // Halving step by step keeps the detail that one large reduction loses.
  while (source.width >= SIZE * 2) {
    const half = canvasOf(Math.max(SIZE, Math.round(source.width / 2)));
    half.context.drawImage(source, 0, 0, half.canvas.width, half.canvas.height);
    source = half.canvas;
  }
  const { canvas, context: final } = canvasOf(SIZE);
  final.fillStyle = '#000';
  final.fillRect(0, 0, SIZE, SIZE);
  final.drawImage(source, 0, 0, SIZE, SIZE);
  const blob = await canvas.convertToBlob({ type: 'image/jpeg', quality: 0.95 });
  return { jpeg: new Uint8Array(await blob.arrayBuffer()), width, height, small: side < SIZE, cropped: width !== height };
}

// `nro` (nro_build.js makeNro's) with `jpeg` as its icon: the program and its metadata stay as they are.
export function withIcon(nro, jpeg) {
  const damaged = () => new Error('The built ac6.nro is damaged.');
  const text = (at) => String.fromCharCode(...nro.subarray(at, at + 4));
  const view = new DataView(nro.buffer, nro.byteOffset, nro.byteLength);
  if (nro.length < 0x80 || text(0x10) !== 'NRO0') throw damaged();
  const program = view.getUint32(0x18, true);
  if (program + HEADER > nro.length || text(program) !== 'ASET') throw damaged();
  const at = Number(view.getBigUint64(program + 0x18, true)), length = Number(view.getBigUint64(program + 0x20, true));
  if (program + at + length > nro.length) throw damaged();
  const metadata = nro.subarray(program + at, program + at + length);

  const out = new Uint8Array(program + HEADER + jpeg.length + length);
  out.set(nro.subarray(0, program + HEADER));
  const header = new DataView(out.buffer, program);
  [HEADER, jpeg.length, HEADER + jpeg.length, length].forEach((value, i) => header.setBigUint64(8 + i * 8, BigInt(value), true));
  out.set(jpeg, program + HEADER);
  out.set(metadata, program + HEADER + jpeg.length);
  return out;
}
