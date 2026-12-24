// Which programs the cache needs so that no shader waits for a compile. Made-up shaders: no game data.
// node installer/tests/shader_cover.test.js
import { equal, run } from './harness.js';
import { fallbackVariants } from '../shader_cover.js';
import { joinCaches } from '../shaders.js';

const shader = (...inputs) => new TextEncoder().encode(['#version 460', ...[907, ...inputs]
  .map((id) => `#ifndef SPIRV_CROSS_CONSTANT_ID_${id}\n#define SPIRV_CROSS_CONSTANT_ID_${id} 0u\n#endif`), 'void main() {}'].join('\n'));
// A vertex element as the renderer writes it: format number, first word.
const at = (format, word) => 0x80000000 + word * 256 + format;
const line = (name, layout) => `${name} ${Object.entries(layout).map(([id, value]) => `${id}=${value}`).join(',')}`;
const added = (shaders, list) => fallbackVariants(new Map(Object.entries(shaders)), list).sort().join('\n');

await run({
  'a pixel shader no one has met yet gets its plain program': () => {
    equal(added({ ps_A: shader(), ps_B: shader() }, ['ps_A 901=1']), 'ps_A\nps_B');
  },
  'a program the list has is not made twice': () => {
    equal(added({ ps_A: shader(), ps_B: shader() }, ['ps_A', 'ps_B 901=1']), 'ps_B');
  },
  'a vertex shader gets the layouts met with the same inputs': () => {
    const layout = { 1430: at(3, 0), 1435: at(10, 3), 1438: at(2, 5) }, inputs = [1430, 1435, 1438];
    equal(added({ vs_A: shader(...inputs), vs_B: shader(...inputs) }, [line('vs_A', { 932: 5, ...layout })]),
      ['vs_A', line('vs_A', layout), 'vs_B', line('vs_B', layout)].join('\n'));
  },
  'a layout may leave out an input the shader has': () => {
    const layout = { 1430: at(3, 0), 1435: at(10, 3), 1438: at(2, 5) }, inputs = [1430, 1435, 1438, 1442];
    equal(added({ vs_A: shader(...inputs), vs_B: shader(...inputs) }, [line('vs_A', layout)]),
      ['vs_A', 'vs_B', line('vs_B', layout)].join('\n'));
  },
  'a vertex shader that reads fewer inputs gets the layout without the parts it skips': () => {
    const full = { 1430: at(3, 0), 1436: at(15, 3), 1437: at(3, 4), 1438: at(2, 8), 1442: at(2, 10) };
    const fewer = { 1430: at(3, 0), 1436: at(15, 3), 1438: at(2, 4), 1442: at(2, 6) };
    equal(added({ vs_A: shader(1430, 1436, 1437, 1438, 1442), vs_B: shader(1430, 1436, 1438, 1442) }, [line('vs_A', full)]),
      ['vs_A', 'vs_B', line('vs_B', fewer)].join('\n'));
  },
  'no layout where it saves nothing': () => { // the renderer packs only when it needs fewer parts than elements
    const full = { 1430: at(3, 0), 1435: at(10, 3), 1438: at(2, 5) };
    equal(added({ vs_A: shader(1430, 1435, 1438), vs_B: shader(1430, 1438) }, [line('vs_A', full)]), 'vs_A\nvs_B');
  },
  'a vertex shader without inputs gets one program': () => {
    equal(added({ vs_A: shader() }, []), 'vs_A');
  },
  'shaders that share their text are compiled once, listed ones not at all': () => {
    const pixel = shader(), vertex = shader(1430);
    equal(added({ ps_A: pixel, ps_B: pixel, vs_A: vertex, vs_B: vertex }, ['vs_A']), 'ps_A');
  },
  'a program two workers made is in the cache once': () => {
    const cache = (...keys) => new Uint8Array([...new Array(24).fill(7),
      ...keys.flatMap((key) => [key, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, key + 100])]);
    equal(joinCaches([cache(3, 1), cache(2, 3)]).join(), cache(1, 2, 3).join());
  },
});
