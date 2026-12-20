#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
tmp_dir=$(mktemp -d)
trap 'rm -rf -- "$tmp_dir"' EXIT
flags=(-std=c++17 -O3 -UNDEBUG -fno-fast-math -ffp-contract=off -I "$root/engine/MikuPan/src")
if [[ -n ${MIKUPAN_SANITIZE:-} ]]; then
    flags+=("-fsanitize=$MIKUPAN_SANITIZE" -fno-sanitize-recover=all -fno-omit-frame-pointer)
fi
sed -n '/^void SceneScenePrerender()/,/^}/p' "$root/engine/MikuPan/src/graphics/scene/scene.cpp" > "$tmp_dir/scene_prerender.inc"
"${CXX:-c++}" "${flags[@]}" -I "$tmp_dir" "$root/tools/test_vita_scene.cpp" -o "$tmp_dir/scene"
"$tmp_dir/scene"
case $(uname -m) in
    arm64|aarch64|armv7*) ;;
    *) echo "Lighting arithmetic needs an ARM host with NEON" >&2; exit 77 ;;
esac
"${CXX:-c++}" "${flags[@]}" "$root/tools/test_vita_light.cpp" -o "$tmp_dir/test"
"$tmp_dir/test"
