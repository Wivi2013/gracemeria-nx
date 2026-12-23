import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path[:0] = [str(HERE), str(REPO / "tools"), str(REPO / "tools" / "clang_game"), str(REPO / "tools" / "editions")]
import clang_game  # noqa: E402
import edition  # noqa: E402
import pgo_activity  # noqa: E402
from check_payload import object_members  # noqa: E402

DEVKIT = Path("C:/devkitPro")
GCC_BIN = DEVKIT / "devkitA64" / "bin"
GXX = GCC_BIN / "aarch64-none-elf-g++.exe"
NINJA = Path("C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/Common7/IDE/CommonExtensions/"
             "Microsoft/CMake/Ninja/ninja.exe")
LLD = Path("C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Tools/Llvm/x64/bin/ld.lld.exe")
SOURCE_URL = "https://github.com/Wivi2013/gracemeria-nx"
MODULE_NAME = "renut"
KEPT_IN_PORT = ("src/renut_engine/dlc_install.cpp.obj",)
SYSTEM_LIBS = {
    "-lstdc++": "libstdc++.a", "-lm": "libm.a", "-lz": "libz.a", "-lnx": "libnx.a",
}
RECOMPILE_INPUTS = (
    "app/CMakeLists.txt", "app/renut_manifest.toml", "app/renut_config.toml", "app/overrides.toml",
    "app/config/**/*", "app/src/**/*", "sdk/src/**/*", "sdk/include/**/*", "tools/*.py",
)
RECOMPILER_ONLY = re.compile(r"^sdk/src/rexglue/|^sdk/src/.*_(win|posix)\.(cpp|h)$")
PLACED = {
    "inputs/activity.json": "pgo-inplace/activity.json",
    "inputs/codegen.partition.json": "app/generated/codegen.partition.json",
}


def posix(path):
    return str(path).replace("\\", "/")


class Tree:
    """What a configured and built Clang-game build directory links and compiles."""

    def __init__(self, build_dir):
        self.dir = Path(build_dir).resolve()
        text = (self.dir / "build.ninja").read_text(encoding="utf-8").replace("$\n", "")
        self.edges = {}
        for m in re.finditer(r"^build ((?:\$:|[^:\n])+): (\S+)([^\n]*)\n((?:  [^\n]*\n)*)", text, re.M):
            values = dict(line.strip().split(" = ", 1) for line in m[4].splitlines() if " = " in line)
            self.edges[m[1].split()[0]] = (m[2], m[3].replace("$:", ":").replace("$ ", " "), values)
        _, inputs, self.link = self.edges["renut"]
        self.objects = inputs.split(" | ")[0].split()
        self.libraries = self.link["LINK_LIBRARIES"].split()
        self.link_flags = re.findall(r'"[^"]*"|\S+', self.link["LINK_FLAGS"])
        if not any(o.endswith("gcc_tls_slot.cpp.obj") for o in self.objects):
            raise SystemExit(f"{self.dir}: not a BANJO_GAME_CLANG build (no gcc_tls_slot.cpp)")
        self.deps = self._deps()
        self.game_objects = [o for o in self.objects
                             if not o.endswith(KEPT_IN_PORT)
                             and any("/app/generated/" in d for d in self.deps.get(o, ()))]
        self.port_objects = [o for o in self.objects if o not in self.game_objects]

    def _deps(self):
        run = subprocess.run([NINJA, "-C", str(self.dir), "-t", "deps"], capture_output=True, text=True, check=True)
        deps, current = {}, None
        for line in run.stdout.splitlines():
            if line.startswith("    "):
                current.add(posix(os.path.normpath(self.dir / line.strip())))
            elif ": #deps" in line:
                current = deps.setdefault(posix(line.split(": #deps")[0]), set())
        return deps

    def path(self, name):
        path = Path(name)
        return path if path.is_absolute() else self.dir / path


def has_lto(path):
    return b".gnu.lto_" in Path(path).read_bytes()


def unique(items):
    return list(dict.fromkeys(items))


def project_libraries(tree):
    return unique(lib for lib in tree.libraries if not lib.startswith("-"))


def whole_archives(tree):
    flag = next(f for f in tree.link_flags if f.startswith("-Wl,--whole-archive,"))
    return flag.split(",")[2:-1]


