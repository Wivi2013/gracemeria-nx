"""For .github/workflows/installer-page.yml: the site folder from this repository's own releases.

The payload comes from the newest published release that has ac6-payload.zip, the toolchain from the release tagged
toolchain-<the id that payload names>. Before the first payload the page alone goes up, and says so itself.
"""
import hashlib
import json
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import stage_pages  # noqa: E402

PYODIDE_URL = "https://github.com/pyodide/pyodide/releases/download/314.0.8/pyodide-core-314.0.8.tar.bz2"
PYODIDE_SHA256 = "ff3e5f9d9bc8e98ff30b99515535fc24d375994f47a978c61975d653e162ca37"
PAYLOAD, TOOLCHAIN = "ac6-payload.zip", "ac6-toolchain.zip"


def releases(repository):
    return json.loads(subprocess.run(["gh", "api", f"repos/{repository}/releases?per_page=100"], check=True,
                                     stdout=subprocess.PIPE).stdout)


def download_asset(repository, tag, name, path):
    if subprocess.run(["gh", "release", "download", tag, "--repo", repository, "--pattern", name,
                       "--output", str(path)]).returncode:
        sys.exit(f"{name} could not be downloaded from the release {tag}")


def download(url):
    with urllib.request.urlopen(url, timeout=120) as response:
        return response.read()


def publish(repository, site):
    tag = next((release["tag_name"] for release in releases(repository)
                if not release["draft"] and any(asset["name"] == PAYLOAD for asset in release["assets"])), None)
    if tag is None:
        stage_pages.copy_page(site)
        print(f"No release has {PAYLOAD} yet: only the page goes up")
        return
    with tempfile.TemporaryDirectory() as scratch:
        scratch = Path(scratch)
        download_asset(repository, tag, PAYLOAD, scratch / PAYLOAD)
        wanted = stage_pages.manifest(scratch / PAYLOAD, "payload.json")["toolchain"]
        download_asset(repository, f"toolchain-{wanted}", TOOLCHAIN, scratch / TOOLCHAIN)
        packed = scratch / "pyodide.tar.bz2"
        packed.write_bytes(download(PYODIDE_URL))
        if hashlib.sha256(packed.read_bytes()).hexdigest() != PYODIDE_SHA256:
            sys.exit("Pyodide is not the expected file")
        pyodide = scratch / "pyodide"
        pyodide.mkdir()
        with tarfile.open(packed) as archive:
            for name in stage_pages.PYODIDE_FILES:
                (pyodide / name).write_bytes(archive.extractfile(f"pyodide/{name}").read())
        _, size = stage_pages.stage(scratch / PAYLOAD, scratch / TOOLCHAIN, pyodide, site)
        print(f"{tag} with toolchain {wanted}: {size / 1e6:.0f} MB")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: publish_pages.py <owner/repository> <new folder>")
    publish(sys.argv[1], Path(sys.argv[2]))
