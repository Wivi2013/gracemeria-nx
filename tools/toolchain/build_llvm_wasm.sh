#!/usr/bin/env bash
# Builds clang and lld 19.1.5 (AArch64 only) as Emscripten modules.
# Usage: build_llvm_wasm.sh <llvm-project source> <build folder> <output folder>
# Needs: Emscripten (EMSCRIPTEN = the folder holding emcc.py, EM_CONFIG if it has its own configuration),
# CMake, Ninja, Python 3, a host C++ compiler. JOBS limits the parallel compiles.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source="$1" build="$2" out="$3"
jobs="${JOBS:-$(nproc)}"
mkdir -p "$build" "$out"

common=(-G Ninja -DLLVM_TARGETS_TO_BUILD=AArch64 -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF
  -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_DOCS=OFF -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF
  -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_BINDINGS=OFF)

# Code generators that run during the build
if [ ! -f "$build/host/build.ninja" ]; then
  cmake -S "$source/llvm" -B "$build/host" "${common[@]}" -DCMAKE_BUILD_TYPE=Release -DLLVM_ENABLE_PROJECTS=clang
fi
ninja -C "$build/host" -j "$jobs" llvm-tblgen llvm-min-tblgen clang-tblgen

if [ ! -f "$build/wasm/build.ninja" ]; then
  # shellcheck source=module_flags.sh
  source "$here/module_flags.sh"
  cmake -S "$source/llvm" -B "$build/wasm" "${common[@]}" \
    -DCMAKE_TOOLCHAIN_FILE="$EMSCRIPTEN/cmake/Modules/Platform/Emscripten.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" \
    -DCMAKE_EXE_LINKER_FLAGS="$MODULE_FLAGS" \
    -DLLVM_NATIVE_TOOL_DIR="$(cd "$build/host/bin" && (pwd -W 2>/dev/null || pwd))" \
    -DLLVM_ENABLE_PROJECTS="clang;lld" \
    -DLLVM_HOST_TRIPLE=wasm32-unknown-emscripten -DLLVM_DEFAULT_TARGET_TRIPLE=aarch64-none-elf \
    -DLLVM_ENABLE_THREADS=OFF -DLLVM_ENABLE_PIC=OFF -DLLVM_ENABLE_BACKTRACES=OFF \
    -DLLVM_ENABLE_CRASH_OVERRIDES=OFF -DLLVM_ENABLE_PLUGINS=OFF -DLLVM_INCLUDE_UTILS=OFF -DLLVM_BUILD_TOOLS=OFF \
    -DLLVM_PARALLEL_LINK_JOBS=1 -DCLANG_ENABLE_STATIC_ANALYZER=OFF -DCLANG_ENABLE_ARCMT=OFF \
    -DCLANG_PLUGIN_SUPPORT=OFF -DCLANG_INCLUDE_TESTS=OFF -DCLANG_INCLUDE_DOCS=OFF
fi
ninja -C "$build/wasm" -j "$jobs" clang lld clang-resource-headers

for tool in clang lld; do
  cp "$build/wasm/bin/$tool.js" "$build/wasm/bin/$tool.wasm" "$out/"
done
mkdir -p "$out/clang-include"
cp -r "$build/wasm/lib/clang/19/include/." "$out/clang-include/"
cp "$source/LICENSE.TXT" "$out/LICENSE-LLVM.txt"
