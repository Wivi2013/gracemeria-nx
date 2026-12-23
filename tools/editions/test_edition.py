import os
import re
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import edition  # noqa: E402
from address_map import Image  # noqa: E402
from missed_functions import missed, registered  # noqa: E402

SRC = edition.REPO / "app" / "src"
# Compiled in the browser from the edition's own copies; everything else is finished code that both discs share.
IN_BROWSER = re.compile(r"^(main\.cpp|renut_app\.h|cpu/banjo_hot_\w+\.(cpp|h)|cpu/hot/.*)$")
COMMENT = re.compile(r"//[^\n]*|/\*.*?\*/", re.S)
# Of the other games this port's base was made for: no build of this port compiles them.
NOT_BUILT = {"cpu/banjo_reverb_native.cpp", "me/banjo_me_hooks.cpp", "renut_engine/hooks.cpp", "renut_engine/townsfolk.cpp"}
RAW = re.compile(r"0x(82[0-9A-Fa-f]{6})(?![0-9A-Fa-f])")


@unittest.skipUnless((edition.IMAGES / "eu_image.bin").is_file(), "the two games' images are not here")
class SharedCode(unittest.TestCase):
    def test_no_fixed_address_that_moves_on_another_disc(self):
        addresses = edition.translator("eu").addresses
        found = set()
        for path in SRC.rglob("*"):
            name = path.relative_to(SRC).as_posix()
            if path.suffix not in (".cpp", ".h", ".inc") or IN_BROWSER.match(name) or name in NOT_BUILT:
                continue
            for digits in RAW.findall(COMMENT.sub("", path.read_text(encoding="utf-8"))):
                address = int(digits, 16)
                if addresses.in_game(address) and addresses.find(address) != address:
                    found.add(f"{name} {digits.upper()}")
        self.assertEqual(sorted(found), [])

    def test_the_tables_main_cpp_names_are_the_editions_own(self):
        text = (SRC / "main.cpp").read_text(encoding="utf-8")
        there = edition.translator("eu").text(text)
        for name, us, eu in (("format_table", "0x82067F28", "0x82067F48"), ("full_viewport", "0x82067FA8", "0x82067FC8")):
            self.assertIn(f"gracemeria_{name}_address = {us};", text)
            self.assertIn(f"gracemeria_{name}_address = {eu};", there)

class MissedFunctions(unittest.TestCase):
    def check(self, name, generated):
        found = missed(Image((edition.IMAGES / f"{name}_image.bin").read_bytes()), registered(generated))
        self.assertEqual([f"{a:08X}" for a in sorted(found)], [])

    @unittest.skipUnless((edition.IMAGES / "us_image.bin").is_file(), "the game's image is not here")
    def test_every_function_the_games_data_points_at_is_there(self):
        self.check("us", edition.REPO / "app" / "generated")

    @unittest.skipUnless("EU_GENERATED" in os.environ, "EU_GENERATED: the European game's app/generated")
    def test_the_same_in_the_european_game(self):
        self.check("eu", os.environ["EU_GENERATED"])


if __name__ == "__main__":
    unittest.main()
