import hashlib
import io
import json
import sys
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import publish_pages  # noqa: E402
import stage_pages  # noqa: E402


def release(tag, *assets, draft=False):
    return {"tag_name": tag, "draft": draft, "assets": [{"name": name} for name in assets]}


class PublishPages(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.site = Path(folder.name) / "_site"
        self.files = {
            ("v2", "ac6-payload.zip"): self.zip("payload.json", {"format": 1, "version": "2", "id": "p2", "toolchain": "t1"}),
            ("v1", "ac6-payload.zip"): self.zip("payload.json", {"format": 1, "version": "1", "id": "p1", "toolchain": "t1"}),
            ("toolchain-t1", "ac6-toolchain.zip"): self.zip("toolchain.json", {"format": 1, "id": "t1"}),
        }
        self.releases = [release("toolchain-t1", "ac6-toolchain.zip"), release("v3", "ac6-payload.zip", draft=True),
                         release("v2", "ac6-payload.zip"), release("v1", "ac6-payload.zip")]
        packed = io.BytesIO()
        with tarfile.open(fileobj=packed, mode="w:bz2") as archive:
            for name in stage_pages.PYODIDE_FILES:
                item = tarfile.TarInfo(f"pyodide/{name}")
                item.size = len(name)
                archive.addfile(item, io.BytesIO(name.encode()))
        self.pyodide = packed.getvalue()
        for patch in (mock.patch.object(stage_pages, "check", return_value=[]),
                      mock.patch.object(publish_pages, "releases", lambda repository: self.releases),
                      mock.patch.object(publish_pages, "download_asset", self.asset),
                      mock.patch.object(publish_pages, "download", lambda url: self.pyodide),
                      mock.patch.object(publish_pages, "PYODIDE_SHA256", hashlib.sha256(self.pyodide).hexdigest())):
            patch.start()
            self.addCleanup(patch.stop)

    @staticmethod
    def zip(name, content):
        packed = io.BytesIO()
        with zipfile.ZipFile(packed, "w") as archive:
            archive.writestr(name, json.dumps(content))
        return packed.getvalue()

    def asset(self, repository, tag, name, path):
        if (tag, name) not in self.files:
            raise SystemExit(f"{tag} has no {name}")
        path.write_bytes(self.files[tag, name])

    def publish(self):
        publish_pages.publish("someone/somewhere", self.site)

    def test_the_newest_published_payload_with_its_toolchain(self):
        self.publish()
        made = json.loads((self.site / "release.json").read_text())
        self.assertEqual((made["version"], made["payload"]["id"], made["toolchain"]["id"]), ("2", "p2", "t1"))
        self.assertEqual(len(made["pyodide"]["files"]), len(stage_pages.PYODIDE_FILES))

    def test_no_release_yet_still_gives_the_page(self):
        self.releases = [release("toolchain-t1", "ac6-toolchain.zip")]
        self.publish()
        self.assertTrue((self.site / "index.html").is_file())
        self.assertTrue((self.site / ".nojekyll").is_file())
        self.assertFalse((self.site / "tests").exists())
        self.assertFalse((self.site / "release.json").exists())

    def test_a_toolchain_that_was_never_released_stops_it(self):
        del self.files["toolchain-t1", "ac6-toolchain.zip"]
        with self.assertRaisesRegex(SystemExit, "toolchain-t1"):
            self.publish()
        self.assertFalse(self.site.exists())

    def test_another_pyodide_stops_it(self):
        with mock.patch.object(publish_pages, "PYODIDE_SHA256", "0" * 64), self.assertRaisesRegex(SystemExit, "Pyodide"):
            self.publish()
        self.assertFalse(self.site.exists())


if __name__ == "__main__":
    unittest.main()
