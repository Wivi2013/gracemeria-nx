import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import shader_package  # noqa: E402
from check_payload import SHADER_TABLES, defined_symbols  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
SHADERS = REPO / "app" / "out" / "renut_switch"
GXX = "C:/devkitPro/devkitA64/bin/aarch64-none-elf-g++.exe"

ZERO8 = "{ 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0 }"
TABLE = f'''#include "shader_cache.h"
ShaderCacheEntry g_shaderCacheEntries[] = {{
\t{{ 0x20, 9, 9, 9, 9, 1, 0x2, 0x3, {{ 0x4, 0x5, 0x6, 0x7, 0x8, 0x9, 0xA, 0xB }}, {{ 0xC, 0xD, 0xE, 0xF, 0x10, 0x11, 0x12, 0x13 }}, 0, 1, 1, 1, 0x2 }},
\t{{ 0xF000000000000001, 9, 9, 9, 9, 0, 0x0, 0x0, {ZERO8}, {ZERO8}, 1, 1, 0, 1, 0x0 }},
}};
ShaderVertexInput g_shaderVertexInputs[] = {{
\t{{ 1, 2, 3, 4, 5, 6, 700 }},
\t{{ 0, 0, 95, 0, 0, 0, 0 }},
}};
ShaderLiteral g_shaderLiterals[] = {{
\t{{ 254, {{ 0x3F800000, 0x0, 0x1, 0xFFFFFFFF }} }},
\t{{ 255, {{ 0x0, 0x0, 0x0, 0x0 }} }},
}};
extern const uint32_t g_shaderCacheLayout = 7;
'''


def version1(hashes):
    """A version 1 package: a 5-byte dictionary, then one 8-byte frame per shader."""
    table, data = 40, 40 + 56 * len(hashes)
    out = struct.pack("<4s7I", b"BDKG", 1, len(hashes), 5, table, data, 0, 0) + b"dict!\0\0\0"
    for i, h in enumerate(hashes):
        out += struct.pack("<QIIII8I", h, i * 8, 7, 100 + i, 4 * i, *([i] * 8))
    return out + b"".join(b"frame%02d\0" % i for i in range(len(hashes)))


def read(package):
    """What banjo_renut_deko3d.cpp's OpenInstalled reads, with its checks."""
    magic, version, count, dict_size, table, data, info, info_size = struct.unpack_from("<4s7I", package)
    assert magic == b"BDKG" and version == 2 and 32 + dict_size <= table
    tag, inputs, literals = struct.unpack_from("<16s2I", package, info)
    assert tag == b"renut7-bnxglsl1\0" and 24 + 96 * count + 8 * inputs + 20 * literals == info_size
    assert info + info_size <= len(package) and table + 56 * count <= len(package)
    at = info + 24
    entries = [struct.unpack_from("<QIIII8I", package, table + 56 * i) for i in range(count)]
    return {"dict": package[32:32 + dict_size],
            "frames": {e[0]: package[data + e[1]:data + e[1] + e[2]] for e in entries},
            "entries": [(e[0], *e[2:]) for e in entries],
            "info": {e[0]: struct.unpack_from("<24I", package, at + 96 * i) for i, e in enumerate(entries)},
            "inputs": [struct.unpack_from("<6BH", package, at + 96 * count + 8 * i) for i in range(inputs)],
            "literals": [struct.unpack_from("<5I", package, at + 96 * count + 8 * inputs + 20 * i)
                         for i in range(literals)]}


