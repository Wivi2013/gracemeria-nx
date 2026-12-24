// The programs the prepared list lacks but a draw can wait for. A shader's special versions compile in the background
// while the draw uses its plain one (app/thirdparty/plume/plume_deko3d.cpp, genericDrops), so the game only stops when
// the plain one is missing. For a pixel shader that is the program without constants. A vertex shader's also depends on
// how its inputs lie in memory: those layouts come from the listed shaders that read the same inputs, or more.

const FIRST = 1430, LAST = 1461; // the constants that place a vertex input: 0x80000000 | word << 8 | format
const WORDS = [0, 1, 2, 3, 4, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1]; // of each format
const isInput = (id) => id >= FIRST && id <= LAST;
const write = (layout) => layout.map(([id, value]) => `${id}=${value}`).join(',');

// The same vertices for a shader that reads only the inputs in `wanted`: the four-word parts it skips are left out.
// Null where that needs as many parts as inputs, which the renderer does not pack.
function without(layout, wanted) {
  const inputs = layout.filter(([id]) => wanted.has(id))
    .map(([id, value]) => ({ id, format: value & 0xFF, word: (value >>> 8) & 0x7FFFFF }));
  const parts = new Set();
  for (const { format, word } of inputs) {
    for (let w = word; w < word + WORDS[format]; w++) parts.add(w >> 2);
  }
  if (parts.size >= inputs.length) return null;
  const order = [...parts].sort((a, b) => a - b);
  return inputs.map(({ id, format, word }) => [id, 0x80000000 + (order.indexOf(word >> 2) * 4 + (word & 3)) * 256 + format]);
}

// `glsl`: Map name (vs_<hash>, ps_<hash>) -> the finished GLSL's bytes. `list`: the prepared list's lines.
// Returns the lines to compile as well, one for the shaders that share their text (the same bytes object).
export function fallbackVariants(glsl, list) {
  const decoder = new TextDecoder(), lines = [], inputs = new Map();
  for (const [name, bytes] of glsl) {
    if (name.startsWith('ps_')) { lines.push(name); continue; }
    const ids = [...decoder.decode(bytes).matchAll(/#define SPIRV_CROSS_CONSTANT_ID_(\d+)/g)].map(([, id]) => Number(id));
    inputs.set(name, new Set(ids.filter(isInput).sort((a, b) => a - b)));
  }
  const key = (name) => [...inputs.get(name)].join();
  const met = new Map(), layouts = new Map(); // the inputs a shader reads -> the layouts, by their text
  const learn = (into, layout) => { if (!met.has(into)) met.set(into, new Map()); met.get(into).set(write(layout), layout); };
  for (const line of list) {
    const [name, constants = ''] = line.split(' ');
    const layout = constants.split(',').map((pair) => pair.split('=').map(Number)).filter(([id]) => isInput(id));
    if (layout.length && inputs.has(name)) learn(key(name), layout);
  }
  const all = [...met.values()].flatMap((found) => [...found.values()]);
  for (const [name, wanted] of inputs) {
    lines.push(name);
    if (!layouts.has(key(name))) {
      const found = new Set(met.get(key(name))?.keys());
      for (const layout of all) {
        const ids = new Set(layout.map(([id]) => id));
        const fewer = [...wanted].every((id) => ids.has(id)) && without(layout, wanted);
        if (fewer) found.add(write(fewer));
      }
      layouts.set(key(name), found);
    }
    for (const layout of layouts.get(key(name))) lines.push(`${name} ${layout}`);
  }
  const done = new Map(); // text -> the constants it is compiled with
  const isNew = (line) => {
    const [name, constants = ''] = line.split(' '), text = glsl.get(name);
    if (!done.has(text)) done.set(text, new Set());
    return !done.get(text).has(constants) && done.get(text).add(constants);
  };
  list.forEach(isNew);
  return lines.filter(isNew);
}
