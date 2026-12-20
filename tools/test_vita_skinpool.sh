#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
engine="$root/engine/MikuPan"
tmp_dir=$(mktemp -d)
trap 'rm -rf -- "$tmp_dir"' EXIT

flags=(-std=gnu++20 -O2 -g -UNDEBUG -pthread -fno-strict-aliasing -fsigned-char -fwrapv
       -fno-fast-math -ffp-contract=off -Wall -Wextra -I "$engine/src")
if [[ -n ${MIKUPAN_SANITIZE:-} ]]; then
    flags+=(-fsanitize="$MIKUPAN_SANITIZE" -fno-sanitize-recover=all -fno-omit-frame-pointer)
fi

"${CXX:-c++}" "${flags[@]}" "$root/tools/test_vita_skinpool.cpp" \
    "$engine/src/graphics/graph3d/sg_skinpool.cpp" -o "$tmp_dir/test"
if [[ ${MIKUPAN_SANITIZE:-} == *thread* ]] && command -v setarch >/dev/null 2>&1; then
    setarch "$(uname -m)" -R "$tmp_dir/test"
else
    "$tmp_dir/test"
fi
