// The optional DLC packages and menu icon: extras.html, or node installer/tests/extras.test.js [folder of real DLC packages]
// for the parts that need no canvas.
import { equal, fixture, run, sha256 } from './harness.js';
import { ROOT, readDlc } from '../core.js';
import { customIcon, withIcon } from '../icon.js';
import { makeNacp, makeNro } from '../nro_build.js';

const inPage = typeof document !== 'undefined';
const DLC = 2, TITLE_UPDATE = 0xB0000, AC6 = 0x4E4D07D1;
function packageFile(name, { titleId = AC6, contentType = DLC, magic = 'LIVE', size = 0xA000 } = {}) {
  const bytes = new Uint8Array(size), view = new DataView(bytes.buffer);
  bytes.set(new TextEncoder().encode(magic));
  view.setUint32(0x344, contentType);
  view.setUint32(0x360, titleId);
  bytes.fill(7, size - 16);
  return new File([bytes], name);
}
const sha1 = async (bytes) => new Uint8Array(await crypto.subtle.digest('SHA-1', bytes));
// A package of made-up blocks with the hash tables a real one has: table, 170 blocks, table of tables, table, the rest.
async function hashedPackage(name, blocks, { damage = [], title = 'TEST PACK' } = {}) {
  const file = packageFile(name), head = new Uint8Array(await file.arrayBuffer()), view = new DataView(head.buffer);
  view.setUint32(0x340, 0x971A);
  [...title].forEach((c, i) => view.setUint16(0x411 + 2 * i, c.charCodeAt(0)));
  head[0x379 + 2] = 1;
  view.setUint32(0x379 + 0x1C, blocks);
  const parts = [head];
  for (let first = 0; first < blocks; first += 170) {
    const table = new Uint8Array(0x1000), data = [];
    for (let i = first; i < Math.min(first + 170, blocks); i++) {
      const block = new Uint8Array(0x1000).fill(i % 251);
      table.set(await sha1(block), (i - first) * 24);
      if (damage.includes(i)) block[99] ^= 4;
      data.push(block);
    }
    if (first === 170) parts.push(new Uint8Array(0x1000));
    parts.push(table, ...data);
  }
  return new File(parts, name);
}
const failure = (promise) => promise.then(() => 'no error', (error) => error.message);
async function bytesOf(entry) {
  const parts = [];
  for await (const part of entry.read()) parts.push(part);
  return new Uint8Array(await new Blob(parts).arrayBuffer());
}
const same = (a, b) => a.length === b.length && a.every((value, i) => value === b[i]);

const elf = await fixture('nro.elf');
const nacp = makeNacp({ title: 'Test', author: 'Test', version: '1' });
const program = (icon) => makeNro(elf, nacp, icon);

async function picture(width, height, type, paint) {
  const canvas = new OffscreenCanvas(width, height);
  paint(canvas.getContext('2d'));
  return new File([await canvas.convertToBlob({ type })], 'icon');
}
async function pixels(jpeg) {
  const bitmap = await createImageBitmap(new Blob([jpeg], { type: 'image/jpeg' }));
  const context = new OffscreenCanvas(bitmap.width, bitmap.height).getContext('2d');
  context.drawImage(bitmap, 0, 0);
  return { width: bitmap.width, height: bitmap.height, at: (x, y) => [...context.getImageData(x, y, 1, 1).data.subarray(0, 3)] };
}
const near = (actual, expected) => { if (actual.some((v, i) => Math.abs(v - expected[i]) > 12)) throw new Error(`colour ${actual}, expected ${expected}`); };

