#!/usr/bin/env bash
set -eu
. "$(dirname "${BASH_SOURCE[0]}")/../tools/env.sh"
command -v em++ >/dev/null || { echo "em++ not found: activate Emscripten first" >&2; exit 1; }
need_xxhash; need_fmt
OUT=${OUT:-$SHADERS/wasm/out}
APP=$ROOT/app/src/native/masseffect
mkdir -p "$OUT"
COMMON=(-sEXPORT_ES6=1 -sMODULARIZE=1 -sINVOKE_RUN=0 -sEXIT_RUNTIME=0 -sALLOW_MEMORY_GROWTH=1
        -sSTACK_SIZE=4MB -sEXPORTED_RUNTIME_METHODS=FS,callMain -sENVIRONMENT=web,worker,node)
targets=${*:-hlsl pack scan}

for t in $targets; do
  echo "=== $t"
  case $t in
    hlsl)
      em++ -std=c++20 -O1 -I"$SHADERS" -I"$XENOS" -I"$FMT_DIR" -I"$XXHASH_DIR" -include "$XENOS/pch_min.h" \
        -Wno-null-arithmetic -fms-extensions -DFMT_HEADER_ONLY -DXXH_INLINE_ALL -DMASSEFFECT_RECOMP \
        "$SHADERS/tools/masseffect_hlsl.cpp" "$XENOS/shader_recompiler.cpp" -o "$OUT/hlsl.mjs" \
        -sEXPORT_NAME=createHlslModule "${COMMON[@]}";;
    pack)
      em++ -std=c++20 -O2 -I"$XXHASH_DIR" "$SHADERS/tools/me_pack_shaders.cpp" "$APP/masseffect_shader_library.cpp" \
        -o "$OUT/pack.mjs" -sEXPORT_NAME=createPackModule -sMAXIMUM_MEMORY=4GB "${COMMON[@]}";;
    scan)
      em++ -std=c++20 -O2 "$SHADERS/tools/ue3_shader_scan.cpp" -o "$OUT/scan.mjs" \
        -sEXPORT_NAME=createScanModule "${COMMON[@]}";;
    *) echo "unknown target $t" >&2; exit 1;;
  esac
done
echo "done: $OUT"
