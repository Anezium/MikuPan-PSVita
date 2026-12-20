#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
engine="$root/engine/MikuPan"
deps="${FFV_DEPS_DIR:-$HOME/vita-j0/fatal-frame/deps}"
tmp_dir=$(mktemp -d)
trap 'rm -rf -- "$tmp_dir"' EXIT

flags=(-std=gnu++20 -O2 -g -fno-strict-aliasing -fsigned-char -fwrapv
       -I "$engine/sdk" -I "$engine/src" -I "$engine/src/iop"
       -DSPDLOG_COMPILED_LIB -I "$deps/spdlog/include")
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

# Independent namespaces keep both implementations and their voice state in
# the same process, using the same installed SDL resampler. The stream
# preparation test opens SDL's dummy driver only.
src="$root/tools/test_vita_audio.cpp"
"${CXX:-c++}" "${flags[@]}" -DMIKUPAN_NAMESPACE=Scalar -c "$src" -o "$tmp_dir/scalar.o"
"${CXX:-c++}" "${flags[@]}" -DMIKUPAN_NAMESPACE=Vita -DMIKUPAN_VITA_AUDIO=1 \
    "$src" "$tmp_dir/scalar.o" "${libs[@]}" -o "$tmp_dir/test"
"$tmp_dir/test"
