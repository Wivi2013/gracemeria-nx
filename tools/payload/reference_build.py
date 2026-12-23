import argparse
import json
import shutil
import subprocess
import sys
import time
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

LLVM = Path("C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Tools/Llvm/x64/bin")
DEVKIT = Path("C:/devkitPro")
REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools" / "editions"))
from translate import rename_symbols  # noqa: E402

TITLE, AUTHOR = "Ace Combat 6", "Wivi2013"


def arguments(tree, name, values):
    args = []
    for line in (tree / name).read_text().splitlines():
        value = values.get(line, line)
        args += value if isinstance(value, list) else [value]
    return args


def run(command, cwd):
    done = subprocess.run([str(c) for c in command], cwd=cwd, capture_output=True, text=True)
    if done.returncode:
        raise SystemExit(f"{Path(command[0]).name} failed:\n{done.stderr[-4000:]}")
    return done.stderr


def unpack(payload, generated, tree):
    if tree.exists():
        shutil.rmtree(tree)
    tree.mkdir(parents=True)
    with zipfile.ZipFile(payload) as archive:
        archive.extractall(tree)
    shutil.copytree(generated, tree / "src" / "app" / "generated")


def compile_game(tree, objects, jobs):
    if objects.exists():
        shutil.rmtree(objects)
    objects.mkdir(parents=True)
    steps = json.loads((tree / "compile" / "steps.json").read_text())
    clang, pch = LLVM / "clang++.exe", objects / steps["pch"]["out"]
    started = time.time()
    run([clang, *arguments(tree, steps["pch"]["args"], {"$SRC": steps["pch"]["src"], "$OUT": str(pch)})], tree)

    def compile_one(step):
        begun = time.time()
        warnings = run([clang, *arguments(tree, step["args"], {
            "$SRC": step["src"], "$OUT": str(objects / step["obj"]), "$PCH": str(pch)})], tree)
        return time.time() - begun, step["obj"], warnings

    with ThreadPoolExecutor(jobs) as pool:
        results = list(pool.map(compile_one, steps["compile"]))
    print(f"compile: {len(results)} objects in {time.time() - started:.0f} s, {sum(r[0] for r in results):.0f} s of "
          f"work, longest {max(results)[:2]}, {sum(bool(r[2]) for r in results)} with warnings")


def link_nro(tree, objects, out):
    steps = json.loads((tree / "compile" / "steps.json").read_text())
    elf, stripped, nacp = out / "renut.elf", out / "renut.stripped.elf", out / "ac6.nacp"
    started = time.time()
    print(run([LLVM / "ld.lld.exe", *arguments(tree, "link/link_args.txt", {
        "$OUT": str(elf), "$GAME_OBJS": [str(objects / s["obj"]) for s in steps["compile"]]})], tree), end="")
    print(f"link: {time.time() - started:.1f} s")
    version = json.loads((tree / "payload.json").read_text())["version"]
    run([LLVM / "llvm-strip.exe", "--strip-all", elf, "-o", stripped], out)
    run([DEVKIT / "tools/bin/nacptool.exe", "--create", TITLE, AUTHOR, version, nacp], out)
    run([DEVKIT / "tools/bin/elf2nro.exe", stripped, out / "ac6.nro", f"--nacp={nacp}",
         f"--icon={DEVKIT / 'libnx/default_icon.jpg'}"], out)
    print(f"{out / 'ac6.nro'}: {(out / 'ac6.nro').stat().st_size / 1e6:.1f} MB")


def use_edition(tree, name):
    """What installer/build/edition.js does."""
    folder = tree / "editions" / name
    names = json.loads((folder / "symbols.json").read_text())
    for path in folder.rglob("*"):
        if path.is_file() and path.name != "symbols.json":
            shutil.copyfile(path, tree / path.relative_to(folder))
    port = tree / "obj" / "port.o"
    port.write_bytes(rename_symbols(port.read_bytes(), names))


def reference_build(payload, generated, out, jobs, edition=None):
    """Builds ac6.nro as the browser does, with native LLVM: only the payload and the regenerated game code go in."""
    unpack(payload, generated, out / "tree")
    if edition:
        use_edition(out / "tree", edition)
    compile_game(out / "tree", out / "obj", jobs)
    link_nro(out / "tree", out / "obj", out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--payload", type=Path, required=True)
    parser.add_argument("--generated", type=Path, default=REPO / "app" / "generated")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--edition", help="another disc's build (eu); --generated is then that game's code")
    a = parser.parse_args()
    reference_build(a.payload.resolve(), a.generated.resolve(), a.out.resolve(), a.jobs, a.edition)
