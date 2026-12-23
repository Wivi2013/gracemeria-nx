// The download of the prebuilt parts and the store of finished builds, against small stand-ins (in a page: IndexedDB).
import { equal, run, sha256 } from './harness.js';
import { downloadParts, loadRelease } from '../release.js';
import { cacheKey, getCached, putCached } from '../cache.js';
import * as builder from '../builder.js';
import { EDITIONS } from '../core.js';
import { start, toolAt } from '../build/tool.js';

const bytes = (text) => new TextEncoder().encode(text);
const text = (data) => new TextDecoder().decode(data);
const BASE = 'https://installer.test/';

// An ordinary zip, its files stored, as unzip.js reads it.
async function zip(files) {
  const parts = [], central = [];
  let offset = 0;
  for (const [path, data] of Object.entries(files)) {
    const name = bytes(path), local = new DataView(new ArrayBuffer(30)), entry = new DataView(new ArrayBuffer(46));
    local.setUint32(0, 0x04034b50, true);
    entry.setUint32(0, 0x02014b50, true);
    for (const [view, at] of [[local, 18], [entry, 20]]) {
      view.setUint32(at, data.length, true);
      view.setUint32(at + 4, data.length, true);
      view.setUint16(at + 8, name.length, true);
    }
    entry.setUint32(42, offset, true);
    parts.push(local, name, data);
    central.push(entry, name);
    offset += 30 + name.length + data.length;
  }
  const end = new DataView(new ArrayBuffer(22));
  end.setUint32(0, 0x06054b50, true);
  end.setUint16(10, Object.keys(files).length, true);
  end.setUint32(16, offset, true);
  return new Uint8Array(await new Blob([...parts, ...central, end]).arrayBuffer());
}

// An empty WebAssembly module, and a program that knows its own name.
const WASM = new Uint8Array([0, 0x61, 0x73, 0x6d, 1, 0, 0, 0]);

async function site({ format = 1, payloadId = 'p1', change = {} } = {}) {
  const files = {
    'payload/p1/ac6-payload.zip': await zip({ 'payload.json': bytes(`{"format":1,"id":"${payloadId}"}`), 'ac6.toml': bytes('a = 1') }),
    'toolchain/t1/ac6-toolchain.zip': await zip({ 'toolchain.json': bytes('{"format":1,"id":"t1"}'), 'clang.js': bytes('export default "clang";'),
      'clang.wasm': WASM, 'clang-include/arm_neon.h': bytes('// neon') }),
    'pyodide/1/pyodide.mjs': bytes('export {};'),
  };
  const entry = async (path) => ({ path, size: files[path].length, sha256: await sha256(files[path]) });
  const release = { format, version: '1.0.3', payload: { id: 'p1', ...await entry('payload/p1/ac6-payload.zip') },
    toolchain: { id: 't1', ...await entry('toolchain/t1/ac6-toolchain.zip') },
    pyodide: { folder: 'pyodide/1/', files: [await entry('pyodide/1/pyodide.mjs')] } };
  Object.assign(files, change, { 'release.json': bytes(JSON.stringify(release)) });
  const asked = [];
  return { release, asked, fetch: async (url, { signal } = {}) => {
    signal?.throwIfAborted();
    const path = String(url).slice(BASE.length);
    asked.push(path);
    return files[path] ? new Response(files[path]) : new Response('', { status: 404 });
  } };
}
const message = (promise) => promise.then(() => 'no error', (error) => `${error.name}: ${error.message}`);
const KEY = { payload: 'p1', toolchain: 't1', xex: 'aa', xexp: 'bb' };

