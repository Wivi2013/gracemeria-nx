"""The game's shaders as a file beside the NRO (deko3d_glsl.bin, version 2), and the empty table built into the NRO in
their place, so that neither the NRO's prebuilt part nor the payload holds anything made from the game's shaders.

    shader_package.py package <version 1 deko3d_glsl.bin> <shader_cache_switch.cpp> <deko3d_glsl.bin out>
    shader_package.py empty <shader_cache_switch.cpp out>

Version 2 is version 1 (tools/deko3d_shader_package.py) plus the shader table; banjo_renut_deko3d.cpp's OpenInstalled
reads it. The package is game data and is never distributed.
"""
import re
import struct
import sys
from pathlib import Path

LAYOUT = 7
LEVEL = 12
TAG = b"renut7-bnxglsl1\0"
NUMBER = re.compile(r"0x[0-9A-Fa-f]+|\d+")

EMPTY_TABLE = f"""#include "shader_cache.h"
ShaderCacheEntry g_shaderCacheEntries[1] = {{}};
ShaderVertexInput g_shaderVertexInputs[1] = {{}};
ShaderLiteral g_shaderLiterals[1] = {{}};
const uint8_t g_compressedDxilCache[] = {{0}};
const size_t g_dxilCacheCompressedSize = 0;
const size_t g_dxilCacheDecompressedSize = 0;
const uint8_t g_compressedSpirvCache[] = {{0}};
const size_t g_spirvCacheCompressedSize = 0;
const size_t g_spirvCacheDecompressedSize = 0;
const size_t g_shaderCacheEntryCount = 0;
extern const uint32_t g_shaderCacheLayout = {LAYOUT};
"""


def version1_package(shaders, level=LEVEL):
    """The version 1 package of `shaders` ({"vs_<hash>" or "ps_<hash>": GLSL bytes}), as tools/deko3d_shader_package.py
    makes it with the zstd program. Needs Python 3.14, as the browser's is."""
    from compression import zstd
    raw = sum(map(len, shaders.values()))
    trained = zstd.train_dict(shaders.values(), max(4096, min(131072, raw // 100)))
    dictionary = trained.dict_content + bytes(-len(trained.dict_content) % 8)
    compressor = zstd.ZstdCompressor(level, zstd_dict=trained)
    entries, data = bytearray(), bytearray()
    for name, text in sorted(shaders.items(), key=lambda item: item[0][3:]):
        frame = compressor.compress(text, zstd.ZstdCompressor.FLUSH_FRAME)
        constants = [0] * 8
        for number in re.findall(rb"#define SPIRV_CROSS_CONSTANT_ID_(\d+) ", text):
            if 1000 <= int(number) < 1256:
                word, bit = divmod(int(number) - 1000, 32)
                constants[word] |= 1 << bit
        entries += struct.pack("<QIIII8I", int(name[3:], 16), len(data), len(frame), len(text),
                               4 if name.startswith("ps_") else 0, *constants)
        data += frame + bytes(-len(frame) % 8)
    table = 32 + len(dictionary)
    header = struct.pack("<4s7I", b"BDKG", 1, len(shaders), len(trained.dict_content), table, table + len(entries), 0, 0)
    return b"".join((header, dictionary, entries, data))


def rows(source, name):
    body = re.search(rf"\b{name}\[\] = \{{\n(.*?)^\}};", source, re.S | re.M)[1]
    return [[int(n, 0) for n in NUMBER.findall(line)] for line in body.splitlines()]


def installed_package(version1, table_source):
    magic, version, count, dict_size, table, data, _, _ = struct.unpack_from("<4s7I", version1)
    if magic != b"BDKG" or version != 1:
        raise ValueError("not a version 1 shader package")
    if not re.search(rf"\bg_shaderCacheLayout = {LAYOUT};", table_source):
        raise ValueError(f"the shader table's layout is not {LAYOUT}")
    # An entry's numbers: hash, four cache offsets and sizes, then the 24 the renderer needs.
    numbers = {row[0]: row[5:] for row in rows(table_source, "g_shaderCacheEntries")}
    inputs, literals = rows(table_source, "g_shaderVertexInputs"), rows(table_source, "g_shaderLiterals")
    info = bytearray(struct.pack("<16s2I", TAG, len(inputs), len(literals)))
    for i in range(count):
        shader, = struct.unpack_from("<Q", version1, table + 56 * i)
        if shader not in numbers:
            raise ValueError(f"shader {shader:016X} is not in the shader table")
        info += struct.pack("<24I", *numbers[shader])
    info += b"".join(struct.pack("<6BH", *row) for row in inputs)
    info += b"".join(struct.pack("<5I", *row) for row in literals)
    info_at = table + 56 * count
    new_data = (info_at + len(info) + 7) & ~7
    header = struct.pack("<4s7I", b"BDKG", 2, count, dict_size, table, new_data, info_at, len(info))
    return b"".join((header, version1[32:info_at], info, bytes(new_data - info_at - len(info)), version1[data:]))


def main(argv):
    if argv[1:2] == ["package"] and len(argv) == 5:
        package = installed_package(Path(argv[2]).read_bytes(), Path(argv[3]).read_text(encoding="utf-8"))
        Path(argv[4]).parent.mkdir(parents=True, exist_ok=True)
        Path(argv[4]).write_bytes(package)
        print(f"{argv[4]}: {len(package)} bytes")
    elif argv[1:2] == ["empty"] and len(argv) == 3:
        Path(argv[2]).parent.mkdir(parents=True, exist_ok=True)
        Path(argv[2]).write_bytes(EMPTY_TABLE.encode())
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
