import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from address_map import AddressMap  # noqa: E402
from translate import Translator, rename_symbols, symbol_names  # noqa: E402

GCC = Path("C:/devkitPro/devkitA64/bin/aarch64-none-elf-gcc.exe")
SECTIONS = {".rdata": (0x82000400, 0x1000), ".text": (0x82010000, 0x1000), ".data": (0x82020000, 0x1000)}


def translator(eu_functions=()):
    functions = {0x82010000: (0x82010100, 0x20), 0x82010020: (0x82010180, 0x10), 0x82010030: (0x82010120, 0x8),
                 0x82010040: (0x82010200, 0x4)}
    return Translator(AddressMap(functions, [[0x82000400, 0x82000500, 0x20]], {0x82020000: 0x82020000}, SECTIONS),
                      us_functions=set(functions), eu_functions={v[0] for v in functions.values()} | set(eu_functions))


class Text(unittest.TestCase):
    def test_every_way_the_sources_write_an_address(self):
        t = translator()
        self.assertEqual(t.text("REX_EXTERN(__imp__sub_82010000); x = 0x82010008u; Live<0x82000404u> banjo_cpu_native_sub_82010020"),
                         "REX_EXTERN(__imp__sub_82010100); x = 0x82010108u; Live<0x82000424u> banjo_cpu_native_sub_82010180")
        self.assertEqual(t.text('switch_thread_cores = "XT@82010020=0xF@3"\n82010000 why\n'),
                         'switch_thread_cores = "XT@82010180=0xF@3"\n82010100 why\n')

    def test_longer_numbers_and_other_games_addresses_stay(self):
        text = "0x8201000082010000ull ps_8201000082010000 0x082010000 sub_82FF0000 0x82FF0000 case 0x1182010000:"
        self.assertEqual(translator().text(text), text)

    def test_an_address_of_the_game_without_a_counterpart_is_an_error(self):
        with self.assertRaisesRegex(ValueError, "82010044"):
            translator().text("0x82010044")
        self.assertEqual(translator().text("0x82010044", strict=False), "0x82010044")

    def test_a_name_left_from_another_game_never_names_a_function_there(self):
        t = translator(eu_functions=[0x82010300])
        self.assertEqual(t.text("sub_82010304 HOOK(82010304)"), "sub_82010304 HOOK(82010304)")
        self.assertEqual(t.text("sub_82010300 HOOK(82010300)"), "sub_FE010300 HOOK(FE010300)")


class Lists(unittest.TestCase):
    def test_a_functions_end_moves_with_its_start(self):
        out = translator().toml('# at 0x82010000\nsetjmp_address = 0x82010000\n'
                                '"0x82010030" = { end = 0x82010038 }  # data 0x82000404\nindirect_calls = [0x82010020, 0x82010024]\n')
        self.assertEqual(out, '# at 0x82010000\nsetjmp_address = 0x82010100\n'
                              '"0x82010120" = { end = 0x82010128 }  # data 0x82000404\nindirect_calls = [0x82010180, 0x82010184]\n')

    def test_activity_and_partition(self):
        t = translator(eu_functions=[0x82010900])
        self.assertEqual(json.loads(t.activity(json.dumps(
            {"activity": {"sub_82010000": 5, "sub_82010044": 9}, "matched": 2, "other": 0}))),
            {"activity": {"sub_82010100": 5}, "matched": 2, "other": 0})
        out = json.loads(t.partition(json.dumps({"assignments": {"82010000": 3, "82010044": 1}, "version": 2})))
        self.assertEqual(out, {"assignments": {"82010100": 3}, "version": 2})


@unittest.skipUnless(GCC.is_file(), "devkitA64 is not installed")
class Symbols(unittest.TestCase):
    def test_names_change_in_the_symbol_table_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            source, out = Path(tmp) / "a.c", Path(tmp) / "a.o"
            source.write_text('extern void __imp__sub_82010000(void);\nconst char kept[] = "sub_82010000";\n'
                              'void sub_82010000(void) { __imp__sub_82010000(); }\nvoid sub_82010020(void) {}\n')
            subprocess.run([str(GCC), "-c", str(source), "-o", str(out)], check=True)
            before = out.read_bytes()
        names = {"82010000": "82010020", "82010020": "82010180"}
        after = rename_symbols(before, names)
        self.assertEqual(len(after), len(before))
        self.assertEqual({n for n in symbol_names(after) if "sub_" in n},
                         {"__imp__sub_82010020", "sub_82010020", "sub_82010180"})
        self.assertIn(b"sub_82010000", after)
        self.assertEqual(rename_symbols(after, {v: k for k, v in names.items()}), before)
        # More than 65279 sections (the real port object): the count is in the first section header.
        many = bytearray(before)
        sections, = struct.unpack_from("<Q", many, 0x28)
        count, = struct.unpack_from("<H", many, 0x3C)
        struct.pack_into("<H", many, 0x3C, 0)
        struct.pack_into("<Q", many, sections + 0x20, count)
        self.assertEqual(symbol_names(rename_symbols(bytes(many), names)), symbol_names(after))


if __name__ == "__main__":
    unittest.main()
