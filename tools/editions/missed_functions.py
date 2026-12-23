"""Functions that only a pointer in the game's data leads to, and that a recompiled edition does not have. The game stops
with "Call to invalid or unregistered function" when it calls one; the edition's overrides file has to name them.

  py -3.13 tools/editions/missed_functions.py out/editions/eu_image.bin <that edition's app/generated>
"""
import bisect
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from address_map import CODE, UNCONDITIONAL, Image  # noqa: E402

DATA = (".rdata", ".data", "BINKDATA")
ENTRY = re.compile(r"\{ 0x([0-9A-F]{8}), ")


def registered(generated):
    return {int(a, 16) for a in ENTRY.findall((Path(generated) / "renut_init.cpp").read_text(encoding="utf-8"))}


def missed(image, known):
    """{address: [where the data holds it]}"""
    code = [image.sections[name] for name in CODE]
    table = image.words(*image.sections[".pdata"])
    listed = sorted((a, a + (w >> 8 & 0x3FFFFF) * 4) for a, w in zip(table[::2], table[1::2]) if a)
    starts = [a for a, _ in listed]

    def candidate(a):
        if a % 4 or a in known or not any(start < a < start + size for start, size in code):
            return False
        at = bisect.bisect_right(starts, a) - 1
        if at >= 0 and a < listed[at][1]:
            return False        # inside a function: a label of its exception tables
        before, first = image.words(a - 4, 8)
        return bool(first) and (not before or before in UNCONDITIONAL or before >> 26 == 18 and not before & 1)

    found = {}
    for name in DATA:
        start, size = image.sections[name]
        for i, word in enumerate(image.words(start, size & ~3)):
            if candidate(word):
                found.setdefault(word, []).append(start + 4 * i)
    return found


if __name__ == "__main__":
    found = missed(Image(Path(sys.argv[1]).read_bytes()), registered(sys.argv[2]))
    for address, places in sorted(found.items()):
        print(f"0x{address:08X}  data {', '.join(f'0x{p:08X}' for p in places)}")
    sys.exit(bool(found))
