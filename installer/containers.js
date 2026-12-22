// The Xbox 360 shaders stored in a file, found by their header (tools/renut_shader_dump.py, find_shader_headers).

export function findShaders(data) {
  const view = new DataView(data.buffer, data.byteOffset, data.length), found = [];
  for (let at = 0; at + 0x24 <= data.length; at += 4) {
    if (data[at] !== 0x10 || data[at + 1] !== 0x2a || data[at + 2] !== 0x11) continue;
    const field = (offset) => view.getUint32(at + offset);
    const virtual = field(4), physical = field(8), shader = field(0x18);
    if (virtual < 0x24 || virtual >= 0x10000 || physical === 0 || physical >= 0x100000) continue;
    if (at + virtual + physical > data.length || field(0x10) >= virtual || field(0x14) >= virtual) continue;
    if (shader < 0x24 || shader >= virtual - 8 || field(shader) + field(shader + 4) !== physical) continue;
    found.push(data.subarray(at, at + virtual + physical));
  }
  return found;
}

// Every shader of the files once, by its bytes.
export async function distinctShaders(files) {
  const shaders = new Map();
  for (const shader of files.flatMap(findShaders)) {
    const digest = new Uint32Array(await crypto.subtle.digest('SHA-256', shader)).join();
    if (!shaders.has(digest)) shaders.set(digest, shader);
  }
  return [...shaders.values()];
}