def finished_objects(link_map):
    """The port's machine code after GCC's link-time optimisation, as the build's own link used it. (A separate
    `g++ -r -flinker-output=nolto-rel` crashes GCC 16.1 in lto-partition.cc.)"""
    link_map = Path(link_map)
    names = unique(re.findall(r"^LOAD (\S*\.ltrans\S*)", link_map.read_text(encoding="utf-8", errors="replace"), re.M))
    if not names:
        raise SystemExit(f"{link_map}: no finished LTO objects listed")
    for name in names:
        if not Path(name).is_file():
            raise SystemExit(f"{name}: used by the build's link but gone; rebuild it")
        if Path(name).stat().st_mtime > link_map.stat().st_mtime:
            raise SystemExit(f"{name}: newer than the build's link; rebuild it")
    return names


def port_object_inputs(tree, scratch):
    """Everything the build links apart from the game objects and the libraries that ship on their own."""
    whole = [Path(w) for w in whole_archives(tree)]
    archives = [tree.path(lib) for lib in project_libraries(tree) if lib.endswith(".a")]
    members = []
    for archive in unique(p.resolve() for p in [*whole, *archives]):
        if not has_lto(archive):
            continue
        for data in object_members(archive.read_bytes()):
            if data[:4] == b"\x7fELF" and b".gnu.lto_" not in data:
                members.append(scratch / f"{archive.stem}_{len(members)}.o")
                members[-1].write_bytes(data)
    objects = [tree.path(o) for o in [*tree.port_objects, *project_libraries(tree)] if not o.endswith(".a")]
    return [*(w for w in whole if not has_lto(w)), *finished_objects(tree.dir / "renut.map"), *members,
            *(o for o in objects if not has_lto(o))]


def make_port_object(build_dir, out):
    tree = Tree(build_dir)
    out = Path(out).resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        inputs = port_object_inputs(tree, Path(tmp))
        response = Path(tmp) / "port.rsp"
        response.write_text("\n".join(f'"{posix(a)}"' for a in [
            "-m", "aarch64elf", "-r", "--allow-multiple-definition", "--whole-archive", *inputs, "-o", out]),
            encoding="utf-8")
        subprocess.run([str(LLD), f"@{posix(response)}"], check=True)
    subprocess.run([str(GCC_BIN / "aarch64-none-elf-strip.exe"), "--strip-debug", str(out)], check=True)


def linker_script(text):
    """The GNU ld script of the build, for lld: a TLS segment, TLS data on the block's own alignment, no file bytes for
    the main thread's TLS copy, and only this target's RELR section."""
    align = "ALIGN(MAX(ALIGNOF(.tdata),ALIGNOF(.tbss)))"

    def swap(text, old, new):
        if text.count(old) != 1:
            raise SystemExit(f"linker script: expected one {old!r}, found {text.count(old)}")
        return text.replace(old, new)

    text = swap(text, "dyn    PT_DYNAMIC;", "dyn    PT_DYNAMIC;\n\ttls    PT_TLS;")
    text = swap(text, "*(.relr.*)", "*(.relr.dyn)")
    text = swap(text, f".main.tls {align} :", f".main.tls {align} (NOLOAD) :")
    text = swap(text, "\t.tdata :", f"\t.tdata {align} :")
    start, end = text.index("\t.tdata ALIGN"), text.index("\t.bss :")
    if text[start:end].count("} :data") != 2:
        raise SystemExit("linker script: .tdata/.tbss are not laid out as expected")
    return text[:start] + text[start:end].replace("} :data", "} :data :tls") + text[end:]


