#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
PYTHONDONTWRITEBYTECODE=1 "${PYTHON:-python3}" "$root/tools/test_jp_subtitle_asr.py"
engine="$root/engine/MikuPan"
tmp_dir=$(mktemp -d)
trap 'rm -rf -- "$tmp_dir"' EXIT
ln -s "$engine/src/data_eu" "$tmp_dir/data"

sdl_flags=()
if [[ -n ${SDL3_INCLUDE_DIR:-} ]]; then
    sdl_flags=(-I "$SDL3_INCLUDE_DIR")
elif [[ -d /opt/homebrew/include/SDL3 ]]; then
    sdl_flags=(-I /opt/homebrew/include)
fi

"${CXX:-c++}" -std=gnu++20 -DBUILD_EU_VERSION=1 \
    -fpermissive -fms-extensions -Wno-narrowing -Wno-write-strings \
    -I "$tmp_dir" -I "$engine/sdk" -I "$engine/src" "${sdl_flags[@]}" \
    "$root/tools/test_jp_subtitle_timing.cpp" \
    "$engine/src/graphics/graph2d/subtitles.cpp" -o "$tmp_dir/test"
"$tmp_dir/test"
