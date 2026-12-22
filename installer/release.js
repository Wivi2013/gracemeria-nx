// The prebuilt parts: release.json beside the page names the payload, the toolchain and Pyodide, with their hashes.
import { unzip } from './build/unzip.js';

const FORMAT = 1;
const request = (url, options) => fetch(url, options);

export async function loadRelease(base, { fetch = request } = {}) {
  let response;
  try {
    response = await fetch(new URL('release.json', base).href, { cache: 'no-cache' });
  } catch {
    throw new Error('The build files could not be reached. Check your connection and reload the page.');
  }
  if (response.status === 404) throw new Error('An Ace Combat 6 build is not yet available.');
  if (!response.ok) throw new Error(`The build files could not be reached (${response.status}). Reload the page.`);
  const release = await response.json();
  if (release.format !== FORMAT) throw new Error('This page is out of date. Reload it and try again.');
  return { ...release, base };
}

export const downloadSize = (release) => wanted(release).reduce((sum, { size }) => sum + size, 0);
const wanted = ({ payload, toolchain, pyodide }) => [payload, toolchain, ...pyodide.files];

// Resolves to what pipeline.js builds with: {payload, toolchain, pyodide, resources}. Pyodide is only checked here, and
// loads itself later from the browser's own cache.
export async function downloadParts(release, { fetch = request, onProgress = () => {}, signal } = {}) {
  const stop = new AbortController();
  const cancel = () => stop.abort(signal.reason);
  signal?.addEventListener('abort', cancel);
  if (signal?.aborted) cancel();
  const total = downloadSize(release);
  let received = 0;
  const download = async (file) => {
    const name = file.path.split('/').pop();
    const bytes = await body(name, file, new URL(file.path, release.base).href, fetch, stop.signal, (count) => {
      received += count;
      onProgress(Math.min(received / total, 1));
    });
    if (bytes.length !== file.size || await sha256(bytes) !== file.sha256) {
      throw new Error(`${name} did not download correctly. Try again.`);
    }
    return bytes;
  };
  const archive = async (entry, manifest) => {
    const files = await unzip(await download(entry));
    const { format, id } = JSON.parse(new TextDecoder().decode(files.get(manifest)));
    if (format !== FORMAT || id !== entry.id) {
      throw new Error(`${entry.path.split('/').pop()} belongs to another release. Reload the page and try again.`);
    }
    return files;
  };
  try {
    const [payload, tools] = await Promise.all([archive(release.payload, 'payload.json'),
      archive(release.toolchain, 'toolchain.json'), ...release.pyodide.files.map(download)]);
    const include = 'clang-include/';
    const resources = new Map([...tools].filter(([path]) => path.startsWith(include))
      .map(([path, bytes]) => [path.slice(include.length), bytes]));
    onProgress(1);
    return { payload, toolchain: await loadTools(tools), pyodide: new URL(release.pyodide.folder, release.base).href, resources };
  } catch (error) {
    stop.abort();
    throw error;
  } finally {
    signal?.removeEventListener('abort', cancel);
  }
}

// Each program once, ready for every worker (tool.js): {name: {script: address, program: WebAssembly.Module}}.
async function loadTools(files) {
  const names = [...files.keys()].filter((path) => /^[^/]+\.wasm$/.test(path)).map((path) => path.slice(0, -5));
  return Object.fromEntries(await Promise.all(names.map(async (name) => [name, {
    script: URL.createObjectURL(new Blob([files.get(`${name}.js`)], { type: 'text/javascript' })),
    program: await WebAssembly.compile(files.get(`${name}.wasm`)),
  }])));
}

async function body(name, file, url, fetch, signal, onBytes) {
  try {
    const response = await fetch(url, { signal });
    if (!response.ok) throw new Error(`${name} could not be downloaded (${response.status}). Try again.`);
    const parts = [];
    for (const reader = response.body.getReader(); ;) {
      const { done, value } = await reader.read();
      if (done) break;
      parts.push(value);
      onBytes(value.length);
    }
    return new Uint8Array(await new Blob(parts).arrayBuffer());
  } catch (error) {
    signal.throwIfAborted();
    if (error instanceof TypeError) throw new Error(`${name} could not be downloaded. Check your connection and try again.`);
    throw error;
  }
}

async function sha256(bytes) {
  const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
  return [...digest].map((byte) => byte.toString(16).padStart(2, '0')).join('');
}
