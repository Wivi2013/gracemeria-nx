// Starts one of the toolchain's programs (an Emscripten ES module) on an empty file system.
// `tool`: {create, locateFile} or {create, program}. run(args) returns what the program printed, or throws with its last lines.

export async function start(tool, name, { environment = {}, thisProgram = name } = {}) {
  const lines = [];
  const module = await tool.create({
    print: (line) => lines.push(line),
    printErr: (line) => lines.push(line),
    thisProgram,
    ...tool.locateFile && { locateFile: tool.locateFile },
    ...tool.program && { locateFile: (file) => file, instantiateWasm(imports, done) {
      WebAssembly.instantiate(tool.program, imports).then((instance) => done(instance, tool.program));
      return {};
    } },
    preRun: Object.keys(environment).length ? [(m) => Object.assign(m.ENV, environment)] : [], // clang and lld have no ENV
  });
  return { FS: module.FS, run(args) {
    lines.length = 0;
    const status = module.callMain(args);
    if (status !== 0) throw new Error(`${name} returned ${status}: ${lines.slice(-20).join('\n')}`);
    return lines.join('\n');
  } };
}

// `tools`: a folder's address ending in /, or the programs release.js loaded once for every worker.
export async function toolAt(tools, name) {
  if (typeof tools !== 'string') {
    const { script, program } = tools[name];
    return { create: (await import(script)).default, program };
  }
  const { default: create } = await import(new URL(`${name}.js`, tools).href);
  return { create, locateFile: (file) => new URL(file, tools).href };
}

const made = new WeakMap();
// Every file gets the same time: clang refuses a precompiled header whose headers have other times than when it was made.
export function put(FS, path, bytes) {
  let folders = made.get(FS);
  if (!folders) made.set(FS, folders = new Set());
  const folder = path.slice(0, path.lastIndexOf('/')) || '/';
  if (!folders.has(folder)) { FS.mkdirTree(folder); folders.add(folder); }
  FS.writeFile(path, bytes);
  FS.utime(path, 1e12, 1e12);
}

// Every file under `folder`, as a Map of relative path -> bytes.
export function readTree(FS, folder) {
  const files = new Map();
  const walk = (at) => {
    for (const name of FS.readdir(`${folder}/${at}`)) {
      if (name === '.' || name === '..') continue;
      const path = at + name;
      if (FS.isDir(FS.stat(`${folder}/${path}`).mode)) walk(`${path}/`);
      else files.set(path, FS.readFile(`${folder}/${path}`));
    }
  };
  walk('');
  return files;
}