class Payload:
    def __init__(self, tree, root):
        self.tree, self.root = tree, root

    def add(self, name, data):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(data, Path):
            shutil.copyfile(data, path)
        else:
            path.write_bytes(data if isinstance(data, bytes) else data.encode("utf-8"))
        return name

    def place(self, path):
        """Payload path of a header or source outside app/generated; None for a compiler's own header."""
        path = Path(path).resolve()
        if path.is_relative_to(self.tree.dir):
            return "src/build/" + posix(path.relative_to(self.tree.dir))
        if path.is_relative_to(REPO):
            return "src/" + posix(path.relative_to(REPO))
        if path.is_relative_to(DEVKIT):
            return "sysroot/" + posix(path.relative_to(DEVKIT))
        return None

    def sources(self):
        files = set()
        for obj in [*self.tree.game_objects, "CMakeFiles/renut_recomp.dir/cmake_pch.hxx.gch"]:
            files |= self.tree.deps[obj]
        for pattern in RECOMPILE_INPUTS:
            files |= {posix(p) for p in REPO.glob(pattern) if p.is_file() and "__pycache__" not in p.parts
                      and not RECOMPILER_ONLY.match(posix(p.relative_to(REPO)))}
        for file in sorted(files):
            name = self.place(file)
            if name and "/app/generated/" not in file and not name.startswith("src/build/CMakeFiles/"):
                self.add(name, Path(file))

    def compile_args(self, values):
        words = re.findall(r'(?:[^\s"]|"[^"]*")+', " ".join((values["DEFINES"], values["INCLUDES"], values["FLAGS"])))
        out, i, pch = [], 0, False
        while i < len(words):
            word = words[i]
            if word == "-include" and words[i + 1].endswith("cmake_pch.hxx"):
                pch = True
                i += 2
                continue
            include = re.match(r"-I(.+)", word) or (word == "-isystem" and re.match(r"(.+)", words[i + 1]))
            if include:
                name = self.place(include[1])
                if name and (name == "src/app/generated" or (self.root / name).is_dir()):
                    out += ["-I" + name] if word != "-isystem" else ["-isystem", name]
                i += 1 if word != "-isystem" else 2
                continue
            if word not in clang_game.DROP and not word.startswith(clang_game.DROP_PREFIX):
                out.append(word.replace('\\"', '"'))
            i += 1
        out += ["--target=aarch64-none-elf", "-nostdlibinc"]
        system = clang_game.devkit_includes(str(GXX))[1::2]
        for directory in system:
            if (self.root / self.place(directory)).is_dir():
                out += ["-isystem", self.place(directory)]
        return [*out, "-Wno-unknown-warning-option", "-fno-addrsig"], pch

    def steps(self):
        groups, steps = {}, []
        for obj in self.tree.game_objects:
            source = next(d for d in self.tree.edges[obj][1].split() if d.endswith(".cpp"))
            args, pch = self.compile_args(self.tree.edges[obj][2])
            args += [*(["-include-pch", "$PCH"] if pch else []), "-c", "$SRC", "-o", "$OUT"]
            key = "\n".join(args)
            if key not in groups:
                stem = Path(source).stem
                groups[key] = self.add(f"compile/{re.sub(r'[._]?[0-9]+$', '', stem) if pch is False else 'recomp'}.txt",
                                       key + "\n")
            steps.append({"src": self.place(source), "args": groups[key], "obj": Path(obj).name[:-len(".cpp.obj")] + ".o"})
        values = self.tree.edges["CMakeFiles/renut_recomp.dir/cmake_pch.hxx.gch"][2]
        self.add("compile/pch.h", '#pragma GCC system_header\n#include "renut_pch.h"\n')
        self.add("compile/pch.txt", "\n".join([*self.compile_args(values)[0], "$SRC", "-o", "$OUT"]) + "\n")
        self.add("compile/steps.json", json.dumps({
            "pch": {"src": "compile/pch.h", "args": "compile/pch.txt", "out": "renut_pch.pch"},
            "compile": steps, "place": PLACED}, indent=1) + "\n")

    def link(self, port_object):
        tree = self.tree
        self.add("obj/port.o", Path(port_object))
        self.add("link/switch.ld", linker_script((tree.dir / "switch-hot.ld").read_text(encoding="utf-8")))
        with tempfile.TemporaryDirectory() as tmp:
            source, out = Path(tmp) / "name.s", Path(tmp) / "name.o"
            source.write_text(f'.section .nx-module-name,"a",%progbits\n.word 0\n.word {len(MODULE_NAME)}\n'
                              f'.asciz "{MODULE_NAME}"\n')
            subprocess.run([str(GCC_BIN / "aarch64-none-elf-as.exe"), str(source), "-o", str(out)], check=True)
            self.add("obj/module_name.o", out)
        gcc_dir = sorted((DEVKIT / "devkitA64/lib/gcc/aarch64-none-elf").iterdir())[-1] / "pic"
        dirs = [gcc_dir, DEVKIT / "devkitA64/aarch64-none-elf/lib/pic", DEVKIT / "libnx/lib",
                DEVKIT / "portlibs/switch/lib"]

        def library(name):
            path = next(d / name for d in dirs if (d / name).is_file())
            return self.add(f"lib/{name}", path)

        whole = {posix(Path(w).resolve()) for w in whole_archives(tree)}
        libs = []
        for lib in tree.libraries:
            if lib in SYSTEM_LIBS:
                libs.append(library(SYSTEM_LIBS[lib]))
            elif lib.endswith(".a"):
                path = tree.path(lib)
                if posix(path.resolve()) not in whole and not has_lto(path):
                    libs.append(self.add(f"lib/{path.name}", path))
        libs += [library("libstdc++.a"), library("libm.a"), "--start-group", library("libgcc.a"), library("libc.a"),
                 library("libsysbase.a"), "--end-group"]
        wraps = [w for f in tree.link_flags if f.startswith("-Wl,--wrap=") for w in f.split(",")[1:]]
        self.add("link/link_args.txt", "\n".join([
            "-m", "aarch64elf", "-pie", "--no-dynamic-linker", "--gc-sections", "-z", "nostart-stop-gc", "-z", "text",
            "-z", "now", "--pack-dyn-relocs=relr", "--build-id=sha1", "--hash-style=sysv",
            "--allow-multiple-definition", "--no-relax", "-u", "main", "-T", "link/switch.ld", *wraps, "-o", "$OUT",
            library("crti.o"), library("crtbegin.o"), "obj/module_name.o", "obj/port.o", "$GAME_OBJS", *libs,
            library("crtend.o"), library("crtn.o")]) + "\n")
        self.add("link/recompile_args.txt", HERE / "recompile_args.txt")

    def inputs(self):
        pgo_activity.distill(str(REPO / "pgo-inplace"), str(REPO / "app" / "generated"),
                             str(self.root / "activity.tmp"))
        data = (self.root / "activity.tmp").read_bytes()
        (self.root / "activity.tmp").unlink()
        self.add("inputs/activity.json", data)
        self.add("inputs/codegen.partition.json", REPO / "app" / "generated" / "codegen.partition.json")

    def editions(self):
        """The other discs' files (tools/editions): the installer puts them over the ones above."""
        for name in edition.EDITIONS:
            made = edition.files(name, (self.root / "inputs/activity.json").read_text(),
                                 (self.root / "obj/port.o").read_bytes())
            for path, text in made.items():
                if path == "symbols.json" or (self.root / path).is_file():
                    self.add(f"editions/{name}/{path}", text)

    def documents(self):
        self.add("ac6.toml", REPO / "app" / "ac6.toml")
        # The variants the installer compiles and the console loads before the game; ac6.toml names the file.
        self.add("shaders/deko3d_variants_prepare.txt", HERE / "deko3d_variants_prepare.txt")
        self.add("shaders/shader_package.py", HERE / "shader_package.py")
        self.add("shaders/shader_common.h", REPO / "app/thirdparty/reblue-XenosRecomp/XenosRecomp/shader_common.h")
        self.add("LICENSE", REPO / "LICENSE")
        self.add("THIRD_PARTY_NOTICES.md", REPO / "THIRD_PARTY_NOTICES.md")
        self.add("SOURCE.txt", "The programs in this archive are free software under the GNU General Public License, version 3 "
                 "(LICENSE),\nwith the parts and licences listed in THIRD_PARTY_NOTICES.md.\n\n"
                 f"Complete corresponding source code: {SOURCE_URL}\n")


