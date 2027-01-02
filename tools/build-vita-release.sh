#!/usr/bin/env bash
# Build the native-resolution anniversary preset with the installed VitaSDK.
set -euo pipefail

qa=OFF
if [[ $# == 3 && $1 == EU && $3 == --private-qa ]]; then
    qa=ON
elif [[ $# != 2 || "$1" != EU ]]; then
    echo "Usage: $0 EU OUT_OF_TREE_BUILD_DIR [--private-qa]" >&2
    exit 2
fi

root="$(cd "$(dirname "$0")/.." && pwd)"
out="$2"
export VITASDK="${VITASDK:-$HOME/vitasdk}"
export PATH="$VITASDK/bin:$PATH"
deps="${FFV_DEPS_DIR:-$HOME/vita-j0/fatal-frame/deps}"
version=""
if [[ -f "$root/vita/source-version.h" && ! -e "$root/.git" && ! -e "$root/engine/MikuPan/.git" ]]; then
    version="$root/vita/source-version.h"
fi

cmake -S "$root/vita" -B "$out" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DMIKUPAN_PLATFORM=vita -DMIKUPAN_REGION=EU \
    -DMIKUPAN_VITA_VERSION_FILE:FILEPATH="$version" \
    -DMIKUPAN_VITA_QA:BOOL="$qa" \
    -DMIKUPAN_VITA_JP_SEED:FILEPATH="${MIKUPAN_VITA_JP_SEED:-}" \
    -DMIKUPAN_VITA_CN_SEED:FILEPATH="${MIKUPAN_VITA_CN_SEED:-}" \
    -DFFV_UPDATE_PREFIX:PATH="${FFV_UPDATE_PREFIX:-$deps/vita-updater}" \
    -DFFV_DEPS_DIR:PATH="$deps" -DFFV_FFMPEG_PREFIX:PATH="$deps/ffmpeg-vita" \
    -DMIKUPAN_VITA_LIVEAREA_DIR:PATH="${MIKUPAN_VITA_LIVEAREA_DIR-$HOME/vita-j0/fatal-frame/livearea}" \
    -DMIKUPAN_GPU_BACKEND=gxm -DMIKUPAN_RW_PIN=0x819C0000 \
    -DMIKUPAN_VITA_GPU_SKINNING=OFF \
    -DMIKUPAN_VITA_NATIVE_SCENE=ON -DMIKUPAN_VITA_COMPACT_SCENE=OFF \
    -DMIKUPAN_VITA_LOT4_DIAG=OFF -DMIKUPAN_VITA_RENDER_LTO=ON -DMIKUPAN_VITA_PERF_PROFILE=OFF \
    -DMIKUPAN_VITA_GRID_TILE_COPY=ON -DMIKUPAN_VITA_GRID_READ_DEPTH_ONLY=ON \
    -DMIKUPAN_VITA_INDEX_ACTORS=ON -DMIKUPAN_VITA_SHORT_MESH_VS=ON \
    -DMIKUPAN_VITA_PACKED_PRESETS=ON -DMIKUPAN_VITA_EXTEND_PRESET_RUNS=ON \
    -DMIKUPAN_VITA_MESH_REFRESH=ON

cmake --build "$out" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-4}" --target check_vita_image
printf 'Built and checked %s (EU)\n' "$out/MikuPanVita.vpk"
