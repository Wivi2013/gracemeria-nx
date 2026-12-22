#!/usr/bin/env bash
set -eu
: "${DXC_SRC:?set DXC_SRC to the DirectXShaderCompiler source tree}"
: "${DXC_BUILD:?set DXC_BUILD to its WebAssembly build folder}"
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
OUT=${OUT:-$HERE/out}
mkdir -p "$OUT"
OBJS=("$DXC_BUILD"/tools/clang/tools/dxcompiler/CMakeFiles/dxcompiler.dir/*.o)
LIBS=("$DXC_BUILD"/lib/*.a)
em++ -O3 -std=gnu++17 -DNDEBUG -D_GNU_SOURCE -D__STDC_CONSTANT_MACROS -D__STDC_FORMAT_MACROS -D__STDC_LIMIT_MACROS \
  -DENABLE_SPIRV_CODEGEN -D_LIBCPP_ENABLE_CXX17_REMOVED_UNARY_BINARY_FUNCTION -D_LIBCPP_ENABLE_CXX17_REMOVED_AUTO_PTR \
  -D_LIBCPP_ENABLE_CXX20_REMOVED_TYPE_TRAITS -Wno-invalid-specialization -fms-extensions \
  "-I$DXC_SRC/include" "-I$DXC_BUILD/include" "-I$DXC_SRC/external/DirectX-Headers/include/directx" \
  "-I$DXC_SRC/external/DirectX-Headers/include/wsl/stubs" "$HERE/dxc_web.cpp" "${OBJS[@]}" \
  -Wl,--start-group "${LIBS[@]}" -Wl,--end-group -o "$OUT/dxc_web.mjs" \
  -sEXPORT_ES6=1 -sMODULARIZE=1 -sEXPORT_NAME=createDxcModule -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=128MB \
  -sSTACK_SIZE=8MB -sEXPORTED_FUNCTIONS=_compile -sEXPORTED_RUNTIME_METHODS=FS,ccall -sENVIRONMENT=web,worker,node
echo "done: $OUT/dxc_web.mjs"
