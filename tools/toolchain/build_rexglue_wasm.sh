#!/usr/bin/env bash
# Builds the recompiler as an Emscripten module. Usage: build_rexglue_wasm.sh <build folder> <output folder>
# Needs: Emscripten (EMSCRIPTEN = the folder holding emcc.py), CMake, Ninja.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
build="$1" out="$2"
mkdir -p "$out"
source "$here/module_flags.sh"
export MODULE_FLAGS
if [ ! -f "$build/build.ninja" ]; then
  cmake -S "$(cd "$here/../../sdk/tool/web" && (pwd -W 2>/dev/null || pwd))" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$EMSCRIPTEN/cmake/Modules/Platform/Emscripten.cmake" -DCMAKE_BUILD_TYPE=Release
fi
ninja -C "$build" -j "${JOBS:-$(nproc)}" ${NINJA_ARGS:-}
cp "$build/rexglue.js" "$build/rexglue.wasm" "$out/"
