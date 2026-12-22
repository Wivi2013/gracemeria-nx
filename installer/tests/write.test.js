// Writing to the SD card and to a zip. node installer/tests/write.test.js
import { equal, run } from './harness.js';
import { bytesEntry, ROOT, writeDirectory, writeZip } from '../core.js';

const entries = [bytesEntry('ac6.nro', new Uint8Array([1, 2, 3])), bytesEntry('shaders/a.bin', new Uint8Array(2)),
  { path: `${ROOT}dlc`, directory: true, size: 0 }];

function card() {
  const made = [];
  const folder = (at) => ({
    async getDirectoryHandle(name) { made.push(`${at}${name}/`); return folder(`${at}${name}/`); },
    async getFileHandle(name) {
      let size = 0;
      return { createWritable: async () => ({ async write(data) { size += data.length; }, async close() { made.push(`${at}${name} ${size}`); }, async abort() {} }) };
    },
  });
  return { root: folder(''), made };
}
const signal = new AbortController().signal;

await run({
  async 'the card gets every file and the empty dlc folder'() {
    const { root, made } = card();
    let bytes = 0;
    await writeDirectory(entries, root, signal, () => {}, (count) => { bytes += count; });
    equal([...new Set(made)].sort().join(), ['', 'ac6.nro 3', 'dlc/', 'shaders/', 'shaders/a.bin 2'].map((path) => ROOT + path)
      .concat('switch/').sort().join());
    equal(bytes, 5);
  },
  async 'the zip gets the same'() {
    let text = '';
    await writeZip(entries, async (data) => { text += String.fromCharCode(...data); }, signal, () => {}, () => {});
    for (const path of ['ac6.nro', 'shaders/a.bin', 'dlc/']) equal(text.includes(ROOT + path), true);
  },
});