await run({
  async 'no release'() {
    equal(await message(loadRelease(BASE, { fetch: async () => new Response('', { status: 404 }) })),
      'Error: An Ace Combat 6 build is not yet available.');
  },
  async 'no connection'() {
    equal(await message(loadRelease(BASE, { fetch: async () => { throw new TypeError('Failed to fetch'); } })),
      'Error: The build files could not be reached. Check your connection and reload the page.');
  },
  async 'a release this page is too old for'() {
    const { fetch } = await site({ format: 2 });
    equal(await message(loadRelease(BASE, { fetch })), 'Error: This page is out of date. Reload it and try again.');
  },
  async 'the parts arrive checked and ready'() {
    const { fetch } = await site(), seen = [];
    const release = await loadRelease(BASE, { fetch });
    const parts = await downloadParts(release, { fetch, onProgress: (done) => seen.push(done) });
    equal(text(parts.payload.get('ac6.toml')), 'a = 1');
    equal(text(parts.resources.get('arm_neon.h')), '// neon');
    equal((await import(parts.toolchain.clang.script)).default, 'clang');
    equal(parts.toolchain.clang.program instanceof WebAssembly.Module, true);
    equal(parts.pyodide, `${BASE}pyodide/1/`);
    equal(seen.at(-1), 1);
    equal(seen.every((done, i) => i === 0 || done >= seen[i - 1]), true);
  },
  async 'a damaged file is named'() {
    const { fetch } = await site({ change: { 'pyodide/1/pyodide.mjs': bytes('export {}!') } });
    equal(await message(downloadParts(await loadRelease(BASE, { fetch }), { fetch })),
      'Error: pyodide.mjs did not download correctly. Try again.');
  },
  async 'a payload of another release'() {
    const { fetch } = await site({ payloadId: 'p2' });
    equal(await message(downloadParts(await loadRelease(BASE, { fetch }), { fetch })),
      'Error: ac6-payload.zip belongs to another release. Reload the page and try again.');
  },
  async 'a missing file and a cancel'() {
    const { fetch } = await site({ change: { 'toolchain/t1/ac6-toolchain.zip': undefined } });
    const release = await loadRelease(BASE, { fetch });
    equal(await message(downloadParts(release, { fetch })), 'Error: ac6-toolchain.zip could not be downloaded (404). Try again.');
    const stop = new AbortController();
    stop.abort();
    equal((await message(downloadParts(release, { fetch, signal: stop.signal }))).startsWith('AbortError'), true);
  },
  async 'a finished build comes back, only for the same inputs'() {
    await putCached(cacheKey(KEY), new Map([['ac6.nro', bytes('nro')]]));
    equal(text((await getCached(cacheKey(KEY))).get('ac6.nro')), 'nro');
    for (const field of Object.keys(KEY)) equal(await getCached(cacheKey({ ...KEY, [field]: 'other' })), null);
  },
  async 'only the newest build is kept'() {
    await putCached(cacheKey(KEY), new Map());
    await putCached(cacheKey({ ...KEY, payload: 'p2' }), new Map([['ac6.nro', bytes('new')]]));
    equal(await getCached(cacheKey(KEY)), null);
    equal(text((await getCached(cacheKey({ ...KEY, payload: 'p2' }))).get('ac6.nro')), 'new');
  },
  async 'a browser that stores nothing still builds'() {
    const store = { open() { throw new DOMException('denied', 'SecurityError'); } };
    await putCached('k', new Map(), store);
    equal(await getCached('k', store), null);
  },
  async 'a shared program starts'() {
    // As an Emscripten module: it asks instantiateWasm for its program, and has callMain and FS.
    const script = `export default async (options) => {
      const instance = await new Promise((resolve) => options.instantiateWasm({}, resolve));
      options.preRun.forEach((run) => run({ ENV: {} }));
      return { FS: 'files', callMain: () => { options.print(String(instance instanceof WebAssembly.Instance)); return 0; } };
    }`;
    const tools = { clang: { script: URL.createObjectURL(new Blob([script], { type: 'text/javascript' })),
      program: await WebAssembly.compile(WASM) } };
    const { FS, run: call } = await start(await toolAt(tools, 'clang'), 'clang');
    equal(FS, 'files');
    equal(call([]), 'true');
  },
  async 'the build downloads, builds and is kept'() {
    const { fetch, asked } = await site(), release = await loadRelease(BASE, { fetch });
    const stages = [], seen = [];
    const options = { release, disc: { edition: EDITIONS.us }, update: {}, onStage: (index) => stages.push(builder.STAGES[index]), onProgress: (done) => seen.push(done) };
    let builds = 0;
    const run = async ({ parts, onStage, onProgress }) => {
      builds++;
      onStage(0); onProgress(0); onProgress(1);
      return new Map([['ac6.nro', parts.payload.get('ac6.toml')]]);
    };
    await putCached('something else', new Map());
    const first = await builder.build(options, { run, fetch });
    equal([first.kept, text(first.files.get('ac6.nro')), builds].join(), 'false,a = 1,1');
    equal(stages.join(), `${builder.STAGES[0]},${builder.STAGES[1]}`);
    equal(seen.at(-1), 1);
    equal(seen.every((done, i) => i === 0 || done >= seen[i - 1]), true);
    asked.length = 0;
    const second = await builder.build(options, { run, fetch });
    equal([second.kept, text(second.files.get('ac6.nro')), builds, asked.length].join(), 'true,a = 1,1,0');
    equal((await builder.build({ ...options, disc: { edition: EDITIONS.eu } }, { run, fetch })).kept, false);
  },
  async 'a cancelled or failed build is not kept'() {
    const { fetch } = await site(), release = await loadRelease(BASE, { fetch });
    await putCached('something else', new Map());
    const stop = new AbortController(), options = { release, disc: { edition: EDITIONS.us }, update: {}, signal: stop.signal };
    equal(await message(builder.build(options, { fetch, run: async () => { throw new Error('Compile: a.o: broken'); } })), 'Error: Compile: a.o: broken');
    // Finished, but only after the cancel.
    equal((await message(builder.build(options, { fetch, run: async () => { stop.abort(); return new Map(); } }))).startsWith('AbortError'), true);
    let built = false;
    await builder.build({ ...options, signal: undefined }, { fetch, run: async () => { built = true; return new Map(); } });
    equal(built, true);
  },
});
