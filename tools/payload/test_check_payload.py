import hashlib
import json
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_payload import check  # noqa: E402

GCC = "C:/devkitPro/devkitA64/bin/aarch64-none-elf-gcc.exe"


def manifest_for(files):
    return json.dumps({
        "format": 1,
        "files": {name: {"size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
                  for name, data in files.items()},
    }).encode()


class CheckPayload(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def make_zip(self, files, manifest=True):
        path = self.dir / f"payload{len(list(self.dir.iterdir()))}.zip"
        with zipfile.ZipFile(path, "w") as z:
            for name, data in files.items():
                z.writestr(name, data)
            if manifest:
                z.writestr("payload.json", manifest_for(files))
        return path

    def elf_with_symbol(self, name, defined=True):
        src = self.dir / "s.c"
        body = f"int {name}(void) {{ return 1; }}\n" if defined else f"int {name}(void);\nint f(void) {{ return {name}(); }}\n"
        src.write_text(body)
        out = self.dir / "s.o"
        subprocess.run([GCC, "-c", str(src), "-o", str(out)], check=True)
        return out.read_bytes()

    def test_hook_with_its_source_is_allowed(self):
        files = {"obj/port.o": self.elf_with_symbol("sub_822466D0"),
                 "src/app/src/hooks.cpp": b"REX_HOOK_RAW(sub_822466D0) {\n}\n"}
        self.assertEqual(check(self.make_zip(files)), [])

    def test_recompiled_body_of_a_hooked_function(self):
        files = {"obj/port.o": self.elf_with_symbol("__imp__sub_822466D0"),
                 "src/app/src/hooks.cpp": b"REX_HOOK_RAW(sub_822466D0) {\n}\n"}
        self.assertTrue(any("__imp__sub_822466D0" in p for p in check(self.make_zip(files))))

    def test_hook_of_another_function(self):
        files = {"obj/port.o": self.elf_with_symbol("sub_822466D0"),
                 "src/app/src/hooks.cpp": b"REX_HOOK_RAW(sub_82194F40) {\n}\n"}
        self.assertTrue(check(self.make_zip(files)))

    def test_game_symbol_in_object_with_many_sections(self):
        src, out = self.dir / "many.s", self.dir / "many.o"
        src.write_text("".join(f'.section .text.s{i},"ax"\n.word 0\n' for i in range(66000))
                       + ".globl sub_822466D0\nsub_822466D0:\n.word 0\n")
        subprocess.run([GCC, "-c", str(src), "-o", str(out)], check=True)
        problems = check(self.make_zip({"obj/port.o": out.read_bytes()}))
        self.assertTrue(any("sub_822466D0" in p for p in problems), problems)

    def test_clean_zip(self):
        self.assertEqual(check(self.make_zip({"lib/libnx.a": b"!<arch>\n"})), [])

    def test_generated_path(self):
        problems = check(self.make_zip({"app/generated/renut_recomp.0.cpp": b"x"}))
        self.assertTrue(any("generated/" in p for p in problems), problems)

    def test_hot_copy(self):
        self.assertTrue(check(self.make_zip({"app/generated/hot/n_822466D0.h": b"x"})))

    def test_xex_magic(self):
        self.assertTrue(check(self.make_zip({"misc/a.bin": b"XEX2" + b"\0" * 60})))

    def test_stfs_magic(self):
        self.assertTrue(check(self.make_zip({"misc/b.bin": b"LIVE" + b"\0" * 60})))

    def test_iso_ext(self):
        self.assertTrue(check(self.make_zip({"x/disc.iso": b"\0"})))

    def test_manifest_mismatch(self):
        path = self.dir / "mismatch.zip"
        with zipfile.ZipFile(path, "w") as z:
            z.writestr("lib/libnx.a", b"changed")
            z.writestr("payload.json", manifest_for({"lib/libnx.a": b"original"}))
        problems = check(path)
        self.assertTrue(any("lib/libnx.a" in p for p in problems), problems)

    def test_unlisted_file(self):
        path = self.dir / "unlisted.zip"
        with zipfile.ZipFile(path, "w") as z:
            z.writestr("lib/libnx.a", b"a")
            z.writestr("extra.txt", b"b")
            z.writestr("payload.json", manifest_for({"lib/libnx.a": b"a"}))
        problems = check(path)
        self.assertTrue(any("extra.txt" in p for p in problems), problems)

    def test_missing_manifest(self):
        self.assertTrue(check(self.make_zip({"lib/libnx.a": b"a"}, manifest=False)))

    def test_symbol_names(self):
        self.assertTrue(check(self.make_zip({"obj/port.o": self.elf_with_symbol("sub_82316A78")})))

    def test_undefined_game_symbol_is_allowed(self):
        self.assertEqual(check(self.make_zip({"obj/port.o": self.elf_with_symbol("sub_82316A78", defined=False)})), [])

    def object_from(self, source):
        src, out = self.dir / "d.c", self.dir / "d.o"
        src.write_text(source)
        subprocess.run([GCC, "-c", str(src), "-o", str(out)], check=True)
        return out.read_bytes()

    def test_translated_shader_package_in_an_object(self):
        data = self.object_from('const char renamed[64] = "BDKG\\1\\0\\0\\0\\374\\12";\n')
        self.assertTrue(any("game shaders" in p for p in check(self.make_zip({"obj/port.o": data}))))

    def test_translated_shader_package_as_a_file(self):
        data = b"BDKG" + (2).to_bytes(4, "little") + (2812).to_bytes(4, "little") + bytes(64)
        self.assertTrue(any("game shaders" in p for p in check(self.make_zip({"inputs/shaders.dat": data}))))

    def test_shader_tables(self):
        for name in ("g_deko3dGlslPackage", "g_compressedSpirvCache", "g_shaderCacheEntries", "g_shaderVertexInputs",
                     "g_shaderLiterals"):
            data = self.object_from(f"int {name}[64] = {{1}};\n")
            self.assertTrue(any(name in p for p in check(self.make_zip({"obj/port.o": data}))), name)

    def test_shader_table_in_object_with_many_sections(self):
        src, out = self.dir / "table.s", self.dir / "table.o"
        src.write_text("".join(f'.section .text.s{i},"ax"\n.word 0\n' for i in range(66000))
                       + '.section .data.table,"aw"\n.globl g_shaderCacheEntries\ng_shaderCacheEntries:\n.word 1\n'
                         ".size g_shaderCacheEntries, 4\n")
        subprocess.run([GCC, "-c", str(src), "-o", str(out)], check=True)
        problems = check(self.make_zip({"obj/port.o": out.read_bytes()}))
        self.assertTrue(any("g_shaderCacheEntries" in p for p in problems), problems)

    def test_empty_shader_tables_and_the_ports_own_shaders_are_allowed(self):
        data = self.object_from('int g_shaderCacheEntries[16] = {0}, g_shaderLiterals[5] = {0};\n'
                                'const unsigned char g_compressedSpirvCache[1] = {0};\n'
                                'extern const char g_deko3dGlslPackage[]; const char *f(void) { return g_deko3dGlslPackage; }\n'
                                'const char magic[] = "BDKG", host[64] = "BDK3\\5";\n')
        self.assertEqual(check(self.make_zip({"obj/port.o": data})), [])


if __name__ == "__main__":
    unittest.main()
