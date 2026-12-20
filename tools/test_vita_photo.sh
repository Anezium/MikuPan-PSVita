#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
deps="${FFV_DEPS_DIR:-$HOME/vita-j0/fatal-frame/deps}"
tmp_dir=$(mktemp -d)
trap 'rm -rf -- "$tmp_dir"' EXIT

# PS2 sceVu0FMATRIX is 16-byte aligned; AVX cglm requires 32-byte alignment otherwise.
flags=(-std=gnu++20 -O2 -g -UNDEBUG -DCGLM_ALL_UNALIGNED -fno-strict-aliasing -fsigned-char -fwrapv
       -fno-fast-math -ffp-contract=off -ffunction-sections -fdata-sections
       -DSPDLOG_COMPILED_LIB -I "$deps/spdlog/include"
       -I "$root/sdk" -I "$root/src" -I "$deps/cglm/include")
# Discard unrelated graphics and gameplay functions from these engine files.
if [[ $(uname -s) == Darwin ]]; then
    flags+=(-Wl,-dead_strip)
else
    flags+=(-Wl,--gc-sections)
fi
libs=(-lSDL3)
if [[ -n ${SDL3_ROOT:-} ]]; then
    flags+=(-I "$SDL3_ROOT/include")
    libs=(-L "$SDL3_ROOT/lib" -lSDL3)
elif command -v pkg-config >/dev/null && pkg-config --exists sdl3; then
    read -r -a cflags <<< "$(pkg-config --cflags sdl3)"
    read -r -a libs <<< "$(pkg-config --libs sdl3)"
    flags+=("${cflags[@]}")
elif [[ -d /opt/homebrew/opt/sdl3 ]]; then
    flags+=(-I /opt/homebrew/opt/sdl3/include)
    libs=(-L /opt/homebrew/opt/sdl3/lib -lSDL3)
fi
if [[ -n ${MIKUPAN_SANITIZE:-} ]]; then
    flags+=("-fsanitize=$MIKUPAN_SANITIZE" -fno-sanitize-recover=all -fno-omit-frame-pointer)
fi

# Run the same worker, decoder and fallback cases with each encoder.
# The fixture enables the Vita worker even in the scalar control build.
for codec in scalar vita; do
    defines=()
    if [[ $codec == vita ]]; then defines+=(-DMIKUPAN_USE_GXM_BACKEND=1); fi
    "${CXX:-c++}" "${flags[@]}" ${defines[@]+"${defines[@]}"} \
        "$root/tools/test_vita_photo.cpp" "$root/src/ingame/photo/photo.cpp" \
        "$root/src/graphics/graph2d/compress.cpp" "$root/src/graphics/graph3d/sglib.cpp" \
        "${libs[@]}" -o "$tmp_dir/test"
    "$tmp_dir/test" "$tmp_dir/$codec.bin"
done
cmp "$tmp_dir/scalar.bin" "$tmp_dir/vita.bin"
echo "Scalar and Vita album buffers match across all 187 cases"

# Inject failed and superseded camera captures into the real overlay controller.
"${CXX:-c++}" "${flags[@]}" -DMIKUPAN_USE_GXM_BACKEND=1 \
    "$root/tools/test_vita_photo_capture.cpp" \
    "$root/src/mikupan/gameplay/mikupan_photo_capture.cpp" \
    "$root/src/mikupan/rendering/mikupan_texture.cpp" \
    "$root/src/mikupan/mikupan_screenshot.cpp" \
    "${libs[@]}" -lz -o "$tmp_dir/test-capture"
(cd "$tmp_dir" && ./test-capture)
