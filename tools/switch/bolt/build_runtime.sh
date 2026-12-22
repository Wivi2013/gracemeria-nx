#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
OUT="${1:-$ROOT/out/bolt}"
DKA64="${DEVKITA64:-/c/devkitPro/devkitA64}"
[ -x "$DKA64/bin/aarch64-none-elf-gcc" ] || [ -x "$DKA64/bin/aarch64-none-elf-gcc.exe" ] || DKA64="/opt/devkitpro/devkitA64"
CC="$DKA64/bin/aarch64-none-elf-gcc"
AR="$DKA64/bin/aarch64-none-elf-ar"
mkdir -p "$OUT"
FLAGS=(-O2 -march=armv8-a -mtune=cortex-a57 -ffreestanding -fno-pic -fno-pie -mgeneral-regs-only
       -mno-outline-atomics -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-stack-protector
       -fno-common -Wall -Wextra -Werror)
"$CC" "${FLAGS[@]}" -c "$HERE/bolt_rt_switch.c" -o "$OUT/bolt_rt_switch_c.o"
"$CC" -march=armv8-a -c "$HERE/bolt_rt_switch.S" -o "$OUT/bolt_rt_switch_s.o"
"$DKA64/bin/aarch64-none-elf-ld" -r "$OUT/bolt_rt_switch_s.o" "$OUT/bolt_rt_switch_c.o" -o "$OUT/bolt_rt_switch.o"
rm -f "$OUT/libbolt_rt_instr_switch.a"
"$AR" rcs "$OUT/libbolt_rt_instr_switch.a" "$OUT/bolt_rt_switch.o"
echo "$OUT/libbolt_rt_instr_switch.a"
