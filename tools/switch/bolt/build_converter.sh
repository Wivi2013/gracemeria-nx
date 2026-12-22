#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
SRC="$1"
OUT="${2:-$ROOT/out/bolt}"
RT="$SRC/bolt/runtime"
[ -f "$RT/instr.cpp" ] || { echo "no $RT/instr.cpp"; exit 1; }
GEN="$(mktemp -d)"
echo '#define HAVE_ELF_H' > "$GEN/config.h"
mkdir -p "$OUT"
g++ -std=c++17 -O2 -ffreestanding -fno-exceptions -fno-rtti -fno-stack-protector -fno-builtin -fno-pie -no-pie \
    -nostdlib -static -mno-sse -mgeneral-regs-only -I "$GEN" -I "$RT" \
    "$HERE/counters_to_fdata.cpp" -o "$OUT/counters_to_fdata"
rm -rf "$GEN"
echo "$OUT/counters_to_fdata"
