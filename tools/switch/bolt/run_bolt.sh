#!/usr/bin/env bash
set -euo pipefail
BOLT="${BOLT:-/root/bolt/build/bin/llvm-bolt}"
mode="$1"; in="$2"; out="$3"; shift 3
skip=_start,__libnx_exception_entry,RexExceptionReturnEntry,rex_fiber_swap,rex_fiber_entry
common=(-thread-count="${BOLT_THREADS:-3}" -v=1 -skip-funcs="$skip")
for a in "$@"; do
  case "$a" in -funcs*|--funcs*) common=(-thread-count="${BOLT_THREADS:-3}" -v=1) ;; esac
done
case "$mode" in
  plain)
    exec "$BOLT" "$in" -o "$out" "${common[@]}" -reorder-blocks=none -reorder-functions=none -split-functions=0 \
      -lite=0 "$@" ;;
  instrument)
    rt="$1"; shift
    exec "$BOLT" "$in" -o "$out" "${common[@]}" -instrument --aarch64-instr-no-lse \
      --runtime-instrumentation-lib="$rt" -instrumentation-sleep-time=1 "$@" ;;
  optimize)
    fdata="$1"; shift
    exec "$BOLT" "$in" -o "$out" "${common[@]}" -data="$fdata" -reorder-blocks=ext-tsp -reorder-functions=cdsort \
      -split-functions -split-all-cold -split-eh -dyno-stats "$@" ;;
  *)
    echo "usage: run_bolt.sh plain|instrument|optimize INPUT.elf OUT.elf [RUNTIME.a|PROF.fdata] [llvm-bolt options]"
    exit 2 ;;
esac
