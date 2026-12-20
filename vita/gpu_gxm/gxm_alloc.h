#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __vita__
#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>
#include <string.h>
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

    // Every free span before search_start is at most prefix_max bytes.
    // The bound includes alignment holes, independently of the next alignment.
    size_t search_start = 0;
    size_t prefix_max = 0;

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
        search_start = prefix_max = 0;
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
        search_start = prefix_max = 0;
        blocks.clear();
    }

    void *Alloc(size_t size_bytes, size_t align = 64U)
    {
        if (!base || size_bytes == 0)
            return nullptr;
        if (align < 16U)
            align = 16U;
        const size_t want = AlignUp(size_bytes, align);
        // With a smaller request even a previously rejected hole may fit.
        const size_t start = want > prefix_max ? search_start : 0;
        size_t largest = start ? prefix_max : 0;
        for (size_t i = start; i < blocks.size(); ++i)
        {
            if (!blocks[i].free)
                continue;
            const size_t aligned_off = AlignUp(blocks[i].offset, align);
            const size_t pad = aligned_off - blocks[i].offset;
            if (blocks[i].size < pad + want)
            {
                if (largest < blocks[i].size)
                    largest = blocks[i].size;
                continue;
            }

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
            search_start = i + 1;
            prefix_max = largest < pad ? pad : largest;
            used += want;
            if (used > peak)
                peak = used;
            return base + aligned_off;
        }
        search_start = blocks.size();
        prefix_max = largest;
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
        const uintptr_t p = (uintptr_t)ptr;
        return p >= (uintptr_t)base && p - (uintptr_t)base < capacity;
    }

private:
    // Only exact starts of live blocks can be released. Marking keeps all
    // offsets stable for subsequent searches, including repeated frees.
    size_t MarkFree(void *ptr)
    {
        if (!Owns(ptr))
            return blocks.size();
        const size_t off = (size_t)((uintptr_t)ptr - (uintptr_t)base);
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
        if (lo == blocks.size() || blocks[lo].offset != off || blocks[lo].free)
            return blocks.size();
        blocks[lo].free = true;
        if (used >= blocks[lo].size)
            used -= blocks[lo].size;
        return lo;
    }

public:
    void Free(void *ptr)
    {
        const size_t i = MarkFree(ptr);
        if (i == blocks.size())
            return;
        const size_t first = i && blocks[i - 1].free ? i - 1 : i;
        size_t end = i + 1;
        if (end < blocks.size() && blocks[end].free)
            ++end;
        if (first < search_start)
            search_start = first;
        if (end > first + 1)
        {
            blocks[first].size = blocks[end - 1].offset + blocks[end - 1].size - blocks[first].offset;
            blocks.erase(blocks.begin() + (ptrdiff_t)(first + 1), blocks.begin() + (ptrdiff_t)end);
        }
    }

    // Only call for a batch already safe to reclaim. The selector returns
    // nullptr for entries belonging to another heap. No GPU data moves.
    template <typename Entry, typename Select>
    void FreeBatch(const std::vector<Entry> &items, Select select)
    {
        size_t first = blocks.size();
        bool joined = false;
        for (const auto &item : items)
        {
            const size_t i = MarkFree(select(item));
            if (i == blocks.size())
                continue;
            if (i < first)
                first = i;
            if (!joined)
                joined = (i && blocks[i - 1].free) || (i + 1 < blocks.size() && blocks[i + 1].free);
        }
        if (first == blocks.size())
            return;
        if (first && blocks[first - 1].free)
            --first;
        if (first < search_start)
            search_start = first;
        if (!joined)
            return;

        // Only the suffix starting at the first possible join can change.
        size_t w = first;
        for (size_t r = first + 1; r < blocks.size(); ++r)
        {
            if (blocks[w].free && blocks[r].free)
                blocks[w].size += blocks[r].size;
            else
            {
                ++w;
                if (w != r)
                    blocks[w] = blocks[r];
            }
        }
        blocks.erase(blocks.begin() + (ptrdiff_t)(w + 1), blocks.end());
    }
};
#endif
