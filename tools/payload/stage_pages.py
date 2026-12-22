"""Puts the installer page and the prebuilt parts it downloads into one folder, as GitHub Pages serves it.

release.json names the parts with their sizes and hashes (installer/release.js). Nothing of the game goes in: a payload
that check_payload.py objects to stops the staging.
"""
import argparse
import hashlib
import json
import re
import shutil
import sys
import tempfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_payload import check  # noqa: E402

INSTALLER = Path(__file__).resolve().parents[2] / "installer"
PYODIDE_FILES = ("pyodide.mjs", "pyodide.asm.mjs", "pyodide.asm.wasm", "pyodide-lock.json", "python_stdlib.zip")
SITE_LIMIT = 10 ** 9  # GitHub Pages
IMPORT = re.compile(r"""(?:from\s+|import\s+|import\(\s*|new URL\(\s*)['"](\.{1,2}/[^'"]+\.js)['"]""")


def imports(script):
    return IMPORT.findall(script)


def manifest(archive, name):
    with zipfile.ZipFile(archive) as files:
        return json.loads(files.read(name))


def copy_page(site):
    shutil.copytree(INSTALLER, site, ignore=shutil.ignore_patterns("tests"))
    (site / ".nojekyll").touch()


def stage(payload, toolchain, pyodide, site):
    if site.exists():
        sys.exit(f"{site} already exists")
    if problems := check(payload):
        sys.exit("The payload may not be published:\n" + "\n".join(problems))
    built, tools = manifest(payload, "payload.json"), manifest(toolchain, "toolchain.json")
    if built["toolchain"] != tools["id"]:
        sys.exit(f"The payload is made for toolchain {built['toolchain']}, not {tools['id']}")
    if missing := [name for name in PYODIDE_FILES if not (pyodide / name).is_file()]:
        sys.exit("Pyodide lacks " + ", ".join(missing))
    python = hashlib.sha256(b"".join(hashlib.sha256((pyodide / name).read_bytes()).digest() for name in PYODIDE_FILES))

    site.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=site.parent) as scratch:
        root = Path(scratch) / "site"
        copy_page(root)

        def add(source, path):
            target = root / path
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
            data = target.read_bytes()
            return {"path": path, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}

        folder = f"pyodide/{python.hexdigest()[:20]}/"
        release = {
            "format": 1,
            "version": built["version"],
            "payload": {"id": built["id"], **add(payload, f"payload/{built['id']}/ac6-payload.zip")},
            "toolchain": {"id": tools["id"], **add(toolchain, f"toolchain/{tools['id']}/ac6-toolchain.zip")},
            "pyodide": {"folder": folder, "files": [add(pyodide / name, folder + name) for name in PYODIDE_FILES]},
        }
        (root / "release.json").write_text(json.dumps(release, indent=1) + "\n", encoding="utf-8", newline="\n")
        size = sum(path.stat().st_size for path in root.rglob("*") if path.is_file())
        if size > SITE_LIMIT:
            sys.exit(f"The site is {size / 1e6:.0f} MB, more than GitHub Pages allows")
        root.rename(site)
    return release, size


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("payload", type=Path)
    parser.add_argument("toolchain", type=Path)
    parser.add_argument("pyodide", type=Path, help="folder with " + ", ".join(PYODIDE_FILES))
    parser.add_argument("site", type=Path, help="new folder to write")
    args = parser.parse_args()
    release, size = stage(args.payload, args.toolchain, args.pyodide, args.site)
    print(f"{args.site}: version {release['version']}, payload {release['payload']['id']}, "
          f"toolchain {release['toolchain']['id']}, {size / 1e6:.0f} MB")


if __name__ == "__main__":
    main()
