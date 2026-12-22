import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
import unittest
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SCRATCH = Path(os.environ.get("REPRO_SCRATCH", "E:/Gracemeria-NX/work/repro"))
REXGLUE = Path(os.environ.get("REXGLUE_EXE", "E:/Gracemeria-NX/work/tool-build/out/bin/rexglue.exe"))
PYTHON = os.environ.get("REPRO_PYTHON", "C:/Users/Wivi2013/AppData/Local/Programs/Python/Python310/python.exe")
IGNORED_NAMES = {"codegen.times.json", "codegen.d", "codegen.stamp", "codegen.build.stamp", "post_codegen.tools"}
PAYLOAD = os.environ.get("REPRO_PAYLOAD")
APP_ITEMS = ["CMakeLists.txt", "renut_manifest.toml", "renut_config.toml", "overrides.toml", "config", "src"]


def tree_hashes(root):
    out = {}
    for path in sorted(root.rglob("*")):
        if path.is_file() and path.name not in IGNORED_NAMES:
            out[path.relative_to(root).as_posix()] = hashlib.sha256(path.read_bytes()).hexdigest()
    return out


def stage_scratch():
    if SCRATCH.exists():
        shutil.rmtree(SCRATCH)
    (SCRATCH / "app" / "assets").mkdir(parents=True)
    shutil.copytree(REPO / "tools", SCRATCH / "tools", ignore=shutil.ignore_patterns("__pycache__"))
    shutil.copytree(REPO / "sdk", SCRATCH / "sdk", ignore=shutil.ignore_patterns("out"))
    (SCRATCH / "sdk" / "out" / "win-amd64").mkdir(parents=True)
    shutil.copy2(REXGLUE, SCRATCH / "sdk" / "out" / "win-amd64" / "rexglue.exe")
    for dll in REXGLUE.parent.glob("*.dll"):
        shutil.copy2(dll, SCRATCH / "sdk" / "out" / "win-amd64" / dll.name)
    for item in APP_ITEMS:
        src = REPO / "app" / item
        if src.is_dir():
            shutil.copytree(src, SCRATCH / "app" / item)
        elif src.exists():
            shutil.copy2(src, SCRATCH / "app" / item)
    for name in ("default.xex", "default.xexp"):
        shutil.copy2(REPO / "app" / "assets" / name, SCRATCH / "app" / "assets" / name)
    (SCRATCH / "pgo-inplace").mkdir()
    sys.path.insert(0, str(REPO / "tools"))
    import pgo_activity
    pgo_activity.distill(str(REPO / "pgo-inplace"), str(REPO / "app" / "generated"),
                         str(SCRATCH / "pgo-inplace" / pgo_activity.DISTILLED))
    (SCRATCH / "app" / "generated").mkdir()
    shutil.copy2(REPO / "app" / "generated" / "codegen.partition.json",
                 SCRATCH / "app" / "generated" / "codegen.partition.json")


def stage_payload():
    """The browser's staging: nothing but the payload, the recompiler and the player's two files."""
    if SCRATCH.exists():
        shutil.rmtree(SCRATCH)
    SCRATCH.mkdir(parents=True)
    with zipfile.ZipFile(PAYLOAD) as archive:
        for name in archive.namelist():
            if name.startswith("src/"):
                target = SCRATCH / name[4:]
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(archive.read(name))
        for name, place in json.loads(archive.read("compile/steps.json"))["place"].items():
            (SCRATCH / place).parent.mkdir(parents=True, exist_ok=True)
            (SCRATCH / place).write_bytes(archive.read(name))
    (SCRATCH / "sdk" / "out" / "win-amd64").mkdir(parents=True)
    shutil.copy2(REXGLUE, SCRATCH / "sdk" / "out" / "win-amd64" / "rexglue.exe")
    (SCRATCH / "app" / "assets").mkdir()
    for name in ("default.xex", "default.xexp"):
        shutil.copy2(REPO / "app" / "assets" / name, SCRATCH / "app" / "assets" / name)


def regenerate():
    env = dict(os.environ, REXSDK_DIR=str(SCRATCH / "sdk"),
               REXGLUE_DUMP_IMAGE=str(SCRATCH / "out" / "renut_image.bin"))
    (SCRATCH / "out").mkdir(exist_ok=True)
    log = SCRATCH / "regen.log"
    with open(log, "w", encoding="utf-8") as stream:
        started = time.time()
        subprocess.run([str(SCRATCH / "sdk" / "out" / "win-amd64" / "rexglue.exe"), "codegen", "--ignore-stamp",
                        "renut_manifest.toml"], cwd=SCRATCH / "app", env=env, stdout=stream, stderr=stream, check=True)
        codegen_s = time.time() - started
        subprocess.run([PYTHON, str(SCRATCH / "tools" / "post_codegen.py")], cwd=SCRATCH, env=env,
                       stdout=stream, stderr=stream, check=True)
        stream.write(f"\n[repro] codegen {codegen_s:.1f} s, post_codegen {time.time() - started - codegen_s:.1f} s\n")


class RecompilerRepro(unittest.TestCase):
    def test_regenerated_tree_matches(self):
        self.assertTrue(REXGLUE.is_file(), f"no recompiler at {REXGLUE}")
        if os.environ.get("REPRO_COMPARE_ONLY") != "1":
            stage_payload() if PAYLOAD else stage_scratch()
            regenerate()
        expected = tree_hashes(REPO / "app" / "generated")
        actual = tree_hashes(SCRATCH / "app" / "generated")
        missing = sorted(expected.keys() - actual.keys())
        extra = sorted(actual.keys() - expected.keys())
        differ = sorted(k for k in expected.keys() & actual.keys() if expected[k] != actual[k])
        self.assertEqual((missing, extra, differ), ([], [], []),
                         f"missing {len(missing)} {missing[:5]}, extra {len(extra)} {extra[:5]}, "
                         f"differ {len(differ)} {differ[:5]}")


if __name__ == "__main__":
    unittest.main()