await run({
  async 'DLC packages are copied unchanged to dlc'() {
    const files = [packageFile('00632739DB'), packageFile('030F73D158', { size: 0xB000 })];
    const entries = await readDlc(files);
    equal(entries.map((entry) => `${entry.path} ${entry.size}`).join(), `${ROOT}dlc/00632739DB ${0xA000},${ROOT}dlc/030F73D158 ${0xB000}`);
    equal(same(await bytesOf(entries[1]), new Uint8Array(await files[1].arrayBuffer())), true);
  },
  async 'other files are refused by name'() {
    const other = 'is not an Ace Combat 6 DLC package';
    for (const file of [packageFile('prostreet', { titleId: 0x45410822 }), packageFile('update', { contentType: TITLE_UPDATE }),
      packageFile('text', { magic: 'text' }), new File(['short'], 'tiny')]) {
      equal(await failure(readDlc([packageFile('good'), file])), `${file.name} ${other}.`);
    }
  },
  async 'two packages of one name'() {
    equal(await failure(readDlc([packageFile('PACK'), packageFile('pack')])), 'Two DLC packages are named pack.');
  },
  async 'damaged packages are refused by name'() {
    const refused = (which) => `${which} damaged, and the game can freeze on it. Get a clean copy, or leave it out.`;
    equal((await readDlc([await hashedPackage('GOOD', 400)])).length, 1);
    for (const block of [0, 169, 170, 399]) {
      equal(await failure(readDlc([await hashedPackage('GOOD', 400), await hashedPackage('BAD', 400, { damage: [block] })])),
        refused('TEST PACK (BAD) is'));
    }
    const whole = await hashedPackage('SHORT', 400);
    equal(await failure(readDlc([new File([whole.slice(0, whole.size - 1)], 'SHORT')])), refused('TEST PACK (SHORT) is'));
  },
  async 'known damage is repaired, anything else is not'() {
    const clean = await hashedPackage('PACK', 400), flips = [[99, 2]];
    const at = (await clean.arrayBuffer()).byteLength - 0x1000;   // block 399, the last one
    const broken = await hashedPackage('PACK', 400, { damage: [399] });
    const [entry] = await readDlc([broken], [{ offset: 0x5000, flips }, { offset: at, flips }]);
    equal([entry.path, entry.size, entry.repaired].join(), `${ROOT}dlc/PACK,${clean.size},TEST PACK`);
    equal(same(await bytesOf(entry), new Uint8Array(await clean.arrayBuffer())), true);
    equal((await readDlc([clean], [{ offset: at, flips }]))[0].repaired, undefined);
    const worse = await hashedPackage('PACK', 400, { damage: [3, 399] });
    equal((await failure(readDlc([worse], [{ offset: at, flips }]))).includes('TEST PACK (PACK) is damaged'), true);
    equal((await failure(readDlc([broken], [{ offset: clean.size, flips }]))).includes('is damaged'), true);
  },
  async 'another icon leaves the rest of the program alone'() {
    const first = new Uint8Array(500).fill(1), second = new Uint8Array(1234).fill(2);
    for (const icon of [second, first.subarray(0, 40)]) equal(same(withIcon(program(first), icon), program(icon)), true);
  },
  async 'a file that is no program'() {
    const whole = program(new Uint8Array(9));
    for (const bytes of [new Uint8Array(0x4000), whole.subarray(0, whole.length - 1), new Uint8Array(3)]) {
      let message = 'no error';
      try { withIcon(bytes, new Uint8Array(5)); } catch (error) { message = error.message; }
      equal(message, 'The built ac6.nro is damaged.');
    }
  },
  ...inPage && {
    async 'an image becomes a 256x256 JPEG'() {
      const { jpeg, width, height, small, cropped } = await customIcon(await picture(512, 512, 'image/png', (c) => { c.fillStyle = '#2060c0'; c.fillRect(0, 0, 512, 512); }));
      equal([width, height, small, cropped].join(), '512,512,false,false');
      equal([jpeg[0], jpeg[1]].join(), '255,216');
      const made = await pixels(jpeg);
      equal(`${made.width}x${made.height}`, '256x256');
      near(made.at(128, 128), [0x20, 0x60, 0xc0]);
    },
    async 'the middle of a wide image, black where it is clear'() {
      const { jpeg, cropped, small } = await customIcon(await picture(900, 300, 'image/webp', (c) => {
        c.fillStyle = '#f00'; c.fillRect(0, 0, 300, 300); c.fillRect(600, 0, 300, 300);
        c.fillStyle = '#0f0'; c.fillRect(300, 0, 300, 150);
      }));
      equal([cropped, small].join(), 'true,false');
      const made = await pixels(jpeg);
      near(made.at(8, 60), [0, 255, 0]); near(made.at(247, 60), [0, 255, 0]); near(made.at(128, 200), [0, 0, 0]);
    },
    async 'a small image is reported'() {
      equal((await customIcon(await picture(64, 64, 'image/png', (c) => c.fillRect(0, 0, 64, 64)))).small, true);
    },
    async 'a file that is no image'() {
      equal(await failure(customIcon(new File(['text'], 'notes.txt'))), 'notes.txt is not an image this browser can read. Use a PNG or JPEG.');
    },
  },
  ...!inPage && process.argv[2] && {
    async 'the real packages'() {
      const { openAsBlob, readdirSync, statSync } = await import('node:fs');
      const folder = process.argv[2], names = readdirSync(folder);
      const files = await Promise.all(names.map(async (name) => new File([await openAsBlob(`${folder}/${name}`)], name)));
      const damaged = [];
      for (const file of files) {
        const message = await failure(readDlc([file]));
        if (message === 'no error') continue;
        equal(message.includes(' is damaged, '), true);
        damaged.push(file);
        console.log(`      ${message}`);
      }
      const clean = files.filter((file) => !damaged.includes(file)), entries = await readDlc(clean);
      equal(entries.length, clean.length);
      entries.forEach((entry, i) => equal(entry.size, statSync(`${folder}/${clean[i].name}`).size));
      const repaired = entries.filter((entry) => entry.repaired);
      for (const entry of repaired) console.log(`      repaired ${entry.repaired}, SHA-256 ${await sha256(await bytesOf(entry))}`);
      console.log(`      ${clean.length} good packages (${repaired.length} repaired), ${damaged.length} damaged`);
    },
  },
});
