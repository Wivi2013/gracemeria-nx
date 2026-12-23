"""Where a function, table or variable of the USA/Japan game (with its Title Update 2) is in another edition's program.

Made by comparing the two loaded images (REXGLUE_DUMP_IMAGE). The map holds addresses and sizes only.

  py -3.13 tools/editions/address_map.py out/editions/us_image.bin out/editions/eu_image.bin out/editions/eu_map.json
"""
import bisect
import collections
import difflib
import json
import struct
import sys
from pathlib import Path

BASE = 0x82000000
END = 0x83000000
LOADS_AND_STORES = {*range(32, 56), 58, 62}
WRITES_RT = {32, 33, 34, 35, 40, 41, 42, 43, 46, 58}
CODE = (".text", "BINK")
UNCONDITIONAL = {0x4E800020, 0x4E800420}


def is_address(word):
    return BASE <= word < END


class Image:
    def __init__(self, data):
        self.data = data
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        count, optional = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
        self.sections = {}
        for i in range(count):
            at = pe + 24 + optional + 40 * i
            size, start = struct.unpack_from("<2I", data, at + 8)
            self.sections[data[at:at + 8].rstrip(b"\0").decode()] = (BASE + start, size)
        self.functions = self._functions()

    def words(self, start, size):
        return struct.unpack_from(f">{size // 4}I", self.data, start - BASE)

    def section(self, address):
        for name, (start, size) in self.sections.items():
            if start <= address < start + size:
                return name
        return None

    def _functions(self):
        """[(start, size)]: the ones .pdata lists, and the small ones between them, cut where one ends."""
        return [f for name in CODE if name in self.sections for f in self._functions_of(*self.sections[name])]

    def _functions_of(self, text, text_size):
        table = self.words(*self.sections[".pdata"])
        listed = sorted((a, (w >> 8 & 0x3FFFFF) * 4) for a, w in zip(table[::2], table[1::2])
                        if text <= a < text + text_size)
        out, end = [], text
        for start, size in [*listed, (text + text_size & ~3, 0)]:
            if start > end:
                out += self._small(end, start)
            if size:
                out.append((start, size))
            end = max(end, start + size)
        return out

    def _small(self, start, end):
        out, begin = [], None
        for at, word in zip(range(start, end, 4), self.words(start, end - start)):
            if begin is None:
                if not word:
                    continue
                begin = at
            if word in UNCONDITIONAL or word >> 26 == 18 and not word & 1:
                out.append((begin, at + 4 - begin))
                begin = None
        if begin is not None:
            out.append((begin, end - begin))
        return out

    def shape(self, start, size):
        """The function's words without what depends on where things are: branch targets and image addresses."""
        out, high = [], set()
        for word in self.words(start, size):
            op, rt, ra, rb = word >> 26, word >> 21 & 31, word >> 16 & 31, word >> 11 & 31
            if is_address(word) and word >> 16 <= 0x8257:
                out.append(BASE)
            elif op == 18:
                out.append(word & 0xFC000003)
                if word & 1:
                    high -= set(range(14))
            elif op == 16:
                out.append(word & 0xFFFF0003)
            elif op == 15 and ra == 0:
                found = 0x8200 <= word & 0xFFFF <= 0x82FF
                (high.add if found else high.discard)(rt)
                out.append(word & 0xFFFF0000 if found else word)
            elif op in (14, 15):
                found = ra in high
                (high.add if found else high.discard)(rt)
                out.append(word & 0xFFFF0000 if found else word)
            elif op == 24:
                found = rt in high
                (high.add if found else high.discard)(ra)
                out.append(word & 0xFFFF0000 if found else word)
            elif op in LOADS_AND_STORES:
                out.append(word & 0xFFFF0000 if ra in high else word)
                if op in WRITES_RT:
                    high.discard(rt)
            else:
                if op == 31:
                    extended = word >> 1 & 1023
                    if extended == 444 and rt == rb:
                        (high.add if rt in high else high.discard)(ra)
                    elif extended in (266, 40):
                        (high.add if ra in high or rb in high else high.discard)(rt)
                    elif extended in (23, 87, 279, 343, 21):
                        high.discard(rt)
                out.append(word)
        while out and not out[-1]:
            out.pop()
        return tuple(out)

    def references(self, start, size):
        """[(instruction number, address)] a function makes with lis + addi / ori / a load or store."""
        out, high = [], {}
        for i, word in enumerate(self.words(start, size)):
            op, rt, ra = word >> 26, word >> 21 & 31, word >> 16 & 31
            low = (word & 0xFFFF) - ((word & 0x8000) << 1)
            if op == 15 and ra == 0:
                high[rt] = (word & 0xFFFF) << 16
                continue
            if op == 14 and ra in high or op in LOADS_AND_STORES and ra in high:
                out.append((i, high[ra] + (low & ~3 if op in (58, 62) else low) & 0xFFFFFFFF))
            elif op == 24 and rt in high:
                out.append((i, high[rt] | word & 0xFFFF))
            if op == 14 or op in WRITES_RT:
                high.pop(rt, None)
            elif op == 24:
                high.pop(ra, None)
            elif op == 31:
                high.pop(rt, None)
            elif op == 18 and word & 1:
                for register in range(13):
                    high.pop(register, None)
        return out


