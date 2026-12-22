#!/usr/bin/env bash
# Builds DXC's compiler library (SPIR-V output) for WebAssembly, the same revision as XenosRecomp's dxc-bin.
# Usage: build_dxc_wasm.sh <DirectXShaderCompiler source, with its submodules> <build folder>
# Needs: Emscripten (EMSCRIPTEN = the folder holding emcc.py), CMake, Ninja, Python 3, a host C++ compiler.
# DIRECTX_HEADERS: another folder holding directx/ and wsl/stubs/ (default: the DirectX-Headers submodule).
set -euo pipefail
source="$1" build="$2"
jobs="${JOBS:-$(nproc)}"
mkdir -p "$build"
# This revision predates the C++ library of today's Emscripten, which no longer includes these headers by chance.
for fix in lib/DxcSupport/Unicode.cpp:new external/SPIRV-Tools/source/val/validate_cfg.cpp:iterator; do
  file="$source/${fix%%:*}" line="#include <${fix##*:}>"
  [ "$(head -1 "$file" | tr -d '\r')" = "$line" ] || sed -i "1i $line" "$file"
done
# XenosRecomp embeds the library, so it must not be a shared one.
sed -i 's/add_clang_library(dxcompiler SHARED /add_clang_library(dxcompiler /' "$source/tools/clang/tools/dxcompiler/CMakeLists.txt"
common=(-G Ninja -C "$source/cmake/caches/PredefinedParams.cmake" -DCMAKE_BUILD_TYPE=Release -DHLSL_INCLUDE_TESTS=OFF
  -DLLVM_INCLUDE_TESTS=OFF -DCLANG_INCLUDE_TESTS=OFF -DSPIRV_BUILD_TESTS=OFF -DLLVM_APPEND_VC_REV=OFF
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5)

if [ ! -f "$build/host/build.ninja" ]; then
  cmake -S "$source" -B "$build/host" "${common[@]}"
fi
ninja -C "$build/host" -j "$jobs" llvm-tblgen clang-tblgen

if [ ! -f "$build/wasm/build.ninja" ]; then
  host="$(cd "$build/host/bin" && (pwd -W 2>/dev/null || pwd))"
  exe=""; [ -f "$host/llvm-tblgen.exe" ] && exe=.exe
  cmake -S "$source" -B "$build/wasm" "${common[@]}" \
    -DCMAKE_TOOLCHAIN_FILE="$EMSCRIPTEN/cmake/Modules/Platform/Emscripten.cmake" \
    -DCMAKE_C_FLAGS="-fwasm-exceptions" -DCMAKE_CXX_FLAGS="-fwasm-exceptions -Wno-invalid-specialization" \
    -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" \
    -DLLVM_TABLEGEN="$host/llvm-tblgen$exe" -DCLANG_TABLEGEN="$host/clang-tblgen$exe" \
    -DLLVM_HOST_TRIPLE=wasm32-unknown-emscripten -DLLVM_INFERRED_HOST_TRIPLE=wasm32-unknown-emscripten \
    -DLLVM_ENABLE_THREADS=OFF -DLLVM_ENABLE_PIC=OFF -DLLVM_ENABLE_BACKTRACES=OFF \
    -DLLVM_ENABLE_CRASH_OVERRIDES=OFF -DLLVM_BUILD_TOOLS=OFF -DCLANG_BUILD_TOOLS=ON \
    -DDIRECTX_HEADER_INCLUDE_DIR="${DIRECTX_HEADERS:-$source/external/DirectX-Headers/include}"
fi
# DXC does not declare the last three as dependencies of the static library.
ninja -C "$build/wasm" -j "$jobs" ${NINJA_ARGS:-} dxcompiler LLVMDxilCompression LLVMDxilPIXPasses LLVMPassPrinters
