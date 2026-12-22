import hashlib
import json
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import stage_pages  # noqa: E402


class StagePages(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.site = self.root / "_site"
        self.pyodide = self.root / "pyodide"
        self.pyodide.mkdir()
        for name in stage_pages.PYODIDE_FILES:
            (self.pyodide / name).write_bytes(b"pyodide " + name.encode())
        self.payload = self.zip("ac6-payload.zip", "payload.json", {"format": 1, "version": "1.0.3", "id": "p1", "toolchain": "t1"})
        self.toolchain = self.zip("ac6-toolchain.zip", "toolchain.json", {"format": 1, "id": "t1"})
        check = mock.patch.object(stage_pages, "check", return_value=[])
        self.check = check.start()
        self.addCleanup(check.stop)

    def zip(self, name, manifest, content):
        path = self.root / name
        with zipfile.ZipFile(path, "w") as archive:
            archive.writestr(manifest, json.dumps(content))
        return path

    def stage(self):
        stage_pages.stage(self.payload, self.toolchain, self.pyodide, self.site)

    def test_the_site(self):
        self.stage()
        release = json.loads((self.site / "release.json").read_text())
        self.assertEqual((release["format"], release["version"]), (1, "1.0.3"))
        self.assertEqual(release["payload"]["path"], "payload/p1/ac6-payload.zip")
        self.assertEqual(release["toolchain"]["path"], "toolchain/t1/ac6-toolchain.zip")
        self.assertRegex(release["pyodide"]["folder"], r"^pyodide/[0-9a-f]{20}/$")
        for file in [release["payload"], release["toolchain"], *release["pyodide"]["files"]]:
            data = (self.site / file["path"]).read_bytes()
            self.assertEqual((file["size"], file["sha256"]), (len(data), hashlib.sha256(data).hexdigest()))
        self.assertTrue((self.site / "index.html").is_file())
        self.assertTrue((self.site / "build/worker.js").is_file())
        self.assertTrue((self.site / ".nojekyll").is_file())
        self.assertFalse((self.site / "tests").exists())

    def test_another_pyodide_gets_another_folder(self):
        folders = set()
        for text in (b"one", b"two"):
            (self.pyodide / "pyodide.mjs").write_bytes(text)
            self.site = self.root / text.decode()
            self.stage()
            folders.add(json.loads((self.site / "release.json").read_text())["pyodide"]["folder"])
        self.assertEqual(len(folders), 2)

    def test_every_module_the_page_loads_is_there(self):
        self.stage()
        for script in self.site.rglob("*.js"):
            if "pyodide" in script.parts:
                continue
            for name in stage_pages.imports(script.read_text(encoding="utf-8")):
                self.assertTrue((script.parent / name).is_file(), f"{script.name} loads {name}")

    def test_a_payload_with_game_files_stops_it(self):
        self.check.return_value = ["default.xex is a game file"]
        with self.assertRaisesRegex(SystemExit, "default.xex is a game file"):
            self.stage()
        self.assertFalse(self.site.exists())

    def test_the_wrong_toolchain_stops_it(self):
        self.toolchain = self.zip("ac6-toolchain.zip", "toolchain.json", {"format": 1, "id": "t2"})
        with self.assertRaisesRegex(SystemExit, "t1.*t2"):
            self.stage()

    def test_a_missing_pyodide_file_stops_it(self):
        (self.pyodide / "python_stdlib.zip").unlink()
        with self.assertRaisesRegex(SystemExit, "python_stdlib.zip"):
            self.stage()

    def test_too_large_for_pages(self):
        with mock.patch.object(stage_pages, "SITE_LIMIT", 1000), self.assertRaisesRegex(SystemExit, "GitHub Pages"):
            self.stage()
        self.assertFalse(self.site.exists())

    def test_an_existing_folder_is_left_alone(self):
        self.site.mkdir()
        (self.site / "mine.txt").write_text("keep")
        with self.assertRaisesRegex(SystemExit, "exists"):
            self.stage()
        self.assertEqual((self.site / "mine.txt").read_text(), "keep")


if __name__ == "__main__":
    unittest.main()
