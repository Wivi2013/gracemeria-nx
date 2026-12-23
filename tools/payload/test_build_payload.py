import json
import os
import re
import subprocess
import sys
import tempfile
import tomllib
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "editions"))
import build_payload  # noqa: E402
from translate import symbol_names  # noqa: E402
from check_payload import check  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
BUILD_DIR = Path(os.environ.get("PAYLOAD_BUILD_DIR", REPO / "app" / "out" / "switch-clang-spike"))
PORT_OBJECT = Path(os.environ.get("PAYLOAD_PORT_OBJECT", REPO / "out" / "payload" / "port.o"))
READELF = "C:/devkitPro/devkitA64/bin/aarch64-none-elf-readelf.exe"
CLANG = "C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Tools/Llvm/x64/bin/clang++.exe"


class PortObjectInputs(unittest.TestCase):
    def test_finished_code_of_the_builds_own_link(self):
        tree = build_payload.Tree(BUILD_DIR)
        with tempfile.TemporaryDirectory() as tmp:
            inputs = [Path(p) for p in build_payload.port_object_inputs(tree, Path(tmp))]
            self.assertEqual([p for p in inputs if not p.is_file()], [])
            self.assertEqual([p for p in inputs if build_payload.has_lto(p)], [])
        game = {tree.path(o).resolve() for o in tree.game_objects}
        self.assertEqual([p for p in inputs if p.resolve() in game], [])
        self.assertTrue(any(".ltrans" in p.name for p in inputs))

    def test_missing_finished_code_is_refused(self):
        tree = build_payload.Tree(BUILD_DIR)
        with tempfile.TemporaryDirectory() as tmp:
            link_map = Path(tmp) / "renut.map"
            link_map.write_text("LOAD C:/nowhere/ltrans0000.ltrans.o\n")
            with self.assertRaisesRegex(SystemExit, "ltrans0000"):
                build_payload.finished_objects(link_map)
            link_map.write_text("LOAD crti.o\n")
            with self.assertRaisesRegex(SystemExit, "no finished"):
                build_payload.finished_objects(link_map)


