"""Packs the browser tools into ac6-toolchain.zip and writes toolchain.json beside them.
Usage: pack_toolchain.py <toolchain folder> <zip> --llvm 19.1.5 --emsdk 7.0.5"""
import argparse
import hashlib
import json
import zipfile
from pathlib import Path

TOOLS = ("clang", "lld", "rexglue", "shader-cache", "spirv-cross", "xenos-recomp")
LICENCES = ("LICENSE-DXC.txt", "LICENSE-LLVM.txt", "LICENSE-SPIRV-Cross.txt", "LICENSE-uam.txt")
REQUIRED = [f"{tool}.{kind}" for tool in TOOLS for kind in ("js", "wasm")] + list(LICENCES)
MANIFEST = "toolchain.json"


def pack(folder, out, llvm, emsdk):
    folder = Path(folder)
    missing = [name for name in REQUIRED if not (folder / name).is_file()]
    if missing:
        raise SystemExit(f"{folder}: missing {', '.join(missing)}")
    data = {p.relative_to(folder).as_posix(): p.read_bytes() for p in sorted(folder.rglob("*"))
            if p.is_file() and p.name != MANIFEST}
    files = {name: {"size": len(b), "sha256": hashlib.sha256(b).hexdigest()} for name, b in sorted(data.items())}
    manifest = {"format": 1, "llvm": llvm, "emsdk": emsdk,
                "id": hashlib.sha256(json.dumps(files, sort_keys=True).encode()).hexdigest()[:20], "files": files}
    data[MANIFEST] = (json.dumps(manifest, indent=1) + "\n").encode()
    (folder / MANIFEST).write_bytes(data[MANIFEST])
    Path(out).parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for name, content in sorted(data.items()):
            info = zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            archive.writestr(info, content)
    return manifest


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder")
    parser.add_argument("out")
    parser.add_argument("--llvm", required=True)
    parser.add_argument("--emsdk", required=True)
    args = parser.parse_args()
    result = pack(args.folder, args.out, args.llvm, args.emsdk)
    print(f"{args.out}: {Path(args.out).stat().st_size / 1e6:.1f} MB, {len(result['files'])} files, id {result['id']}")
