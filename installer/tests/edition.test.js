// The disc versions the page takes: node installer/tests/edition.test.js [folder of the EU disc's files] [its title update]
// The second part needs the owner's files and stays on this computer.
import { equal, run } from './harness.js';
import { EDITIONS, readDisc, readTitleUpdate } from '../core.js';
import { editionPayload } from '../build/edition.js';

const bytes = (text) => new TextEncoder().encode(text), text = (data) => new TextDecoder().decode(data);
const failure = async (action) => { try { await action(); return 'no error'; } catch (error) { return error.message; } };

// An ELF64 object with one symbol table: names -> bytes. `many`: the section count is in the first section header.
function object(names, many = false) {
  const strings = bytes('\0' + names.join('\0') + '\0'), out = new Uint8Array(64 + 3 * 64 + strings.length + 24 + 16);
  const view = new DataView(out.buffer), section = (i, type, offset, size, link) => {
    view.setUint32(64 + 64 * i + 4, type, true);
    view.setBigUint64(64 + 64 * i + 24, BigInt(offset), true);
    view.setBigUint64(64 + 64 * i + 32, BigInt(size), true);
    view.setUint32(64 + 64 * i + 40, link, true);
  };
  out.set(bytes('\x7fELF'));
  view.setBigUint64(0x28, 64n, true);
  view.setUint16(0x3A, 64, true);
  view.setUint16(0x3C, many ? 0 : 3, true);
  section(0, 0, 0, many ? 3 : 0, 0);
  section(1, 2, 256 + strings.length, 24, 2);
  section(2, 3, 256, strings.length, 0);
  out.set(strings, 256);
  out.set(bytes('sub_82010000\0'), out.length - 16);
  return out;
}
const payload = () => new Map([['ac6.toml', bytes('us')], ['src/app/a.cpp', bytes('us')], ['src/app/b.cpp', bytes('both')],
  ['obj/port.o', object(['__imp__sub_82010000', 'sub_82010020', 'other_82010000'])],
  ['editions/eu/ac6.toml', bytes('eu')], ['editions/eu/src/app/a.cpp', bytes('eu')],
  ['editions/eu/symbols.json', bytes('{"82010000":"82010020","82010020":"82010180"}')]]);

const [folder, update] = process.argv.slice(2);
const real = {};
if (folder) {
  const { readFileSync, readdirSync } = await import('node:fs');
  // A disc image with the EU executable and small stand-ins for the big files.
  const image = (files) => {
    const sector = 2048, root = 33, entries = [];
    let next = 34, at = 0;
    const table = new Uint8Array(sector).fill(0xFF), view = new DataView(table.buffer);
    files.forEach(([name, data], i) => {
      const size = 14 + name.length + 3 & ~3, last = i === files.length - 1;
      view.setUint16(at, 0, true); view.setUint16(at + 2, last ? 0 : (at + size) / 4, true);
      view.setUint32(at + 4, next, true); view.setUint32(at + 8, data.length, true);
      table[at + 12] = 0x20; table[at + 13] = name.length; table.set(bytes(name), at + 14);
      entries.push([next * sector, data]); next += Math.ceil(data.length / sector); at += size;
    });
    const out = new Uint8Array(next * sector), header = new DataView(out.buffer, 32 * sector);
    out.set(bytes('MICROSOFT*XBOX*MEDIA'), 32 * sector); header.setUint32(20, root, true); header.setUint32(24, sector, true);
    out.set(bytes('MICROSOFT*XBOX*MEDIA'), 32 * sector + 0x7EC);
    out.set(table, root * sector);
    for (const [offset, data] of entries) out.set(data, offset);
    return new File([out], 'disc.iso');
  };
  const names = readdirSync(folder), xex = readFileSync(`${folder}/default.xex`);
  const small = ['DATA.TBL', 'DATA00.PAC', 'DATA01.PAC'].filter((name) => names.includes(name));
  const files = [['default.xex', xex], ...small.map((name) => [name, bytes(name)])];
  real['the EU disc is taken as the EU edition'] = async () => {
    const disc = await readDisc(image(files));
    equal([disc.edition.id, disc.mediaId, disc.entries.length].join(), 'eu,36D871BC,4');
  };
  real['a changed executable is refused'] = async () => {
    const other = Uint8Array.from(xex); other[other.length - 1] ^= 1;
    equal(await failure(() => readDisc(image([['default.xex', other], ...files.slice(1)]))),
      'This is Ace Combat 6, but not a disc version the port is made for (USA or Europe).');
  };
  if (update) real['the EU update goes with the EU disc only'] = async () => {
    const file = new File([readFileSync(update)], 'update'), disc = await readDisc(image(files));
    equal((await readTitleUpdate(file, disc)).mediaId, '36D871BC');
    equal(await failure(() => readTitleUpdate(file, { edition: EDITIONS.us, mediaId: '531C30BE' })),
      'This title update is for media ID 36D871BC (Europe). Your disc is media ID 531C30BE (USA).');
  };
}

await run({
  'each edition has its own disc and update'() {
    equal(Object.values(EDITIONS).map(({ id, name }) => `${id} ${name}`).join(), 'us USA,eu Europe');
    equal(new Set(Object.values(EDITIONS).flatMap(({ xex, xexp }) => [xex, xexp])).size, 4);
    for (const { xex, xexp } of Object.values(EDITIONS)) equal(/^[0-9a-f]{64} [0-9a-f]{64}$/.test(`${xex} ${xexp}`), true);
  },
  'the USA build uses the payload as it is'() {
    const files = payload();
    equal(editionPayload(files, 'us') === files, true);
  },
  'another edition brings its files and function names'() {
    const files = payload(), made = editionPayload(files, 'eu');
    equal(['ac6.toml', 'src/app/a.cpp', 'src/app/b.cpp'].map((path) => text(made.get(path))).join(), 'eu,eu,both');
    equal([...made.keys()].some((path) => path.startsWith('editions/') || path === 'symbols.json'), false);
    const names = ['__imp__sub_82010020', 'sub_82010180', 'other_82010000'];
    equal(Buffer.from(made.get('obj/port.o')).equals(Buffer.from(object(names))), true);
    equal(Buffer.from(files.get('obj/port.o')).equals(Buffer.from(payload().get('obj/port.o'))), true);
  },
  'an object with too many sections for its header'() {
    const files = payload().set('obj/port.o', object(['sub_82010000'], true));
    equal(Buffer.from(editionPayload(files, 'eu').get('obj/port.o')).equals(Buffer.from(object(['sub_82010020'], true))), true);
  },
  async 'a release without that edition says so'() {
    const files = new Map([...payload()].filter(([path]) => !path.startsWith('editions/')));
    equal(await failure(() => editionPayload(files, 'eu')), 'This release cannot build the Europe version yet.');
  },
  ...real,
});