def match_functions(us, eu):
    shapes = [[image.shape(*f) for f in image.functions] for image in (us, eu)]
    out = {}
    for block in difflib.SequenceMatcher(None, *shapes, False).get_matching_blocks():
        for k in range(block.size):
            out[us.functions[block.a + k][0]] = eu.functions[block.b + k][0]
    return out


def match_table(us, eu, name, window=6, reach=900):
    """{address: address} of a section's equal words; words that are addresses count as equal."""
    (us_start, us_size), (eu_start, eu_size) = us.sections[name], eu.sections[name]
    a, b = ([BASE if is_address(w) else w for w in image.words(start, size)]
            for image, start, size in ((us, us_start, us_size), (eu, eu_start, eu_size)))
    out, i, j = {}, 0, 0
    while i < len(a) and j < len(b):
        if a[i] == b[j]:
            out[us_start + 4 * i] = eu_start + 4 * j
            i, j = i + 1, j + 1
            continue
        for total in range(1, reach):
            skip = next((x for x in range(total + 1) if len(run := a[i + x:i + x + window]) == window and any(run)
                         and run == b[j + total - x:j + total - x + window]), None)
            if skip is not None:
                i, j = i + skip, j + total - skip
                break
        else:
            break
    return out


class AddressMap:
    def __init__(self, functions, tables, variables, sections):
        self.functions = functions      # {start: (start there, size)}
        self.tables = tables            # [(first, last, shift)] of .rdata
        self.variables = variables      # {address: address there} seen in matched code
        self.sections = sections        # {name: (start, size)}
        self._starts = sorted(functions)
        self._table_starts = [t[0] for t in tables]
        self._variable_starts = sorted(a for a in variables if self._section(a) == ".data")

    @classmethod
    def from_images(cls, us_bytes, eu_bytes):
        us, eu = Image(us_bytes), Image(eu_bytes)
        sizes = dict(us.functions)
        matched = match_functions(us, eu)
        tables = match_table(us, eu, ".rdata")
        # Small equal functions can sit in another order: the tables that point at one say which is which.
        us_starts, eu_shapes = set(sizes), {f[0]: f for f in eu.functions}
        pointed = collections.defaultdict(collections.Counter)
        start, size = us.sections[".data"]
        same = {at: at for at in range(start, min(start + size, len(us.data) + BASE, len(eu.data) + BASE) & ~3, 4)} \
            if us.sections[".data"] == eu.sections[".data"] else {}
        for at, there in (*tables.items(), *same.items()):
            word, other = us.words(at, 4)[0], eu.words(there, 4)[0]
            if word in us_starts and other in eu_shapes:
                pointed[word][other] += 1
        taken = set(matched.values())
        for start, votes in pointed.items():
            target = votes.most_common(1)[0][0]
            if start not in matched and target not in taken and \
                    us.shape(start, sizes[start]) == eu.shape(*eu_shapes[target]):
                matched[start] = target
                taken.add(target)
        votes = collections.defaultdict(collections.Counter)
        for start, there in matched.items():
            here, other = us.references(start, sizes[start]), eu.references(there, sizes[start])
            if len(here) == len(other):
                for (i, x), (j, y) in zip(here, other):
                    if i == j and is_address(x):
                        votes[x][y] += 1
        runs = []
        for at, there in sorted(tables.items()):
            if runs and runs[-1][1] + 4 == at and runs[-1][2] == there - at:
                runs[-1][1] = at
            else:
                runs.append([at, at, there - at])
        cls._rename_changed(us, eu, matched, sizes, votes)
        return cls({a: (b, sizes[a]) for a, b in matched.items()}, runs,
                   {a: c.most_common(1)[0][0] for a, c in votes.items()}, us.sections)

    @staticmethod
    def _rename_changed(us, eu, matched, sizes, votes):
        """A function whose code changed: the one unmatched function between the same two matched neighbours.
        Only its start is known."""
        us_order, eu_order = [f[0] for f in us.functions], [f[0] for f in eu.functions]
        eu_at = {a: i for i, a in enumerate(eu_order)}
        taken = set(matched.values())
        for i, start in enumerate(us_order[1:-1], 1):
            before, after = matched.get(us_order[i - 1]), matched.get(us_order[i + 1])
            if start in matched or before is None or after is None:
                continue
            if eu_at[after] - eu_at[before] == 2:
                target = eu_order[eu_at[before] + 1]
                if target not in taken:
                    matched[start] = target
                    sizes[start] = 4
                    taken.add(target)

    def _section(self, address):
        for name, (start, size) in self.sections.items():
            if start <= address < start + size:
                return name
        return None

    def code(self, address):
        i = bisect.bisect_right(self._starts, address) - 1
        if i < 0:
            return None
        start = self._starts[i]
        there, size = self.functions[start]
        return there + address - start if address < start + size else None

    def data(self, address):
        if self._section(address) == ".rdata":
            i = bisect.bisect_right(self._table_starts, address & ~3) - 1
            if i >= 0 and self.tables[i][0] <= address & ~3 <= self.tables[i][1]:
                return address + self.tables[i][2]
            return None
        if address in self.variables:
            return self.variables[address]
        if self._section(address) == ".data":       # between two known variables that moved by the same distance
            i = bisect.bisect_right(self._variable_starts, address)
            near = self._variable_starts[max(i - 1, 0):i + 1]
            shifts = {self.variables[a] - a for a in near}
            if len(near) == 2 and len(shifts) == 1:
                return address + shifts.pop()
        return None

    def find(self, address):
        section = self._section(address)
        return None if section is None else self.code(address) if section in CODE else self.data(address)

    def in_game(self, address):
        return self._section(address) is not None

    def save(self, path):
        Path(path).write_text(json.dumps({
            "functions": [[a, b, n] for a, (b, n) in sorted(self.functions.items())], "tables": self.tables,
            "variables": sorted(self.variables.items()), "sections": self.sections}) + "\n")

    @classmethod
    def load(cls, path):
        d = json.loads(Path(path).read_text())
        return cls({a: (b, n) for a, b, n in d["functions"]}, d["tables"], dict(d["variables"]),
                   {k: tuple(v) for k, v in d["sections"].items()})


if __name__ == "__main__":
    result = AddressMap.from_images(Path(sys.argv[1]).read_bytes(), Path(sys.argv[2]).read_bytes())
    result.save(sys.argv[3])
    print(f"{len(result.functions)} functions, {len(result.tables)} table runs, {len(result.variables)} variables")
