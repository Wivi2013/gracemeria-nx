"""The browser's recompiler must write the same files as the full native one.
WEB_REXGLUE: folder of rexglue.js/.wasm, or a native build of sdk/tool/web. NODE: node.exe."""
import filecmp
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))
from ro_constants import import_records  # noqa: E402

WORK = Path("E:/Gracemeria-NX/work")
FULL = Path(os.environ.get("REXGLUE_EXE", WORK / "tool-build/out/bin/rexglue.exe"))
WEB = Path(os.environ.get("WEB_REXGLUE", REPO / "out/toolchain"))
NODE = os.environ.get("NODE", str(WORK / "toolchain/node/node-v24.19.0-win-x64/node.exe"))
APP_ITEMS = ["CMakeLists.txt", "renut_manifest.toml", "renut_config.toml", "overrides.toml", "config", "src",
             "assets/default.xex", "assets/default.xexp", "generated/codegen.partition.json"]
STAMPS = {"codegen.times.json", "codegen.d", "codegen.stamp", "codegen.build.stamp"}


def stage(app):
    for item in APP_ITEMS:
        source, target = REPO / "app" / item, app / item
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copytree(source, target) if source.is_dir() else shutil.copy2(source, target)


def run_native(exe, folder):
    stage(folder / "app")
    result = subprocess.run([str(exe), "codegen", "--ignore-stamp", "renut_manifest.toml"], cwd=folder / "app",
                            env=dict(os.environ, REXGLUE_DUMP_IMAGE=str(folder / "renut_image.bin")),
                            capture_output=True, text=True, encoding="utf-8", errors="replace")
    if result.returncode:
        raise RuntimeError(f"{exe}: {result.returncode}\n{result.stdout[-3000:]}{result.stderr[-3000:]}")
    (folder / "app/generated").rename(folder / "generated")
    return result.stdout + result.stderr


def run_web(folder):
    if WEB.is_file():
        return run_native(WEB, folder)
    stage(folder / "app")
    result = subprocess.run([NODE, str(REPO / "tools/toolchain/run_rexglue.mjs"), str(WEB), str(folder / "app"),
                             str(folder)], capture_output=True, text=True, encoding="utf-8", errors="replace")
    if result.returncode:
        raise RuntimeError(f"wasm: {result.returncode}\n{result.stdout[-3000:]}{result.stderr[-3000:]}")
    return result.stdout


def files(root):
    return {p.relative_to(root).as_posix() for p in root.rglob("*") if p.is_file() and p.name not in STAMPS}


class RexglueWeb(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = Path(tempfile.mkdtemp(dir=WORK / "toolchain"))
        (cls.folder / "full").mkdir()
        (cls.folder / "web").mkdir()
        with ThreadPoolExecutor() as pool:
            full = pool.submit(run_native, FULL, cls.folder / "full")
            web = pool.submit(run_web, cls.folder / "web")
            cls.full_log, cls.web_log = full.result(), web.result()
        print(cls.web_log.strip().splitlines()[-1])

    @classmethod
    def tearDownClass(cls):
        if not os.environ.get("KEEP"):
            shutil.rmtree(cls.folder)

    def test_same_files(self):
        full, web = self.folder / "full/generated", self.folder / "web/generated"
        self.assertEqual(files(full), files(web))
        self.assertGreater(len(files(full)), 60)
        different = [n for n in sorted(files(full)) if not filecmp.cmp(full / n, web / n, shallow=False)]
        self.assertEqual(different, [])

    def test_same_image(self):
        full, web = ((self.folder / side / "renut_image.bin").read_bytes() for side in ("full", "web"))
        self.assertEqual(len(full), len(web))
        # The full tool gives imported kernel variables an address of its own kernel. The passes that read the image skip
        # these records (tools/ro_constants.py import_records), and the console's loader fills them in.
        records = import_records(str(REPO / "app/assets/default.xex"))
        words = {0x82000000 + i for i in range(0, len(full), 4) if full[i:i + 4] != web[i:i + 4]}
        self.assertEqual({hex(a) for a in words - set(records)}, set())


if __name__ == "__main__":
    unittest.main()