class InstalledPackage(unittest.TestCase):
    def test_small_package(self):
        got = read(shader_package.installed_package(version1([0x20, 0xF000000000000001]), TABLE))
        self.assertEqual(got["dict"], b"dict!")
        self.assertEqual(got["frames"], {0x20: b"frame00", 0xF000000000000001: b"frame01"})
        self.assertEqual(got["entries"][1], (0xF000000000000001, 7, 101, 4, *([1] * 8)))
        self.assertEqual(got["info"][0x20], (1, 2, 3, *range(4, 20), 0, 1, 1, 1, 2))
        self.assertEqual(got["inputs"], [(1, 2, 3, 4, 5, 6, 700), (0, 0, 95, 0, 0, 0, 0)])
        self.assertEqual(got["literals"][0], (254, 0x3F800000, 0, 1, 0xFFFFFFFF))

    def test_shader_without_a_table_entry_is_refused(self):
        with self.assertRaisesRegex(ValueError, "0000000000000021"):
            shader_package.installed_package(version1([0x20, 0x21]), TABLE)

    def test_another_table_layout_is_refused(self):
        with self.assertRaisesRegex(ValueError, "layout"):
            shader_package.installed_package(version1([0x20]), TABLE.replace("Layout = 7", "Layout = 8"))

    @unittest.skipUnless(SHADERS.is_dir(), "no game shaders here")
    def test_all_the_games_shaders(self):
        package = shader_package.installed_package((SHADERS / "deko3d_glsl.bin").read_bytes(),
                                                   (SHADERS / "shader_cache_switch.cpp").read_text())
        got = read(package)
        self.assertEqual((len(got["info"]), len(got["inputs"]), len(got["literals"])), (2812, 6446, 2767))
        self.assertEqual([e[0] for e in got["entries"]], sorted(got["info"]))


@unittest.skipIf(sys.version_info < (3, 14), "needs compression.zstd: node installer/tests/python.test.js")
class Version1Package(unittest.TestCase):
    def test_shaders_come_back(self):
        from compression import zstd
        shaders = {f"{'ps' if i % 2 else 'vs'}_{0xF000000000000000 - i * 977:016X}":
                   (f"#version 460\n#define SPIRV_CROSS_CONSTANT_ID_{1000 + i % 256} true\n"
                    f"#define SPIRV_CROSS_CONSTANT_ID_901 7\nvoid main() {{ gl_Position = vec4({i}.0); }}\n" * 4).encode()
                   for i in range(300)}
        package = shader_package.version1_package(shaders)
        magic, version, count, dict_size, table, data, _, _ = struct.unpack_from("<4s7I", package)
        self.assertEqual((magic, version, count), (b"BDKG", 1, 300))
        dictionary = zstd.ZstdDict(package[32:32 + dict_size])
        entries = [struct.unpack_from("<QIIII8I", package, table + 56 * i) for i in range(count)]
        self.assertEqual([e[0] for e in entries], sorted(int(n[3:], 16) for n in shaders))
        for shader, offset, packed, size, stage, *mask in entries:
            name = f"{'ps' if stage else 'vs'}_{shader:016X}"
            frame = package[data + offset:data + offset + packed]
            self.assertEqual(zstd.decompress(frame, zstd_dict=dictionary), shaders[name])
            self.assertEqual((offset % 8, size, stage), (0, len(shaders[name]), 4 if name.startswith("ps_") else 0))
            constant = (0xF000000000000000 - shader) // 977 % 256
            self.assertEqual(mask, [1 << constant % 32 if word == constant // 32 else 0 for word in range(8)])


@unittest.skipUnless(Path(GXX).is_file(), "no devkitA64 here")
class EmptyTable(unittest.TestCase):
    def test_same_names_and_no_shader_data(self):
        with tempfile.TemporaryDirectory() as tmp:
            source, obj = Path(tmp) / "t.cpp", Path(tmp) / "t.o"
            source.write_text(shader_package.EMPTY_TABLE)
            subprocess.run([GXX, "-c", "-I", str(REPO / "app/src/renut_engine/gpu/shaders"), str(source), "-o", str(obj)],
                           check=True)
            symbols = dict(defined_symbols(obj.read_bytes()))
        real = (SHADERS / "shader_cache_switch.cpp").read_text()
        for name in ("g_shaderCacheEntryCount", "g_shaderCacheLayout", "g_spirvCacheCompressedSize",
                     "g_spirvCacheDecompressedSize", "g_dxilCacheCompressedSize", "g_dxilCacheDecompressedSize",
                     "g_compressedDxilCache", *(SHADER_TABLES - {"g_deko3dGlslPackage"})):
            self.assertIn(name, real)
            self.assertEqual(any(symbols[name]), name == "g_shaderCacheLayout", name)


if __name__ == "__main__":
    unittest.main()
