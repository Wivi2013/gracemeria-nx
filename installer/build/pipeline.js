// The player's executable and update + the payload -> ac6.nro. Only the payload's own files say how: this follows
// tools/payload/reference_build.py step by step, with the WebAssembly tools in Web Workers.
import { editionPayload } from './edition.js';
import { runJobs } from './pool.js';
import { distinctShaders } from '../containers.js';
import { makeNacp, makeNro } from '../nro_build.js';
import { packedFile } from '../pac.js';
import { fallbackVariants } from '../shader_cover.js';
import { joinCaches } from '../shaders.js';

const PASSES = 96; // steps localize reports for this game
const TITLE = 'Ace Combat 6', AUTHOR = 'Wivi2013';
const text = (bytes) => new TextDecoder().decode(bytes);
const lines = (bytes) => text(bytes).split(/\r?\n/).filter((line) => line && !line.startsWith('#'));
const createWorker = () => new Worker(new URL('./worker.js', import.meta.url), { type: 'module' });

export function threadCount({ hardwareConcurrency = 4, deviceMemory = 8 } = navigator) {
  return Math.max(1, Math.min(hardwareConcurrency, Math.floor((deviceMemory - 2) / 2), 8)); // 8 threads took 11 GB
}

// The whole build: what the player's SD card gets beside the game's own files, as a Map of path below
// switch/gracemeria-nx/ -> bytes. `files`: {edition, xex, xexp, table, readPac} (core.js, pac.js), `icon`: JPEG bytes.
// The shaders are made on the other threads while the passes that need the whole code run on one.
export const STAGES = ['Recompiling the game\'s code', 'Preparing it for the Switch, and the shaders', 'Compiling for the Switch',
  'Linking and packing'];
const SHARE = [0.02, 0.6, 0.36, 0.02];

export async function build({ payload: release, toolchain, pyodide, resources, files, icon, threads = threadCount(), signal,
  onStage = () => {}, onProgress = () => {} }) {
  const { edition = 'us', xex, xexp, table, readPac } = files;
  const payload = editionPayload(release, edition);
  // One failed part stops the others.
  const stop = new AbortController();
  const cancel = () => stop.abort();
  signal?.addEventListener('abort', cancel);
  if (signal?.aborted) cancel();
  const common = { payload, toolchain, pyodide, xex, xexp, threads, signal: stop.signal };
  const stage = (index) => {
    const before = SHARE.slice(0, index).reduce((a, b) => a + b, 0);
    onStage(index);
    onProgress(before);
    return (done, note) => onProgress(before + Math.min(done, 1) * SHARE[index], note);
  };
  try {
    stage(0);
    const recompiled = await recompile(common);
    const preparing = stage(1), done = { code: 0, shaders: 0 };
    const update = (note) => preparing(done.code * 0.8 + done.shaders * 0.2, note);
    const sources = [recompiled.get('out/renut_image.bin'), await packedFile(table, readPac, 163), await packedFile(table, readPac, 167)];
    const [generated, shaders] = await Promise.all([
      localize({ ...common, recompiled, onStep: (step, note) => { done.code = step / PASSES; update(note); } }),
      buildShaders({ ...common, sources, onProgress: (part) => { done.shaders = part; update(); } }),
    ]);
    const objects = await compile({ ...common, resources, generated, onProgress: stage(2) });
    stage(3);
    const nro = pack({ payload, elf: await link({ ...common, objects }), icon });
    onProgress(1);
    const made = new Map([['ac6.nro', nro], ['ac6.toml', payload.get('ac6.toml')]]);
    for (const [name, bytes] of Object.entries(shaders)) made.set(`shaders/${name}`, bytes);
    return made.set('shaders/deko3d_variants_prepare.txt', payload.get('shaders/deko3d_variants_prepare.txt'));
  } catch (error) {
    stop.abort();
    throw error;
  } finally {
    signal?.removeEventListener('abort', cancel);
  }
}

async function one(stage, name, args, options) {
  return (await runJobs([{ name, args }], { createWorker, threads: 1, stage, ...options })).get(name);
}

// The source tree the recompiler and the passes work in: the payload's src/, and the inputs it says to place there.
export function sourceTree(payload) {
  const tree = new Map([...payload].filter(([path]) => path.startsWith('src/')).map(([path, bytes]) => [path.slice(4), bytes]));
  for (const [path, place] of Object.entries(JSON.parse(text(payload.get('compile/steps.json'))).place)) {
    tree.set(place, payload.get(path));
  }
  return tree;
}

// `toolchain`: see tool.js, toolAt. `pyodide`: its folder's address, ending in /.
export async function recompile({ payload, toolchain, xex, xexp, signal }) {
  const files = new Map([...sourceTree(payload)].filter(([path]) => path.startsWith('app/')));
  files.set('app/assets/default.xex', xex).set('app/assets/default.xexp', xexp);
  const command = lines(payload.get('link/recompile_args.txt'));
  return one('Recompile', 'default.xex', { task: 'recompile', files, command }, { setup: { toolchain }, signal });
}

