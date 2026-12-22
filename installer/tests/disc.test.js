// The owner's disc image and update through the page's readers (Node only, local only).
// node installer/tests/disc.test.js <iso> [title update package]
import { openSync, readFileSync, readSync, statSync } from 'node:fs';
import { basename, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { equal, run } from './harness.js';
import { readDisc, readTitleUpdate } from '../core.js';
import { packedFile } from '../pac.js';
import { extractTitleIcon } from '../xex.js';

const [iso, update] = process.argv.slice(2);
if (!iso) { console.log('skipped: no disc image given'); process.exit(0); }
const repo = fileURLToPath(new URL('../../', import.meta.url));
// As the browser's File. Node's own (openAsBlob) gives the size of files over 4 GB wrong.
function open(path) {
  const fd = openSync(path), { size } = statSync(path);
  const part = (from, to) => ({ async arrayBuffer() {
    const bytes = new Uint8Array(Math.max(0, Math.min(to, size) - from));
    for (let at = 0; at < bytes.length;) at += readSync(fd, bytes, at, bytes.length - at, from + at);
    return bytes.buffer;
  } });
  return { name: basename(path), size, slice: part, arrayBuffer: () => part(0, size).arrayBuffer() };
}
const same = (a, b) => Buffer.from(a.buffer, a.byteOffset, a.length).equals(b);
let disc;

await run({
  'the disc gives the build its files': async () => {
    disc = await readDisc(open(iso));
    equal(same(disc.xex, readFileSync(join(repo, 'app/assets/default.xex'))), true);
    equal(same(disc.table, readFileSync(join(repo, 'app/assets/DATA.TBL'))), true);
    for (const index of [163, 167]) equal((await packedFile(disc.table, disc.readPac, index)).length > 0, true);
  },
  'the disc gives the title icon': async () => {
    const icon = Buffer.from(await extractTitleIcon(disc.xex));
    equal(icon.subarray(0, 8).toString('latin1'), '\x89PNG\r\n\x1a\n');
    equal(readFileSync(join(repo, 'out/renut_image.bin')).includes(icon), true);
  },
  'reading past an archive is an error': async () => {
    const error = await disc.readPac(0, 2266267648 - 4, 8).then(() => null, (reason) => reason);
    equal(/DATA00\.PAC/.test(error?.message), true);
  },
  ...update && { 'the update gives its executable patch': async () => {
    equal(same((await readTitleUpdate(open(update), disc)).xexp, readFileSync(join(repo, 'app/assets/default.xexp'))), true);
  } },
});
