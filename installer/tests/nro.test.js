// makeNacp and makeNro must write what devkitPro's nacptool and elf2nro write (fixtures/nro.json holds their hashes).
import { makeNacp, makeNro } from '../nro_build.js';
import { equal, fixture, run, sha256, throws } from './harness.js';

const expected = JSON.parse(new TextDecoder().decode(await fixture('nro.json')));
const elf = await fixture('nro.elf');
const icon = await fixture('icon.jpg');
const nacp = () => makeNacp({ title: 'Ace Combat 6', author: 'Wivi2013', version: '1.0.3' });

await run({
  async 'the metadata equals nacptool\'s'() {
    equal(await sha256(nacp()), expected.nacp);
    equal(await sha256(makeNacp({ title: 'Test', author: 'Someone Else', version: '12.34' })), expected.otherNacp);
  },
  async 'a program with an icon equals elf2nro\'s'() {
    equal(await sha256(makeNro(elf, nacp(), icon)), expected.nroWithIcon);
    equal(await sha256(makeNro(elf, nacp(), null)), expected.nro);
  },
  'a 32-bit program is refused'() {
    const wrong = elf.slice();
    wrong[4] = 1;
    throws(() => makeNro(wrong, nacp(), icon), 'not an AArch64 ELF');
  },
  'a title that does not fit is refused'() {
    throws(() => makeNacp({ title: 'x'.repeat(512), author: 'a', version: '1' }), 'too long');
  },
});