class BuildPayload(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not PORT_OBJECT.is_file():
            raise AssertionError(f"no port object at {PORT_OBJECT}: run tools/payload/build_payload.bat first")
        cls.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.dir = Path(cls.tmp.name).resolve()
        cls.zip = cls.dir / "a.zip"
        cls.manifest = build_payload.build(BUILD_DIR, cls.zip, "1.0.3", port_object=PORT_OBJECT)
        cls.tree = cls.dir / "tree"
        with zipfile.ZipFile(cls.zip) as archive:
            archive.extractall(cls.tree)
        cls.steps = json.loads((cls.tree / "compile" / "steps.json").read_text())

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_the_settings_and_the_shader_list_they_name(self):
        settings = tomllib.loads((self.tree / "ac6.toml").read_text())
        self.assertEqual((settings["banjo_renderer"], settings["renut_gpu_backend"]), ("renut", "deko3d"))
        self.assertEqual([k for k in settings if re.search("diag|profile|census|capture|misses|verify", k)], [])
        name = settings["s4ep2_prepare_shaders_list"]
        lines = (self.tree / "shaders" / name).read_text().splitlines()
        self.assertGreater(len(lines), 2000)
        for line in lines:
            self.assertRegex(line, r"^(vs|ps)_[0-9A-F]{16} (\d+=\d+(,\d+=\d+)*)?$")

    def test_manifest_ids_stable(self):
        again = build_payload.build(BUILD_DIR, self.dir / "b.zip", "1.0.3", port_object=PORT_OBJECT)
        self.assertRegex(self.manifest["id"], r"^[0-9a-f]{20}$")
        self.assertEqual(again["id"], self.manifest["id"])
        self.assertEqual((self.dir / "b.zip").read_bytes(), self.zip.read_bytes())

    def test_manifest_header(self):
        stored = json.loads((self.tree / "payload.json").read_text())
        self.assertEqual(stored, self.manifest)
        self.assertEqual((stored["format"], stored["version"], stored["toolchain"]), (1, "1.0.3", "unset"))

    def test_the_european_edition_replaces_files_of_the_payload(self):
        folder = self.tree / "editions" / "eu"
        names = json.loads((folder / "symbols.json").read_text())
        self.assertEqual(names["821F15A8"], "821F1610")
        self.assertEqual(len(set(names.values())), len(names))
        used = {n[-8:] for n in symbol_names((self.tree / "obj" / "port.o").read_bytes())
                if re.fullmatch(r"(__imp__)?sub_[0-9A-F]{8}", n)}
        self.assertEqual(used, set(names))
        files = [p.relative_to(folder) for p in folder.rglob("*") if p.is_file() and p.name != "symbols.json"]
        self.assertGreater(len(files), 10)
        for path in files:
            with self.subTest(str(path)):
                self.assertTrue((self.tree / path).is_file())
                self.assertNotEqual((self.tree / path).read_bytes(), (folder / path).read_bytes())
        self.assertIn("XT@823B68C8", (folder / "ac6.toml").read_text())

    def test_no_game_files(self):
        self.assertEqual(check(self.zip), [])

    def test_port_object_not_lto(self):
        port = str(self.tree / "obj" / "port.o")
        header = subprocess.run([READELF, "-hW", port], capture_output=True, text=True, check=True).stdout
        self.assertRegex(header, r"Type:\s+REL")
        sections = subprocess.run([READELF, "-SW", port], capture_output=True, text=True, check=True).stdout
        self.assertNotIn(".gnu.lto_", sections)
        self.assertIsNone(re.search(r"\]\s+\.debug_", sections))

    def test_no_paths_of_this_computer(self):
        for path in [*self.tree.glob("link/*"), *self.tree.glob("compile/*")]:
            with self.subTest(path.name):
                self.assertIsNone(re.search(r"\b[A-Za-z]:[\\/]", path.read_text()))

    def test_link_args_name_only_payload_files(self):
        args = (self.tree / "link" / "link_args.txt").read_text().splitlines()
        self.assertEqual(args.count("$GAME_OBJS"), 1)
        self.assertEqual(args.count("$OUT"), 1)
        self.assertLess(args.index("obj/port.o"), args.index("$GAME_OBJS"))
        for arg in args:
            if arg.endswith((".o", ".a", ".ld")):
                self.assertTrue((self.tree / arg).is_file(), arg)

    def test_every_game_source_has_a_step(self):
        names = [step["src"] for step in self.steps["compile"]]
        self.assertEqual(len(names), 76)
        self.assertEqual(len(set(names)), 76)
        for step in self.steps["compile"]:
            self.assertTrue((self.tree / step["args"]).is_file())
            if "/generated/" not in step["src"]:
                self.assertTrue((self.tree / step["src"]).is_file(), step["src"])

    def test_sources_complete(self):
        generated = REPO / "app" / "generated"
        subprocess.run(["cmd", "/c", "mklink", "/J", str(self.tree / "src" / "app" / "generated"), str(generated)],
                       check=True, capture_output=True)
        try:
            resource = subprocess.run([CLANG, "-print-resource-dir"], capture_output=True, text=True,
                                      check=True).stdout.strip()
            seen = set()
            for step in self.steps["compile"]:
                if step["args"] in seen:
                    continue
                seen.add(step["args"])
                args = [a for a in (self.tree / step["args"]).read_text().splitlines()]
                if "-include-pch" in args:
                    at = args.index("-include-pch")
                    args[at:at + 2] = ["-include", self.steps["pch"]["src"]]
                args = [a for a in args if a not in ("-c", "$SRC", "-o", "$OUT")]
                run = subprocess.run([CLANG, *args, "-M", step["src"]], cwd=self.tree, capture_output=True, text=True)
                self.assertEqual(run.returncode, 0, run.stderr[:2000])
                deps = run.stdout.replace("\\\n", " ").replace("\\ ", "\0").split()[1:]
                outside = [d for d in (d.replace("\0", " ") for d in deps)
                           if Path(d).is_absolute() and not Path(d).is_relative_to(resource)]
                self.assertEqual(outside, [])
            self.assertEqual(len(seen), 5)
        finally:
            os.rmdir(self.tree / "src" / "app" / "generated")


if __name__ == "__main__":
    unittest.main()
