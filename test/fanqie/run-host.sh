#!/bin/sh
set -eu
project_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
output_dir=${TMPDIR:-/tmp}/rickyos-fanqie-test-$$
mkdir -p "$output_dir"
trap 'rm -f "$output_dir/source_smoke"; rmdir "$output_dir"' EXIT
clang++ -std=c++20 -DCROSSMUX_EXPERIMENTAL_FANQIE=1 \
  -I "$project_dir/src/activities/apps/fanqie" \
  -I "$project_dir/.pio/libdeps/rickyos_waveshare_epaper_397/ArduinoJson/src" \
  -I "$project_dir/lib/Utf8" \
  "$project_dir/test/fanqie/source_smoke.cpp" \
  "$project_dir/src/activities/apps/fanqie/FanqieSource.cpp" \
  "$project_dir/lib/Utf8/Utf8.cpp" -o "$output_dir/source_smoke"
"$output_dir/source_smoke" "$@"
