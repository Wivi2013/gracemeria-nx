"""Rewrites the port's lists and sources from the USA/Japan game's addresses to another edition's (address_map.py)."""
import json
import re
import struct

ADDRESS = re.compile(r"(sub_|0x|(?<![0-9A-Za-z]))(82[0-9A-Fa-f]{6})(?![0-9A-Fa-f])")
FUNCTION_END = re.compile(r'^"0x(82[0-9A-Fa-f]{6})" = \{ end = 0x(82[0-9A-Fa-f]{6}) \}')
SYMBOL = re.compile(rb"(?:__imp__)?sub_(82[0-9A-F]{6})\0")


class Translator:
    """`us_functions`, `eu_functions`: the starts of the functions the recompiler made of each game."""

    def __init__(self, addresses, us_functions, eu_functions):
        self.addresses, self.us_functions, self.eu_functions = addresses, us_functions, eu_functions

    def _one(self, match, strict):
        prefix, digits = match[1], match[2]
        address = int(digits, 16)
        if prefix != "0x" and address not in self.us_functions:     # a name from another game this port's base was for
            return f"{prefix}FE{digits[2:]}" if address in self.eu_functions else match[0]
        there = self.addresses.find(address)
        if there is None:
            if strict and self.addresses.in_game(address):
                raise ValueError(f"{digits} has no counterpart in this edition")
            return match[0]
        return f"{prefix}{there:08X}"

    def text(self, text, strict=True):
        return ADDRESS.sub(lambda m: self._one(m, strict), text)

    def toml(self, text):
        out = []
        for line in text.split("\n"):
            code, hash_, comment = line.partition("#")
            entry = FUNCTION_END.match(code)
            if entry:
                start, end = int(entry[1], 16), int(entry[2], 16)
                there = int(self.text("0x" + entry[1]), 16)
                code = f'"0x{there:08X}" = {{ end = 0x{there + end - start:08X} }}' + code[entry.end():]
            else:
                code = self.text(code)
            out.append(code + hash_ + comment)
        return "\n".join(out)

    def _keys(self, values, prefix=""):
        out = {}
        for key, value in values.items():
            there = self.addresses.code(int(key.removeprefix(prefix), 16))
            if there is not None:
                out[f"{prefix}{there:08X}"] = value
        return out

    def activity(self, text):
        data = json.loads(text)
        data["activity"] = self._keys(data["activity"], "sub_")
        return json.dumps(data, sort_keys=True) + "\n"

    def partition(self, text):
        data = json.loads(text)
        data["assignments"] = self._keys(data["assignments"])
        return json.dumps(data, indent=2, sort_keys=True) + "\n"


def _tables(data):
    """((offset, size) of the symbols, (offset, size) of their names) in an ELF64 object."""
    sections, = struct.unpack_from("<Q", data, 0x28)
    size, count = struct.unpack_from("<HH", data, 0x3A)
    count = count or struct.unpack_from("<Q", data, sections + 0x20)[0]     # too many for the ELF header
    headers = [struct.unpack_from("<IIQQQQII", data, sections + size * i) for i in range(count)]
    symbols = next(h for h in headers if h[1] == 2)
    return symbols[4:6], headers[symbols[6]][4:6]


def symbol_names(data):
    (symbols, size), (names, _) = _tables(data)
    out = []
    for at in range(symbols, symbols + size, 24):
        start = names + struct.unpack_from("<I", data, at)[0]
        out.append(data[start:data.index(b"\0", start)].decode())
    return out


def rename_symbols(data, names):
    """The object with its functions' symbols renamed; `names`: {digits: digits}. The names keep their length."""
    _, (offset, size) = _tables(data)

    def one(match):
        digits = match[1].decode()
        return match[0].replace(match[1], names.get(digits, digits).encode())

    return data[:offset] + SYMBOL.sub(one, data[offset:offset + size]) + data[offset + size:]