export async function localize({ payload, pyodide, recompiled, xex, xexp, threads, signal, onStep }) {
  const files = new Map([...sourceTree(payload), ['app/assets/default.xex', xex], ['app/assets/default.xexp', xexp],
    ...recompiled]);
  return one('Localize', 'post_codegen', { task: 'localize', files, threads }, { setup: { pyodide }, signal, onStep });
}

// How long a file takes, as the size of recompiled code that takes as long. The files with arguments of their own are
// small but take in the hot functions' copies: measured, banjo_hot_guest.cpp 120 s, each shard about 20 s.
function work({ obj, args }, size) {
  if (obj === 'banjo_hot_guest.o') return 12e6;
  return args === 'compile/recomp.txt' ? size : 2e6 + size;
}

// `resources`: clang's own headers, Map of path below include/ -> bytes.
export async function compile({ payload, toolchain, resources, generated, threads, signal, onProgress }) {
  const steps = JSON.parse(text(payload.get('compile/steps.json')));
  const sources = new Set(steps.compile.map(({ src }) => src));
  const all = new Map([...payload].filter(([path]) => /^(src|sysroot|compile)\//.test(path)));
  for (const [path, bytes] of generated) all.set(`src/app/generated/${path}`, bytes);
  const files = new Map([...all].filter(([path]) => !sources.has(path)));
  for (const [path, bytes] of resources) files.set(`res/include/${path}`, bytes);
  const command = (name) => lines(payload.get(name));
  const { src, args, out } = steps.pch;
  const pch = await one('Compile', out, { task: 'compile', command: command(args), source: src, output: out },
    { setup: { toolchain, files }, signal });
  files.set(out, pch);
  const jobs = steps.compile.map((step) => ({ name: step.obj, weight: work(step, all.get(step.src).length),
    args: { task: 'compile', command: command(step.args), source: step.src, output: step.obj,
      extra: [[step.src, all.get(step.src)]] } }));
  return runJobs(jobs, { createWorker, setup: { toolchain, files }, stage: 'Compile', threads, signal, onProgress });
}

export async function link({ payload, toolchain, objects, signal }) {
  const files = new Map([...payload].filter(([path]) => /^(lib|obj|link)\//.test(path)));
  for (const [name, bytes] of objects) files.set(`game/${name}`, bytes);
  const command = lines(payload.get('link/link_args.txt'));
  return one('Link', 'renut.elf', { task: 'link', command, files, objects: [...objects.keys()].map((n) => `game/${n}`) },
    { setup: { toolchain }, signal });
}

export function pack({ payload, elf, icon }) {
  const { version } = JSON.parse(text(payload.get('payload.json')));
  return makeNro(elf, makeNacp({ title: TITLE, author: AUTHOR, version }), icon);
}

// `sources`: the files that hold the game's shaders (the image dump and the disc's packed files 163 and 167).
// Resolves to the two files for the console's shaders folder.
export async function buildShaders({ payload, toolchain, pyodide, sources, threads, signal, onProgress = () => {} }) {
  const header = payload.get('shaders/shader_common.h');
  const scripts = new Map(['deko3d_glsl.py', 'deko3d_glsl_opt.py'].map((name) => [name, payload.get(`src/tools/${name}`)]));
  scripts.set('shader_package.py', payload.get('shaders/shader_package.py'));
  const setup = { toolchain, pyodide, scripts };
  const { table, groups } = await one('Shaders', 'the table',
    { task: 'describe', shaders: await distinctShaders(sources), header }, { setup, signal });

  const BATCH = 12, batches = [];
  for (let i = 0; i < groups.length; i += BATCH) batches.push(groups.slice(i, i + BATCH));
  const translated = await runJobs(batches.map((batch, i) => ({ name: `shaders ${i * BATCH + 1} to ${i * BATCH + batch.length}`,
    args: { task: 'translate', header, shaders: batch.map(({ shader }) => shader) } })),
  { createWorker, setup, stage: 'Shaders', threads, signal, onProgress: (done) => onProgress(done * 0.7) });
  const made = new Map([...translated.values()].flatMap((texts) => [...texts])), glsl = new Map();
  for (const { names } of groups) {
    const text = made.get(names.find((name) => made.has(name)));
    for (const name of names) glsl.set(name, text);
  }

  // The console prepares the listed programs before the game starts, and reads the others when a draw needs them.
  const listed = lines(payload.get('shaders/deko3d_variants_prepare.txt'));
  const list = [...listed, ...fallbackVariants(glsl, listed)];
  const count = Math.min(threads * 4, list.length);
  const parts = Array.from({ length: count }, (_, k) => list.filter((_, i) => i % count === k));
  const [packed, caches] = await Promise.all([
    one('Shaders', 'deko3d_glsl.bin', { task: 'package', glsl, table }, { setup, signal }),
    runJobs(parts.map((part, k) => ({ name: `cache part ${k + 1}`, args: { task: 'cache', lines: part,
      glsl: new Map(part.map((line) => line.split(' ')[0]).map((name) => [name, glsl.get(name)])) } })),
    { createWorker, setup, stage: 'Shaders', threads, signal, onProgress: (done) => onProgress(0.7 + done * 0.3) }),
  ]);
  return { 'deko3d_glsl.bin': packed, 'deko3d_shaders.bin': joinCaches([...caches.values()]) };
}
