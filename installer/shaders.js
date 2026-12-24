// The game's Xbox 360 shaders -> the Vulkan GLSL that the Python passes (tools/deko3d_glsl*.py) take, with the same
// tools and options as the developer build: XenosRecomp with DXC inside, then SPIRV-Cross.

import { start } from './build/tool.js';

const HEADER = '/shader_common.h';
const CROSS_OPTIONS = ['--version', '460', '--vulkan-semantics', '--relax-nan-checks'];

function putShaders(FS, shaders) {
  FS.mkdirTree('/in');
  for (const [name, bytes] of shaders) FS.writeFile(`/in/${name}.bin`, bytes);
}

// `shaders`: the containers, a list. Resolves to {table, groups}: the renderer's table of every shader
// (shader_cache_switch.cpp's text), and the shaders that translate to the same program, as {shader, names} with one of
// them and all their names (vs_<hash>, ps_<hash>). More than half are copies that differ only in data the program ignores.
export async function describeShaders(tool, shaders, header) {
  const { FS, run } = await start(tool, 'xenos-recomp',
    { environment: { BANJO_HLSL_DUMP_ONLY: '1', BANJO_HLSL_DUMP_ALL: '1', XENOS_RECOMP_HLSL_DUMP: '/hlsl' } });
  FS.mkdirTree('/hlsl');
  putShaders(FS, new Map(shaders.entries()));
  FS.writeFile(HEADER, header);
  run(['/in', '/table.cpp', HEADER]);
  const groups = new Map();
  shaders.forEach((shader, i) => {
    const text = FS.readFile(`/hlsl/${i}.hlsl`, { encoding: 'utf8' });
    FS.unlink(`/hlsl/${i}.hlsl`);
    const [, kind, hash] = /^\/\/ (pixel|vertex) shader {2}hash=0x([0-9A-F]{16}) /.exec(text);
    const program = kind + text.slice(text.indexOf('\n'));
    if (!groups.has(program)) groups.set(program, { shader, names: [] });
    groups.get(program).names.push(`${kind[0]}s_${hash}`);
  });
  return { table: FS.readFile('/table.cpp', { encoding: 'utf8' }), groups: [...groups.values()] };
}

// Map name (the tool finds it from the container) -> SPIR-V. `shaders`: Map of any names -> containers.
export async function toSpirv(tool, shaders, header) {
  const { FS, run } = await start(tool, 'xenos-recomp',
    { environment: { BANJO_DEKO3D_ONLY: '1', BANJO_DEKO3D_SPIRV_DIR: '/spirv' } });
  putShaders(FS, shaders);
  FS.writeFile(HEADER, header);
  const text = run(['/in', '/unused.cpp', HEADER]);
  const results = new Map();
  for (const file of FS.readdir('/spirv').filter((name) => !name.startsWith('.')).sort()) {
    if (!file.endsWith('.spv')) throw new Error(`shader ${file} did not compile: ${text}`);
    results.set(file.slice(0, -4), FS.readFile(`/spirv/${file}`));
  }
  if (results.size !== shaders.size) throw new Error(`${results.size} of ${shaders.size} shaders compiled: ${text}`);
  return results;
}

// Map name -> Vulkan GLSL text.
export async function toGlsl(tool, spirv) {
  const { FS, run } = await start(tool, 'spirv-cross');
  const results = new Map();
  for (const [name, bytes] of spirv) {
    FS.writeFile('/in.spv', bytes);
    run(['/in.spv', ...CROSS_OPTIONS, '--output', '/out.glsl']);
    results.set(name, FS.readFile('/out.glsl', { encoding: 'utf8' }));
    FS.unlink('/out.glsl');
  }
  return results;
}

// The console's cache of compiled shaders (deko3d_shaders.bin) for the lines of the variant list
// (deko3d_variants_prepare.txt). `glsl`: Map name -> the finished GLSL of at least the shaders the lines name.
export async function shaderCache(tool, glsl, lines) {
  const { FS, run } = await start(tool, 'shader-cache');
  FS.mkdirTree('/in');
  for (const name of new Set(lines.map((line) => line.split(' ')[0]))) FS.writeFile(`/in/${name}.glsl`, glsl.get(name));
  FS.writeFile('/list.txt', `${lines.join('\n')}\n`);
  run(['/in', '/list.txt', '/cache.bin']);
  return FS.readFile('/cache.bin');
}

// The workers' caches as one, its records in the order of their keys, each key once.
export function joinCaches(caches) {
  const HEAD = 24, found = new Map();
  for (const cache of caches) {
    const view = new DataView(cache.buffer, cache.byteOffset, cache.length);
    for (let at = HEAD; at < cache.length;) {
      const end = at + 12 + view.getUint32(at + 8, true);
      found.set(view.getBigUint64(at, true), cache.subarray(at, end));
      at = end;
    }
  }
  const records = [...found].sort(([a], [b]) => (a < b ? -1 : a > b ? 1 : 0)).map(([, bytes]) => bytes);
  const joined = new Uint8Array(HEAD + records.reduce((sum, bytes) => sum + bytes.length, 0));
  joined.set(caches[0].subarray(0, HEAD));
  let at = HEAD;
  for (const bytes of records) { joined.set(bytes, at); at += bytes.length; }
  return joined;
}
