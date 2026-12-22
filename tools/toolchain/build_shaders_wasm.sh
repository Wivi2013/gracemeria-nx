#!/usr/bin/env bash
# Builds the shader tools as Emscripten modules.
# Usage: build_shaders_wasm.sh <DXC source> <DXC WebAssembly build> <SPIRV-Cross source> <build folder> <output folder>
# Needs: build_dxc_wasm.sh's result, Emscripten (EMSCRIPTEN = the folder holding emcc.py), CMake, Ninja.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
dxc="$1" dxc_build="$2" cross="$3" build="$4" out="$5"
mkdir -p "$out"
source "$here/module_flags.sh"
export MODULE_FLAGS
cmake -S "$(cd "$here/shaders" && (pwd -W 2>/dev/null || pwd))" -B "$build" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$EMSCRIPTEN/cmake/Modules/Platform/Emscripten.cmake" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" \
  -DDXC_SOURCE="$dxc" -DDXC_BUILD="$dxc_build" -DSPIRV_CROSS_SOURCE="$cross"
targets="${TARGETS:-spirv-cross xenos-recomp shader-cache}"
ninja -C "$build" -j "${JOBS:-$(nproc)}" $targets
for tool in $targets; do cp "$build/$tool.js" "$build/$tool.wasm" "$out/"; done
cat "$dxc/LICENSE.TXT" "$dxc/ThirdPartyNotices.txt" > "$out/LICENSE-DXC.txt"
cp "$cross/LICENSE" "$out/LICENSE-SPIRV-Cross.txt"
cp "$here/../../app/thirdparty/uam/LICENSE" "$out/LICENSE-uam.txt"
