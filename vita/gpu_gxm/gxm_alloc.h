#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __vita__
#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>
#include <vector>

/* Simple first-fit free-list sub-allocator over one contiguous GPU-mapped
 * SceUID memblock (CDRAM or LPDDR). Avoids hitting the Vita's small per-process
 * memblock handle limit when MikuPan creates hundreds of textures and buffers. */
struct GxmLinearHeap
{
    SceUID uid = -1;
    uint8_t *base = nullptr;
    size_t capacity = 0;
    size_t used = 0;
    size_t peak = 0;
    bool gpu_mapped = false;

    struct Block
    {
        size_t offset;
        size_t size;
        bool free;
    };
    std::vector<Block> blocks;

    static size_t AlignUp(size_t v, size_t a)
    {
        return (v + a - 1U) & ~(a - 1U);
    }

    bool Init(const char *name, SceKernelMemBlockType type, size_t size_bytes,
              SceGxmMemoryAttribFlags gpu_attrib)
    {
        const size_t align = (type == SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW)
                                 ? (256U * 1024U)
                                 : (4U * 1024U);
        size_bytes = AlignUp(size_bytes, align);
        uid = sceKernelAllocMemBlock(name, type, (SceSize)size_bytes, nullptr);
        if (uid < 0)
            return false;
        void *ptr = nullptr;
        if (sceKernelGetMemBlockBase(uid, &ptr) < 0 || !ptr)
        {
            sceKernelFreeMemBlock(uid);
            uid = -1;
            return false;
        }
        if (sceGxmMapMemory(ptr, size_bytes, gpu_attrib) != 0)
        {
            sceKernelFreeMemBlock(uid);
            uid = -1;
            return false;
        }
        base = (uint8_t *)ptr;
        capacity = size_bytes;
        used = 0;
        peak = 0;
        gpu_mapped = true;
        blocks.clear();
        blocks.push_back({0, size_bytes, true});
        return true;
    }

    void Shutdown()
    {
        if (gpu_mapped && base)
        {
            sceGxmUnmapMemory(base);
            gpu_mapped = false;
        }
        if (uid >= 0)
        {
            sceKernelFreeMemBlock(uid);
            uid = -1;
        }
        base = nullptr;
        capacity = 0;
        used = 0;
        peak = 0;
        blocks.clear();
    }

    void *Alloc(size_t size_bytes, size_t align = 64U)
    {
        if (!base || size_bytes == 0)
            return nullptr;
        if (align < 16U)
            align = 16U;
        const size_t want = AlignUp(size_bytes, align);
        for (size_t i = 0; i < blocks.size(); ++i)
        {
            if (!blocks[i].free)
                continue;
            const size_t aligned_off = AlignUp(blocks[i].offset, align);
            const size_t pad = aligned_off - blocks[i].offset;
            if (blocks[i].size < pad + want)
                continue;

            const size_t rem = blocks[i].size - (pad + want);
            if (pad > 0)
            {
                blocks.insert(blocks.begin() + (ptrdiff_t)i, {blocks[i].offset, pad, true});
                ++i;
                blocks[i].offset = aligned_off;
                blocks[i].size -= pad;
            }
            if (rem > 0)
            {
                blocks.insert(blocks.begin() + (ptrdiff_t)(i + 1), {aligned_off + want, rem, true});
            }
            blocks[i].size = want;
            blocks[i].free = false;
            used += want;
            if (used > peak)
                peak = used;
            return base + aligned_off;
        }
        return nullptr;
    }

    void Stats(size_t *largest_free, size_t *free_blocks) const
    {
        size_t largest = 0;
        size_t count = 0;
        for (const auto &block : blocks)
        {
            if (!block.free)
                continue;
            if (block.size > largest)
                largest = block.size;
            ++count;
        }
        *largest_free = largest;
        *free_blocks = count;
    }

    bool Owns(const void *ptr) const
    {
        if (!base || !ptr)
            return false;
        const uint8_t *p = (const uint8_t *)ptr;
        return p >= base && p < base + capacity;
    }

    void Free(void *ptr)
    {
        if (!Owns(ptr))
            return;
        const size_t off = (size_t)((const uint8_t *)ptr - base);
        /* Blocks tile the heap in ascending offset order (Alloc only splits
         * in place, Free only merges neighbours), so the block that starts
         * at `off` is found by binary search instead of a linear scan over
         * every live texture and buffer. */
        size_t lo = 0;
        size_t hi = blocks.size();
        while (lo < hi)
        {
            const size_t mid = lo + ((hi - lo) >> 1);
            if (blocks[mid].offset < off)
                lo = mid + 1;
            else
                hi = mid;
        }
        {
            const size_t i = lo;
            if (i < blocks.size() && blocks[i].offset == off && !blocks[i].free)
            {
                blocks[i].free = true;
                if (used >= blocks[i].size)
                    used -= blocks[i].size;
                /* Coalesce with next */
                if (i + 1 < blocks.size() && blocks[i + 1].free)
                {
                    blocks[i].size += blocks[i + 1].size;
                    blocks.erase(blocks.begin() + (ptrdiff_t)(i + 1));
                }
                /* Coalesce with prev */
                if (i > 0 && blocks[i - 1].free)
                {
                    blocks[i - 1].size += blocks[i].size;
                    blocks.erase(blocks.begin() + (ptrdiff_t)i);
                }
                return;
            }
        }
    }
};
#endif
