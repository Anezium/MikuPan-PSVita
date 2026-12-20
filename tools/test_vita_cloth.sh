#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
deps="${FFV_DEPS_DIR:-$HOME/vita-j0/fatal-frame/deps}"
tmp_dir=$(mktemp -d)
trap 'rm -rf -- "$tmp_dir"' EXIT

# PS2 sceVu0FMATRIX is 16-byte aligned; AVX cglm requires 32-byte alignment otherwise.
cflags=(-std=c11 -O2 -DCGLM_ALL_UNALIGNED -I "$deps/cglm/include")
flags=(-std=gnu++20 -O2 -g -UNDEBUG -DCGLM_ALL_UNALIGNED -fno-strict-aliasing -fsigned-char -fwrapv
       -fno-fast-math -ffp-contract=off -Wno-narrowing -ffunction-sections -fdata-sections
       -DSPDLOG_COMPILED_LIB -I "$deps/spdlog/include"
       -I "$root/sdk" -I "$root/src" -I "$deps/cglm/include")
# Discard unrelated graphics and gameplay functions from these engine files.
if [[ $(uname -s) == Darwin ]]; then
    flags+=(-Wl,-dead_strip)
else
    flags+=(-Wl,--gc-sections)
fi
if [[ -n ${MIKUPAN_SANITIZE:-} ]]; then
    san=("-fsanitize=$MIKUPAN_SANITIZE" -fno-sanitize-recover=all -fno-omit-frame-pointer)
    cflags+=("${san[@]}")
    flags+=("${san[@]}")
fi

"${CC:-cc}" "${cflags[@]}" -c "$deps/cglm/src/mat4.c" -o "$tmp_dir/mat4.o"
"${CXX:-c++}" "${flags[@]}" "$root/tools/test_vita_cloth.cpp" \
    "$root/src/graphics/motion/motion.cpp" \
    "$root/sdk/sce/libvu0.cpp" "$root/src/graphics/graph3d/sglib.cpp" \
    "$tmp_dir/mat4.o" -o "$tmp_dir/test"
"$tmp_dir/test"
