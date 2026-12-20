#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
src="$root/src"
tmp_dir=$(mktemp -d)
trap 'rm -rf -- "$tmp_dir"' EXIT

flags=(-std=c++17 -O2 -g -UNDEBUG -I "$src")
if [[ -n ${MIKUPAN_SANITIZE:-} ]]; then
    flags+=("-fsanitize=$MIKUPAN_SANITIZE" -fno-sanitize-recover=all -fno-omit-frame-pointer)
fi
"${CXX:-c++}" "${flags[@]}" "$root/tools/test_vita_textures.cpp" \
    "$src/mikupan/bake/mikupan_tim2.cpp" -o "$tmp_dir/test"
"$tmp_dir/test"

# Match complete lines even in a Windows checkout mounted under WSL.
pack="$tmp_dir/pack.cpp"
tr -d '\r' < "$src/mikupan/rendering/mikupan_baked_texture.cpp" > "$pack"
sed -n '/^struct TexturePreload$/,/^};/p' "$pack" > "$tmp_dir/preload_type.inc"
sed -n '/^int MikuPan_VitaGpuCanPreloadTexture(/,/^}/p' "$root/vita/gpu_gxm/mikupan_gpu_gxm.cpp" > "$tmp_dir/preload_gpu.inc"
sed -n '/^int MikuPan_BakedTexture_IsList(/,/^#endif$/p' "$pack" > "$tmp_dir/preload_api.inc"
LC_ALL=C sed -n '/^static int ReadFadeDuration(/,/^}/p' "$src/ingame/enemy/move_ctl.cpp" > "$tmp_dir/fade_duration.inc"
"${CXX:-c++}" "${flags[@]}" -I "$tmp_dir" "$root/tools/test_vita_battle.cpp" -o "$tmp_dir/battle"
"$tmp_dir/battle"

"${CXX:-c++}" "${flags[@]}" "$root/tools/test_vita_tex_evict.cpp" -o "$tmp_dir/tex_evict"
"$tmp_dir/tex_evict"
