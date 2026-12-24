// The browser build against the developer build, with the owner's disc and update (local only, never committed).
// pipeline.html?only=<stage>,... runs a part: a stage's input then comes from the developer build.
import { equal, run } from './harness.js';
import * as pipeline from '../build/pipeline.js';
import { packedFile } from '../pac.js';
import { unzip } from '../build/unzip.js';

const query = new URLSearchParams(location.search);
const repo = new URL('../../', import.meta.url);
const get = async (path) => {
  const response = await fetch(new URL(path, repo));
  if (!response.ok) throw new Error(`${path}: ${response.status}`);
  return new Uint8Array(await response.arrayBuffer());
};
const toolchain = new URL('out/toolchain/', repo).href, pyodide = new URL('out/pyodide/', repo).href;
const threads = Number(query.get('threads') ?? pipeline.threadCount());
const note = (line) => { document.getElementById('log').textContent += `      ${line}\n`; };
const timed = async (what, action) => {
  const at = performance.now(), result = await action();
  note(`${what}: ${((performance.now() - at) / 1000).toFixed(1)} s`);
  return result;
};
const same = (a, b) => a?.length === b?.length && a.every((byte, i) => byte === b[i]);
const differing = (made, wanted) => [...new Set([...made.keys(), ...wanted.keys()])]
  .filter((path) => !same(made.get(path), wanted.get(path)));

