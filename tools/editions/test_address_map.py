import struct
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
from address_map import AddressMap  # noqa: E402

BASE, TEXT, RDATA, PDATA, DATA = 0x82000000, 0x4000, 0x400, 0x2000, 0x8000
BLR = 0x4E800020


def addi(rt, ra, imm):
    return 14 << 26 | rt << 21 | ra << 16 | imm & 0xFFFF


def lis(rt, imm):
    return 15 << 26 | rt << 21 | imm & 0xFFFF


def lwz(rt, ra, imm):
    return 32 << 26 | rt << 21 | ra << 16 | imm & 0xFFFF


def body(seed, n=8):
    return [addi(3 + k % 5, 3, seed * 16 + k) for k in range(n - 1)] + [BLR]


def image(functions, thunks, rdata, data=()):
    """A loaded image: `functions` [words] listed in .pdata, `thunks` [words] after them that are not."""
    out = bytearray(0xA000)
    sections = [(b".rdata", 0x800, RDATA), (b".pdata", 8 * len(functions), PDATA), (b".text", 0, TEXT), (b".data", 0x1000, DATA)]
    at, starts = TEXT, []
    for words in [*functions, *thunks]:
        starts.append(BASE + at)
        struct.pack_into(f">{len(words)}I", out, at, *words)
        at += 4 * len(words)
    sections[2] = (b".text", at - TEXT, TEXT)
    struct.pack_into("<I", out, 0x3C, 0x80)
    struct.pack_into("<H", out, 0x86, len(sections))
    struct.pack_into("<H", out, 0x94, 0)
    for i, (name, size, va) in enumerate(sections):
        out[0x98 + 40 * i:0xA0 + 40 * i] = name.ljust(8, b"\0")
        struct.pack_into("<2I", out, 0xA0 + 40 * i, size, va)
    for i, (start, words) in enumerate(zip(starts, functions)):
        struct.pack_into(">2I", out, PDATA + 8 * i, start, len(words) << 8)
    struct.pack_into(f">{len(rdata)}I", out, RDATA, *rdata)
    struct.pack_into(f">{len(data)}I", out, DATA, *data)
    return bytes(out), starts


def load_table(offset):
    address = BASE + RDATA + offset
    high = (address + 0x8000) >> 16
    return [lis(11, high), lwz(3, 11, address - (high << 16)), BLR, 0]


class SmallImages(unittest.TestCase):
    def setUp(self):
        thunk_a, thunk_b = [lwz(11, 3, 0), lwz(11, 11, 8), BLR], [addi(11, 0, 3), addi(4, 3, 64), BLR]
        numbers = [0x3F800000 + 0x1111 * k for k in range(24)]

        def rdata(slots, extra):
            return [*slots, *extra, *numbers]

        us = [body(1), body(2), load_table(8 + 4 * 5), body(3)]
        eu = [body(1), body(9, 12), body(2), load_table(8 + 8 + 4 * 5), body(3)]
        _, su = image(us, [thunk_a, thunk_b], [])
        _, se = image(eu, [thunk_b, thunk_a], [])
        self.us, self.su = image(us, [thunk_a, thunk_b], rdata([su[4], su[5]], []))
        self.eu, self.se = image(eu, [thunk_b, thunk_a], rdata([se[6], se[5]], [0x11, 0x22]))
        self.map = AddressMap.from_images(self.us, self.eu)

    def test_moved_functions_and_addresses_inside_them(self):
        for u, e in ((0, 0), (1, 2), (2, 3), (3, 4)):
            self.assertEqual(self.map.code(self.su[u]), self.se[e])
            self.assertEqual(self.map.code(self.su[u] + 8), self.se[e] + 8)

    def test_swapped_small_functions_follow_the_table_that_points_at_them(self):
        self.assertEqual(self.map.code(self.su[4]), self.se[6])
        self.assertEqual(self.map.code(self.su[5]), self.se[5])

    def test_swapped_small_functions_follow_a_writable_table_too(self):
        thunk_a, thunk_b = [lwz(11, 3, 0), lwz(11, 11, 8), BLR], [addi(11, 0, 3), addi(4, 3, 64), BLR]
        _, su = image([body(1)], [thunk_a, thunk_b], [0])
        us, _ = image([body(1)], [thunk_a, thunk_b], [0], [7, su[1], su[2], 9])
        eu, _ = image([body(1)], [thunk_b, thunk_a], [0], [7, su[2], su[1], 9])
        found = AddressMap.from_images(us, eu)
        self.assertEqual((found.code(su[1]), found.code(su[2])), (su[2], su[1]))

    def test_moved_table(self):
        for k in range(24):
            self.assertEqual(self.map.data(BASE + RDATA + 8 + 4 * k), BASE + RDATA + 16 + 4 * k)

    def test_only_the_start_of_a_changed_function_is_known(self):
        us, su = image([body(1), body(2), body(3)], [], [0])
        eu, se = image([body(1), body(7, 12), body(3)], [], [0])
        changed = AddressMap.from_images(us, eu)
        self.assertEqual(changed.code(su[1]), se[1])
        self.assertIsNone(changed.code(su[1] + 4))

    def test_unknown_addresses_have_no_answer(self):
        self.assertIsNone(self.map.find(0x82FF0000))
        self.assertIsNone(self.map.code(BASE + 0x3000))

    def test_saved_map_answers_the_same(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.map.save(Path(tmp) / "map.json")
            loaded = AddressMap.load(Path(tmp) / "map.json")
        for address in [*self.su, self.su[2] + 4, BASE + RDATA + 20, 0x82FF0000]:
            self.assertEqual(loaded.find(address), self.map.find(address))


US, EU = REPO / "out/editions/us_image.bin", REPO / "out/editions/eu_image.bin"


@unittest.skipUnless(US.is_file() and EU.is_file(), "the two games' images are not here")
class RealImages(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.map = AddressMap.from_images(US.read_bytes(), EU.read_bytes())

    def test_functions_read_by_hand(self):
        for us, eu in {0x82194F40: 0x82195220, 0x821BB668: 0x821BB708, 0x821BBC30: 0x821BBCB0, 0x821F15A8: 0x821F1610,
                       0x821D28F0: 0x821D2960, 0x821F69B0: 0x821F6A18, 0x823B6678: 0x823B68C8, 0x822F3450: None,
                       0x823D3850: 0x823D3B00, 0x823E49D0: 0x823E4DD0, 0x8237E310: 0x8237E690}.items():
            with self.subTest(f"{us:08X}"):
                if eu:
                    self.assertEqual(self.map.code(us), eu)
                    self.assertEqual(self.map.find(us), eu)

    def test_tables_the_renderer_reads(self):
        for us, eu in {0x82067F28: 0x82067F48, 0x82067FA8: 0x82067FC8, 0x8200060C: 0x8200060C, 0x826E4EB4: 0x826E4EB4,
                       0x82691300: 0x82691300, 0x826917F8: 0x826917F8, 0x829372F0: 0x829372F0}.items():
            with self.subTest(f"{us:08X}"):
                self.assertEqual(self.map.data(us), eu)

    def test_mapped_functions_never_share_a_target(self):
        targets = [eu for eu, _ in self.map.functions.values()]
        self.assertEqual(len(targets), len(set(targets)))


if __name__ == "__main__":
    unittest.main()
