#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
engine="$root/engine/MikuPan"
deps="${FFV_DEPS_DIR:-$HOME/vita-j0/fatal-frame/deps}"
tmp_dir=$(mktemp -d)
trap 'rm -rf -- "$tmp_dir"' EXIT

cflags=(-std=c11 -O2 -I "$deps/cglm/include")
flags=(-std=gnu++20 -O2 -g -UNDEBUG -fno-strict-aliasing -fsigned-char -fwrapv
       -fno-fast-math -ffp-contract=off -Wno-narrowing -ffunction-sections -fdata-sections
       -DSPDLOG_COMPILED_LIB -I "$deps/spdlog/include"
       -I "$engine/sdk" -I "$engine/src" -I "$deps/cglm/include")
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
    "$engine/src/graphics/motion/motion.cpp" \
    "$engine/sdk/sce/libvu0.cpp" "$engine/src/graphics/graph3d/sglib.cpp" \
    "$tmp_dir/mat4.o" -o "$tmp_dir/test"
"$tmp_dir/test"
