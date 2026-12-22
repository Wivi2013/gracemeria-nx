import hashlib
import json
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pack_toolchain

TOOLS = ["clang.js", "clang.wasm", "lld.js", "lld.wasm", "rexglue.js", "rexglue.wasm", "spirv-cross.js",
         "spirv-cross.wasm", "xenos-recomp.js", "xenos-recomp.wasm", "shader-cache.js", "shader-cache.wasm"]
LICENCES = ["LICENSE-DXC.txt", "LICENSE-LLVM.txt", "LICENSE-SPIRV-Cross.txt", "LICENSE-uam.txt"]


class PackToolchain(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name) / "toolchain"
        (self.folder / "clang-include").mkdir(parents=True)
        for name in [*TOOLS, "clang-include/arm_neon.h", *LICENCES]:
            (self.folder / name).write_bytes(name.encode())
        self.out = Path(folder.name) / "new folder" / "ac6-toolchain.zip"

    def pack(self):
        return pack_toolchain.pack(self.folder, self.out, llvm="19.1.5", emsdk="7.0.5")

    def test_manifest_describes_every_file(self):
        manifest = self.pack()
        self.assertEqual((manifest["format"], manifest["llvm"], manifest["emsdk"]), (1, "19.1.5", "7.0.5"))
        self.assertRegex(manifest["id"], r"^[0-9a-f]{20}$")
        with zipfile.ZipFile(self.out) as archive:
            self.assertEqual(json.loads(archive.read("toolchain.json")), manifest)
            self.assertEqual(set(archive.namelist()), {*manifest["files"], "toolchain.json"})
            for name, entry in manifest["files"].items():
                data = archive.read(name)
                self.assertEqual(entry, {"size": len(data), "sha256": hashlib.sha256(data).hexdigest()})

    def test_same_input_same_zip_and_changed_tool_changes_id(self):
        first, data = self.pack(), self.out.read_bytes()
        self.assertEqual(self.pack(), first)
        self.assertEqual(self.out.read_bytes(), data)
        (self.folder / "lld.wasm").write_bytes(b"other")
        self.assertNotEqual(self.pack()["id"], first["id"])

    def test_missing_tool_or_licence_is_refused(self):
        for name in [*TOOLS, *LICENCES]:
            data = (self.folder / name).read_bytes()
            (self.folder / name).unlink()
            with self.subTest(name), self.assertRaisesRegex(SystemExit, name):
                self.pack()
            (self.folder / name).write_bytes(data)


if __name__ == "__main__":
    unittest.main()