// Native clang on Windows joins a folder and a header's name with a backslash in the messages that hold them.
const slashes = (bytes) => {
  const copy = bytes.slice(), name = (byte) => byte === 95 || (byte >= 48 && byte <= 57) || (byte >= 97 && byte <= 122);
  for (let at = copy.indexOf(92); at >= 0; at = copy.indexOf(92, at + 1)) {
    let end = at + 1;
    while (name(copy[end])) end++;
    if (end > at + 1 && copy[end] === 46 && copy[end + 1] === 104 && copy[end + 2] === 0) copy[at] = 47;
  }
  return copy;
};
const payload = await unzip(await get('outputs/payload/ac6-payload.zip'));
const xex = await get('app/assets/default.xex'), xexp = await get('app/assets/default.xexp');
const readPac = async (archive, offset, length) => {
  const response = await fetch(new URL(`app/assets/DATA0${archive}.PAC`, repo), { headers: { Range: `bytes=${offset}-${offset + length - 1}` } });
  const reader = response.body.getReader(), out = new Uint8Array(length);
  // Python's test server ignores ranges: skip to the place.
  let at = response.status === 206 ? offset : 0;
  while (at < offset + length) {
    const { value } = await reader.read();
    const from = Math.max(offset - at, 0), to = Math.min(value.length, offset + length - at);
    if (to > from) out.set(value.subarray(from, to), at + from - offset);
    at += value.length;
  }
  await reader.cancel();
  return out;
};
const resourceFiles = async () => {
  const { files } = JSON.parse(new TextDecoder().decode(await get('out/toolchain/toolchain.json')));
  const names = Object.keys(files).filter((name) => name.startsWith('clang-include/'));
  return new Map(await Promise.all(names.map(async (path) => [path.slice(14), await get(`out/toolchain/${path}`)])));
};
const referenceObjects = async () => {
  const { compile } = JSON.parse(new TextDecoder().decode(payload.get('compile/steps.json')));
  return new Map(await Promise.all(compile.map(async ({ obj }) => [obj, await get(`out/payload/reference/obj/${obj}`)])));
};
// The cache holds the developer build's programs (the prepared list's) as they are, and the ones a draw can wait for.
const programs = (cache) => {
  const view = new DataView(cache.buffer, cache.byteOffset, cache.length), found = new Map();
  for (let at = 24; at < cache.length;) {
    const end = at + 12 + view.getUint32(at + 8, true);
    found.set(view.getBigUint64(at, true), cache.subarray(at, at = end));
  }
  return found;
};
const checkCache = async (cache) => {
  const ours = programs(cache), wanted = programs(await get('outputs/new-player-test/shaders/deko3d_shaders.bin'));
  note(`${ours.size} programs, ${wanted.size} in the developer build`);
  equal([...wanted].filter(([key, bytes]) => !same(ours.get(key), bytes)).length, 0);
  equal(ours.size > wanted.size + 1000, true);
};
const state = {};
const all = {
  async recompile() {
    state.recompiled = await timed('recompile', () => pipeline.recompile({ payload, toolchain, xex, xexp }));
    equal(state.recompiled.size > 100, true);
  },
  async localize() {
    const seen = [];
    let last = performance.now();
    state.generated = await timed(`localize, ${threads} helpers`, () => pipeline.localize({ payload, pyodide, xex, xexp, threads,
      recompiled: state.recompiled, onStep: (_, name) => {
        const now = performance.now(); seen.push([name, (now - last) / 1000]); last = now;
        document.title = `${seen.length} ${name}`;
      } }));
    window.steps = seen;
    note(seen.filter(([, s]) => s > 4).map(([n, s]) => `${n} ${s.toFixed(0)}`).join(', '));
    const wanted = new Map(await Promise.all([...state.generated.keys()].filter((p) => /\.(cpp|h|inc)$/.test(p))
      .map(async (path) => [path, await get(`app/generated/${path}`)])));
    const made = new Map([...state.generated].filter(([path]) => wanted.has(path)));
    note(`${wanted.size} files compared`);
    equal(differing(made, wanted).join(), '');
  },
  async compile() {
    const listing = async (folder) => [...(await (await fetch(new URL(folder, repo))).text()).matchAll(/href="([^"]+\.(?:cpp|h|inc|json|txt))"/g)]
      .map(([, name]) => name);
    if (!state.generated) {
      state.generated = new Map();
      for (const folder of ['', 'hot/']) {
        const names = await listing(`app/generated/${folder}`);
        for (const name of names) state.generated.set(folder + name, await get(`app/generated/${folder}${name}`));
      }
    }
    const resources = await resourceFiles();
    let last = performance.now(); const slow = [];
    state.objects = await timed(`compile, ${threads} workers`, () => pipeline.compile({ payload, toolchain, resources,
      generated: state.generated, threads, onProgress: (done, name) => {
        const now = performance.now(); document.title = `${(done * 100).toFixed(0)}% ${name}`; slow.push([name, (now - last) / 1000]); last = now;
      } }));
    window.objectTimes = slow;
    const wrong = [];
    for (const [name, bytes] of state.objects) {
      const wanted = await get(`out/payload/reference/obj/${name}`);
      if (!same(slashes(bytes), slashes(wanted))) wrong.push(name);
    }
    equal(wrong.join(), '');
  },
  async link() {
    // The developer build's objects: with the same input, the program must be the same to the last byte.
    const objects = await referenceObjects();
    const elf = await timed('link', () => pipeline.link({ payload, toolchain, objects }));
    const nro = pipeline.pack({ payload, elf, icon: await get('installer/tests/fixtures/default_icon.jpg') });
    equal(same(nro, await get('outputs/payload/ac6.nro')), true);
  },
  async shaders() {
    const table = await get('app/assets/DATA.TBL');
    const sources = await timed('reading the disc', async () => [await get('out/renut_image.bin'),
      await packedFile(table, readPac, 163), await packedFile(table, readPac, 167)]);
    const made = await timed(`shaders, ${threads} workers`, () => pipeline.buildShaders({ payload, toolchain, pyodide, sources, threads,
      onProgress: (done) => { document.title = `${(done * 100).toFixed(0)}% shaders`; } }));
    note(Object.entries(made).map(([name, bytes]) => `${name} ${bytes.length}`).join(', '));
    await checkCache(made['deko3d_shaders.bin']);
    // The packages are compressed differently: compare what they hold.
    const { loadPyodide } = await import(`${pyodide}pyodide.mjs`);
    const py = await loadPyodide({ indexURL: pyodide });
    py.runPython(`
import struct
from compression import zstd

def contents(package):
    magic, version, count, size, table, data, info, info_size = struct.unpack_from('<4s7I', package)
    dictionary = zstd.ZstdDict(package[32:32 + size])
    shaders = {}
    for i in range(count):
        shader, at, packed, raw, stage, *constants = struct.unpack_from('<QIIII8I', package, table + 56 * i)
        text = zstd.decompress(package[data + at:data + at + packed], zstd_dict=dictionary)
        assert len(text) == raw
        shaders[shader] = (stage, constants, text)
    return magic, version, shaders, package[info:info + info_size]

def compare(a, b):
    a, b = contents(bytes(a.to_py())), contents(bytes(b.to_py()))
    return f'{len(a[2])} shaders, {sum(a[2][k] != b[2].get(k) for k in a[2])} different, table {"equal" if a[3] == b[3] else "different"}'
`);
    equal(py.globals.get('compare')(made['deko3d_glsl.bin'], await get('outputs/new-player-test/shaders/deko3d_glsl.bin')),
      '2812 shaders, 0 different, table equal');
  },
  async 'no shared memory'() {
    equal(typeof SharedArrayBuffer, 'undefined'); // the page is served as GitHub Pages serves it, so no stage can use it
  },
  async 'threads for the computer'() {
    const threadsFor = (hardwareConcurrency, deviceMemory) => pipeline.threadCount({ hardwareConcurrency, deviceMemory });
    equal([threadsFor(16, 32), threadsFor(16, 16), threadsFor(8, 8), threadsFor(4, 32), threadsFor(2, 2)].join(), '8,7,3,4,1');
  },
  async 'a broken source'() {
    const broken = new Map(payload), steps = JSON.parse(new TextDecoder().decode(payload.get('compile/steps.json')));
    steps.compile = steps.compile.filter(({ obj }) => obj === 'renut_recomp.0.o');
    broken.set('compile/steps.json', new TextEncoder().encode(JSON.stringify(steps)));
    const headers = (await (await fetch(new URL('app/generated/', repo))).text()).matchAll(/href="([^"]+\.(?:h|inc))"/g);
    const generated = new Map([['renut_recomp.0.cpp', new TextEncoder().encode('#error "broken on purpose"\n')]]);
    for (const [, name] of headers) generated.set(name, await get(`app/generated/${name}`));
    const error = await pipeline.compile({ payload: broken, toolchain, resources: await resourceFiles(), generated, threads: 1 })
      .then(() => null, (reason) => reason);
    equal(/^Compile: renut_recomp\.0\.o: [^]*broken on purpose/.test(error?.message), true);
  },
  async cancel() {
    const controller = new AbortController();
    setTimeout(() => controller.abort(), 1500);
    const error = await pipeline.build({ payload, toolchain, pyodide, resources: new Map(), icon: null, threads, signal: controller.signal,
      files: { xex, xexp, table: await get('app/assets/DATA.TBL'), readPac } }).then(() => null, (reason) => reason);
    equal(error?.name, 'AbortError');
  },
  async full() {
    const icon = await get('installer/tests/fixtures/default_icon.jpg'), resources = await resourceFiles();
    const files = { xex, xexp, table: await get('app/assets/DATA.TBL'), readPac }, marks = [];
    let furthest = 0, started = performance.now();
    const made = await timed(`the whole build, ${threads} threads`, () => pipeline.build({ payload, toolchain, pyodide, resources,
      files, icon, threads, onStage: (index) => marks.push(`${pipeline.STAGES[index]} at ${((performance.now() - started) / 1000).toFixed(0)} s`),
      onProgress: (done, name) => {
        if (done < furthest - 1e-9 || done > 1) throw new Error(`progress went from ${furthest} to ${done}`);
        furthest = done;
        document.title = `${(done * 100).toFixed(0)}% ${name ?? ''}`;
      } }));
    note(marks.join('; '));
    equal(furthest, 1);
    equal([...made.keys()].sort().join(), 'ac6.nro,ac6.toml,shaders/deko3d_glsl.bin,shaders/deko3d_shaders.bin,shaders/deko3d_variants_prepare.txt');
    // The reference with clang's browser spelling of the header paths (see slashes).
    const objects = new Map([...await referenceObjects()].map(([name, bytes]) => [name, slashes(bytes)]));
    const wanted = pipeline.pack({ payload, elf: await pipeline.link({ payload, toolchain, objects }), icon });
    equal(same(made.get('ac6.nro'), wanted), true);
    await checkCache(made.get('shaders/deko3d_shaders.bin'));
  },
};
const only = query.get('only')?.split(',');
await run(Object.fromEntries(Object.entries(all).filter(([name]) => !only || only.includes(name))));
