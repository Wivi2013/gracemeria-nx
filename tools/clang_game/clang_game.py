import glob
import os
import re
import subprocess
import sys

DROP = {
    '-mtp=soft', '-mearly-ra=none', '-fno-fat-lto-objects', '-Winvalid-pch',
    '-fprofile-correction', '-fno-profile-values', '-fprofile-partial-training',
    '-Wno-missing-profile', '-Wno-coverage-mismatch',
}
DROP_PREFIX = ('-flto', '--param', '-fprofile-')
GAME_SOURCES = re.compile(
    r'[\\/](generated[\\/].*|src[\\/]main|src[\\/]cpu[\\/](banjo_hot_shard_\d+|banjo_hot_guest|banjo_forms_selfcheck))\.cpp$')


def devkit_includes(gcc):
    root = os.path.dirname(os.path.dirname(os.path.abspath(gcc)))
    target = os.path.join(root, 'aarch64-none-elf')
    cxx = sorted(glob.glob(os.path.join(target, 'include', 'c++', '*')))[-1]
    dirs = [cxx, os.path.join(cxx, 'aarch64-none-elf'), os.path.join(cxx, 'backward'), os.path.join(target, 'include')]
    out = []
    for d in dirs:
        out += ['-isystem', d]
    return out


def main():
    clang, gcc, args = sys.argv[1], sys.argv[2], sys.argv[3:]
    out = args[args.index('-o') + 1]
    src = args[args.index('-c') + 1]
    if 'renut_recomp.dir' not in out.replace('\\', '/') and not GAME_SOURCES.search(src):
        return subprocess.call([gcc, *args])
    making_pch = out.endswith('.gch')
    cmd = [clang]
    i = 0
    pch_header = None
    while i < len(args):
        a = args[i]
        if a == '-include' and i + 1 < len(args) and args[i + 1].endswith('cmake_pch.hxx'):
            pch_header = args[i + 1]
            if not making_pch:
                cmd += ['-include-pch', pch_header + '.clang.pch']
            i += 2
            continue
        if a in DROP or a.startswith(DROP_PREFIX):
            i += 1
            continue
        cmd.append(a)
        i += 1
    cmd += ['--target=aarch64-none-elf', '-nostdlibinc', *devkit_includes(gcc),
            '-Wno-unknown-warning-option', '-fno-addrsig']
    if making_pch:
        c = cmd.index('-c')
        cmd[c:c + 2] = [pch_header]
        o = cmd.index('-o')
        cmd[o + 1] = pch_header + '.clang.pch'
    rc = subprocess.call(cmd)
    if rc == 0 and making_pch:
        open(out, 'wb').close()
    return rc


if __name__ == '__main__':
    sys.exit(main())
