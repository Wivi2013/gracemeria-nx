import hashlib
import json
import re
import struct
import sys
import zipfile
from pathlib import Path, PurePosixPath

MANIFEST = "payload.json"
FORBIDDEN_DIRS = ("generated", "assets", "pgo", "pgo-inplace", "captures")
FORBIDDEN_EXTENSIONS = {".xex", ".xexp", ".iso", ".pac", ".tbl", ".dds", ".xpr", ".bin"}
FORBIDDEN_MAGIC = (b"XEX2", b"XEX1", b"LIVE", b"PIRS", b"CON ", b"MICROSOFT*XBOX*MEDIA")
SHADER_PACKAGE = re.compile(rb"BDKG[\x01-\x0f]\0\0\0(?!\0\0\0\0)")
SHADER_TABLES = {"g_deko3dGlslPackage", "g_compressedSpirvCache", "g_shaderCacheEntries", "g_shaderVertexInputs",
                 "g_shaderLiterals"}
GAME_SYMBOL = re.compile(r"(?:^|[_\d])(?:sub|loc|n)_8[0-9A-F]{7}(?![0-9A-Fa-f])")

HOOK = re.compile(rb"\b\w*HOOK\w*\s*\(\s*(sub_8[0-9A-F]{7})\b")
LOCAL_STATIC = re.compile(r"_Z(?:GV)?Z12(sub_8[0-9A-F]{7})E")


def defined_symbols(data):
    """(name, contents) of each defined symbol; the contents are empty where the file stores none."""
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        return []
    shoff, = struct.unpack_from("<Q", data, 0x28)
    shentsize, shnum = struct.unpack_from("<HH", data, 0x3A)
    if shnum == 0 and shoff:
        shnum, = struct.unpack_from("<Q", data, shoff + 0x20)
    sections = [struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * shentsize) for i in range(shnum)]
    symbols = []
    extended = {link: offset for _, kind, _, _, offset, _, link, _, _, _ in sections if kind == 18}
    for table, (_, kind, _, _, offset, size, link, _, _, entsize) in enumerate(sections):
        if kind not in (2, 11) or not entsize:
            continue
        strtab = sections[link]
        str_offset = strtab[4]
        for i in range(size // entsize):
            name_off, _, _, shndx, value, length = struct.unpack_from("<IBBHQQ", data, offset + i * entsize)
            if shndx == 0 or not name_off:
                continue
            end = data.index(b"\0", str_offset + name_off)
            contents = b""
            if shndx == 0xFFFF and table in extended:
                shndx, = struct.unpack_from("<I", data, extended[table] + i * 4)
            elif shndx >= 0xFF00:
                shndx = shnum
            if shndx < shnum and sections[shndx][1] != 8:
                contents = data[sections[shndx][4] + value:sections[shndx][4] + value + length]
            symbols.append((data[str_offset + name_off:end].decode("utf-8", "replace"), contents))
    return symbols


def object_members(data):
    if data[:8] != b"!<arch>\n":
        return [data]
    members, pos = [], 8
    while pos + 60 <= len(data):
        size = int(data[pos + 48:pos + 58].decode().strip() or 0)
        members.append(data[pos + 60:pos + 60 + size])
        pos += 60 + size + (size & 1)
    return members


def is_game_symbol(name, hooks):
    """A name the recompiler gives, unless it is a hand-written hook (or a static inside one) whose source ships too."""
    local = LOCAL_STATIC.match(name)
    return bool(GAME_SYMBOL.search(name)) and (local[1] if local else name) not in hooks


def check(zip_path):
    problems = []
    with zipfile.ZipFile(zip_path) as archive:
        names = [i.filename for i in archive.infolist() if not i.is_dir()]
        manifest = None
        if MANIFEST in names:
            try:
                manifest = json.loads(archive.read(MANIFEST))
            except ValueError:
                problems.append(f"{MANIFEST}: not valid JSON")
        else:
            problems.append(f"{MANIFEST}: missing")
        listed = (manifest or {}).get("files", {}) if isinstance(manifest, dict) else {}
        hooks = {m.decode() for name in names if name.startswith("src/") and name.endswith((".cpp", ".h"))
                 for m in HOOK.findall(archive.read(name))}
        for name in names:
            if name == MANIFEST:
                continue
            path = PurePosixPath(name)
            data = archive.read(name)
            if any(part in FORBIDDEN_DIRS for part in path.parts[:-1]):
                problems.append(f"{name}: game-derived directory")
            if path.suffix.lower() in FORBIDDEN_EXTENSIONS:
                problems.append(f"{name}: game file type {path.suffix}")
            if any(data.startswith(magic) for magic in FORBIDDEN_MAGIC):
                problems.append(f"{name}: Xbox 360 container or executable")
            if SHADER_PACKAGE.search(data):
                problems.append(f"{name}: holds a package of translated game shaders")
            for member in object_members(data):
                symbols = defined_symbols(member)
                tables = sorted({s for s, contents in symbols if s in SHADER_TABLES and any(contents)})
                if tables:
                    problems.append(f"{name}: holds tables of the game shaders ({', '.join(tables)})")
                hits = sorted({s for s, _ in symbols if is_game_symbol(s, hooks)})
                if hits:
                    problems.append(f"{name}: defines recompiled game symbols ({', '.join(hits[:3])})")
                    break
            if manifest is not None:
                entry = listed.get(name)
                if entry is None:
                    problems.append(f"{name}: not listed in {MANIFEST}")
                elif entry.get("size") != len(data) or entry.get("sha256") != hashlib.sha256(data).hexdigest():
                    problems.append(f"{name}: size or SHA-256 differs from {MANIFEST}")
        for name in listed:
            if name not in names:
                problems.append(f"{name}: listed in {MANIFEST} but missing")
    return problems


def main(argv):
    if len(argv) != 2:
        print("usage: check_payload.py <payload.zip>")
        return 2
    problems = check(Path(argv[1]))
    for problem in problems:
        print(problem)
    if not problems:
        print("clean")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
