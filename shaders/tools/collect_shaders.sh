#!/usr/bin/env bash
. "$(dirname "${BASH_SOURCE[0]}")/env.sh"
cd "$ROOT"
secs=${COLLECT_SECONDS:-90}
D=$PWD/run/shaders
for map in "$@"; do
  out=$("${MAP_ROOT_CMD:?set MAP_ROOT_CMD}" "$map")
  sha=$(echo "$out" | grep MASSEFFECT_COALESCED_SHA1 | cut -d= -f2)
  before=$(ls $D 2>/dev/null | wc -l)
  MASSEFFECT_SHADER_DUMP=$D MASSEFFECT_COALESCED_SHA1=$sha "${GAME_BIN:?set GAME_BIN}" --headless \
    --game_data_root="${MAP_ROOT:?set MAP_ROOT}/$map" --user_data_root="$PWD/run/user-maps" \
    --cache_root="$PWD/run/cache-maps" --metadata_root="$PWD/run/metadata" \
    --log_file="$PWD/run/logs/collect-$map.log" >/dev/null 2>&1 & pid=$!
  sleep $secs
  kill $pid 2>/dev/null
  for i in $(seq 10); do kill -0 $pid 2>/dev/null || break; sleep 1; done
  kill -9 $pid 2>/dev/null; wait $pid 2>/dev/null
  echo "$map: $(( $(ls $D | wc -l) - before )) new, $(ls $D | wc -l) total"
done
