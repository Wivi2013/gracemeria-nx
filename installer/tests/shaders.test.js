// Real game shaders against the developer build's (Node only, local only: game data is never committed).
// node installer/tests/shaders.test.js [tools folder] [every nth shader]
import { createHash } from 'node:crypto';
import { existsSync, openSync, readdirSync, readFileSync, readSync } from 'node:fs';
import { join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { equal, run } from './harness.js';
import { distinctShaders } from '../containers.js';
import { packedFile } from '../pac.js';
import { describeShaders, joinCaches, shaderCache, toGlsl, toSpirv } from '../shaders.js';

const repo = fileURLToPath(new URL('../../', import.meta.url));
const tools = process.argv[2] ?? join(repo, 'out/toolchain-shaders');
const every = Number(process.argv[3] ?? 44);
const dump = join(repo, 'out/renut_shader_dump'), built = join(repo, 'out/deko3d_shaders');
if (!existsSync(dump)) { console.log('skipped: no shader dump here'); process.exit(0); }

const tool = async (name) => ({ create: (await import(pathToFileURL(join(tools, `${name}.js`)).href)).default });
const header = readFileSync(join(repo, 'app/thirdparty/reblue-XenosRecomp/XenosRecomp/shader_common.h'));
const files = readdirSync(dump).sort();
const load = (names) => new Map(names.map((n) => [n.replace('.bin', ''), readFileSync(join(dump, n))]));
const sample = files.filter((_, i) => i % every === 0);
const timed = async (what, action) => {
  const at = performance.now(), result = await action();
  console.log(`      ${what}: ${((performance.now() - at) / 1000).toFixed(1)} s`);
  return result;
};
let spirv;

await run({
  'the shader table equals the developer build\'s': async () => {
    const { table, groups } = await timed(`${files.length} shaders`, async () =>
      describeShaders(await tool('xenos-recomp'), [...load(files).values()], header));
    // The five numbers after the hash are offsets and sizes in the PC's caches, which this mode leaves empty.
    const rows = (text) => text.replaceAll('\r', '').split('\n').filter((l) => l.startsWith('\t{'))
      .map((l) => l.replace(/^(\t\{ 0x[0-9A-F]{5,}), \d+, \d+, \d+, \d+/, '$1')).join('\n');
    equal(rows(table), rows(readFileSync(join(repo, 'app/out/renut_switch/shader_cache_switch.cpp'), 'utf8')));
    const names = files.map((n) => n.slice(0, 3) + n.slice(3, 19).toUpperCase());
    equal(groups.flatMap((group) => group.names).sort().join(), names.sort().join());
    // Every member of a group has the same SPIR-V in the developer build, and no two groups do.
    const digest = (name) => name.slice(0, 2) + createHash('md5').update(readFileSync(join(built, 'spirv', `${name}.spv`))).digest('hex');
    equal(groups.filter((group) => new Set(group.names.map(digest)).size > 1).length, 0);
    console.log(`      ${groups.length} different programs, ${new Set(names.map(digest)).size} in the developer build`);
  },
  'the disc\'s archives hold those shaders': async () => {
    const archives = ['DATA00.PAC', 'DATA01.PAC'].map((name) => openSync(join(repo, 'app/assets', name)));
    const read = (archive, offset, length) => {
      const bytes = new Uint8Array(length);
      equal(readSync(archives[archive], bytes, 0, length, offset), length);
      return bytes;
    };
    const table = readFileSync(join(repo, 'app/assets/DATA.TBL'));
    const found = await timed('two archives and the executable', async () => distinctShaders([
      new Uint8Array(readFileSync(join(repo, 'out/renut_image.bin'))), await packedFile(table, read, 163), await packedFile(table, read, 167)]));
    const digest = (bytes) => createHash('md5').update(bytes).digest('hex');
    equal(found.map(digest).sort().join(), [...load(files).values()].map(digest).sort().join());
  },
  'XenosRecomp and DXC write the developer build\'s SPIR-V': async () => {
    spirv = await timed(`${sample.length} shaders`, async () => toSpirv(await tool('xenos-recomp'), load(sample), header));
    equal([...spirv].filter(([n, b]) => !readFileSync(join(built, 'spirv', `${n}.spv`)).equals(b)).map(([n]) => n).join(), '');
  },
  'SPIRV-Cross writes the developer build\'s GLSL': async () => {
    spirv ??= new Map(sample.map((n) => n.replace('.bin', '')).map((n) => [n, readFileSync(join(built, 'spirv', `${n}.spv`))]));
    const glsl = await timed(`${spirv.size} shaders`, async () => toGlsl(await tool('spirv-cross'), spirv));
    equal([...glsl].filter(([n, t]) => readFileSync(join(built, 'vk', `${n}.vk.glsl`), 'utf8').replaceAll('\r\n', '\n') !== t)
      .map(([n]) => n).join(), '');
  },
  'the compiled cache equals the developer build\'s': async () => {
    const list = readFileSync(join(built, 'deko3d_variants_prepare.txt'), 'utf8').split('\n').filter(Boolean)
      .filter((_, i) => i % every === 0);
    const name = (line) => line.split(' ')[0];
    const glsl = new Map(list.map((line) => [name(line), readFileSync(join(built, 'glsl_opt', `${name(line)}.glsl`))]));
    const half = list.length >> 1, compiler = await tool('shader-cache');
    const cache = await timed(`${list.length} variants`, async () => joinCaches(
      [await shaderCache(compiler, glsl, list.slice(half)), await shaderCache(compiler, glsl, list.slice(0, half))]));
    const records = (bytes) => {
      const found = new Map();
      for (let at = 24; at < bytes.length;) {
        const size = bytes.readUInt32LE(at + 8);
        found.set(bytes.readBigUInt64LE(at), bytes.subarray(at + 12, at += 12 + size));
      }
      return found;
    };
    const ours = records(Buffer.from(cache)), shipped = readFileSync(join(built, 'deko3d_shaders.bin')), theirs = records(shipped);
    equal(Buffer.from(cache.subarray(0, 24)).equals(shipped.subarray(0, 24)), true);
    equal(ours.size, list.length);
    equal([...ours.keys()].filter((key) => !theirs.has(key)).length, 0);
    equal([...ours].filter(([key, dksh]) => !dksh.equals(theirs.get(key))).map(([key]) => key.toString(16)).join(), '');
  },
  'a variant that does not compile is an error': async () => {
    const broken = new Map([['ps_1', '#version 460\nvoid main() { nonsense = 1; }\n']]);
    let message = '';
    try { await shaderCache(await tool('shader-cache'), broken, ['ps_1 901=1']); } catch (error) { message = error.message; }
    equal(message.includes('ps_1 901=1') && message.includes('nonsense'), true);
  },
});