def pack(root, out_zip, version, toolchain_id):
    files = {posix(p.relative_to(root)): p for p in sorted(root.rglob("*")) if p.is_file()}
    listed = {}
    for name in sorted(files):
        data = files[name].read_bytes()
        listed[name] = {"size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
    identity = "".join(f"{name}\0{e['size']}\0{e['sha256']}\n" for name, e in listed.items())
    manifest = {"format": 1, "version": version, "id": hashlib.sha256(identity.encode()).hexdigest()[:20],
                "toolchain": toolchain_id, "files": listed}
    with zipfile.ZipFile(out_zip, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        contents = [("payload.json", (json.dumps(manifest, indent=1) + "\n").encode())]
        for name, data in [*contents, *((n, None) for n in listed)]:
            info = zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            archive.writestr(info, files[name].read_bytes() if data is None else data)
    return manifest


def build(build_dir, out_zip, version, port_object=None, toolchain_id="unset"):
    out_zip = Path(out_zip)
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    if port_object is None:
        port_object = REPO / "out" / "payload" / "port.o"
        make_port_object(build_dir, port_object)
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        payload = Payload(Tree(build_dir), Path(tmp).resolve())
        payload.sources()
        payload.steps()
        payload.link(port_object)
        payload.inputs()
        payload.documents()
        payload.editions()
        return pack(payload.root, out_zip, version, toolchain_id)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--port-object", type=Path, required=True)
    parser.add_argument("--make-port-object", action="store_true", help="link the port object first")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--version", default="1.1.1")
    parser.add_argument("--toolchain", type=Path, required=True, help="ac6-toolchain.zip, whose id the payload names")
    args = parser.parse_args()
    if args.make_port_object:
        make_port_object(args.build_dir, args.port_object)
    with zipfile.ZipFile(args.toolchain) as archive:
        toolchain_id = json.loads(archive.read("toolchain.json"))["id"]
    manifest = build(args.build_dir, args.out, args.version, args.port_object, toolchain_id)
    print(f"{args.out}: {args.out.stat().st_size / 1e6:.1f} MB, {len(manifest['files'])} files, id {manifest['id']}")


if __name__ == "__main__":
    main()
