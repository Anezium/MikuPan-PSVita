#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
tmp_dir=$(mktemp -d)
trap 'rm -rf -- "$tmp_dir"' EXIT

# Stub only the kernel allocation and GPU mapping used by Init and Shutdown.
mkdir -p "$tmp_dir/psp2/kernel"
cat > "$tmp_dir/psp2/kernel/sysmem.h" <<'EOF'
#pragma once
using SceUID = int;
using SceSize = uint32_t;
using SceKernelMemBlockType = int;
constexpr int SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW = 0;
constexpr int SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE = 1;
static uint8_t *memory[2];
inline SceUID sceKernelAllocMemBlock(const char *, int type, SceSize bytes, void *)
{
    assert(!memory[type]);
    memory[type] = new uint8_t[bytes];
    return type;
}
inline int sceKernelGetMemBlockBase(int id, void **base)
{
    *base = memory[id];
    return 0;
}
inline void sceKernelFreeMemBlock(int id)
{
    delete[] memory[id];
    memory[id] = nullptr;
}
EOF
cat > "$tmp_dir/psp2/gxm.h" <<'EOF'
#pragma once
using SceGxmMemoryAttribFlags = unsigned;
inline int sceGxmMapMemory(void *, size_t, unsigned) { return 0; }
inline void sceGxmUnmapMemory(void *) {}
EOF

flags=(-std=c++17 -O2 -g -UNDEBUG -I "$tmp_dir")
if [[ -n ${MIKUPAN_SANITIZE:-} ]]; then
    flags+=("-fsanitize=$MIKUPAN_SANITIZE" -fno-sanitize-recover=all -fno-omit-frame-pointer)
fi
"${CXX:-c++}" "${flags[@]}" "$root/tools/test_vita_heap.cpp" -o "$tmp_dir/test"
"$tmp_dir/test"
"${CXX:-c++}" "${flags[@]}" -I "$root/engine/MikuPan/src" \
    "$root/tools/test_vita_meshcache.cpp" -o "$tmp_dir/meshcache"
"$tmp_dir/meshcache"
# Repeat with the optional static layouts to exercise rollback on every slot.
"${CXX:-c++}" "${flags[@]}" -DMIKUPAN_VITA_PACKED_PRESETS=1 -DMIKUPAN_VITA_EXTEND_PRESET_RUNS=1 \
    -I "$root/engine/MikuPan/src" \
    "$root/tools/test_vita_meshcache.cpp" -o "$tmp_dir/packed"
"$tmp_dir/packed"
