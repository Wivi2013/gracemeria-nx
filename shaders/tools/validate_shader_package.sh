#!/usr/bin/env bash
set -e
. "$(dirname "${BASH_SOURCE[0]}")/env.sh"
need_xxhash
mkdir -p "$OUT_TOOLS"
c++ -std=c++23 -O2 \
  -I"$XXHASH_DIR" \
  $(pkg-config --cflags SPIRV-Tools) \
  "$SHADERS/tools/validate_shader_package.cpp" \
  "$ROOT/app/src/native/masseffect/masseffect_shader_library.cpp" \
  $(pkg-config --libs SPIRV-Tools) \
  -o "$OUT_TOOLS/validate_shader_package"
exec "$OUT_TOOLS/validate_shader_package" "$@"
