#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
PYTHONDONTWRITEBYTECODE=1 "${PYTHON:-python3}" "$root/tools/test_jp_subtitle_asr.py"
tmp_dir=$(mktemp -d)
trap 'rm -rf -- "$tmp_dir"' EXIT
ln -s "$root/src/data_eu" "$tmp_dir/data"

sdl_flags=()
if [[ -n ${SDL3_INCLUDE_DIR:-} ]]; then
    sdl_flags=(-I "$SDL3_INCLUDE_DIR")
elif [[ -d /opt/homebrew/include/SDL3 ]]; then
    sdl_flags=(-I /opt/homebrew/include)
elif command -v pkg-config >/dev/null 2>&1 && pkg-config --exists sdl3; then
    read -ra sdl_flags <<<"$(pkg-config --cflags-only-I sdl3)"
fi

san=()
if [[ -n ${MIKUPAN_SANITIZE:-} ]]; then
    san+=("-fsanitize=$MIKUPAN_SANITIZE" -fno-sanitize-recover=all -fno-omit-frame-pointer)
fi
"${CXX:-c++}" -std=gnu++20 -DBUILD_EU_VERSION=1 "${san[@]}" \
    -fpermissive -fms-extensions -Wno-narrowing -Wno-write-strings \
    -I "$tmp_dir" -I "$root/sdk" -I "$root/src" "${sdl_flags[@]}" \
    "$root/tools/test_jp_subtitle_timing.cpp" \
    "$root/src/mikupan/mikupan_japanese_text.cpp" \
    "$root/src/mikupan/rendering/mikupan_font_identity.cpp" \
    "$root/src/mikupan/bake/mikupan_tim2.cpp" \
    "$root/src/graphics/graph2d/subtitles.cpp" -o "$tmp_dir/test"
"$tmp_dir/test"
