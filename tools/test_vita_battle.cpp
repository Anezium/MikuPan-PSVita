// Run both title and battle introduction queues with a small pack and GPU stub.
// Each tick can issue a single small read or a single complete GPU upload.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "mikupan/bake/mikupan_bake_format.h"

using namespace MikuPanBake;

#include "preload_type.inc"

struct Pack
{
    PackHeader header{};
    TexturePreload preload{};
    std::vector<uint32_t> entry_sizes;
    std::vector<unsigned> prepared = std::vector<unsigned>(4);
    TextureEntry directory[4]{};
    std::vector<uint8_t> pixel_file;
};

static std::unique_ptr<Pack> g_pack;
static std::vector<unsigned> g_textures(4);
static unsigned reads, uploads, on_demand, discards;
static int g_player_costume, g_player_black_white;
static bool fail_read, fail_upload;

static bool ReadAt(const std::vector<uint8_t> &src, uint64_t pos, void *dst, size_t n)
{
    assert(n && n <= (g_pack->preload.title ? 65536 : 32768) && pos + n <= src.size());
    ++reads;
    if (fail_read) return false;
    std::memcpy(dst, src.data() + pos, n);
    return true;
}

static unsigned MikuPan_GPUCreateTextureRGBA8(int w, int h, const void *p, int pitch, int repeat, int mip)
{
    const size_t offset = w == 256 ? 0 : 256 * 256 * 4;
    assert(pitch == w * 4 && repeat == 1 && !mip);
    assert(std::memcmp(p, g_pack->pixel_file.data() + offset, (size_t)pitch * h) == 0);
    ++uploads;
    return fail_upload ? 0 : 20 + uploads;
}

static struct { bool used; } slots[32];
static constexpr unsigned kMaxTextures = 32;
static struct {
    size_t available;
    void Stats(size_t *largest, size_t *count) { *largest = available; *count = 1; }
} g_cdram_heap;
#define g_textures slots
#include "preload_gpu.inc"
#undef g_textures

static unsigned CreateTexture(uint32_t id)
{
    const unsigned owner = g_pack->directory[id].owner;
    if (!g_textures[owner]) std::swap(g_textures[owner], g_pack->prepared[owner]);
    if (!g_textures[owner]) g_textures[owner] = 100 + ++on_demand;
    return g_textures[id] = g_textures[owner];
}

static void MikuPan_GPUReleaseTexture(unsigned id)
{
    assert(id && std::find(g_textures.begin(), g_textures.end(), id) == g_textures.end());
    ++discards;
}

#define MIKUPAN_USE_GXM_BACKEND 1
#include "preload_api.inc"

using u_char = unsigned char;
struct MOVE_BOX
{
    struct { u_char *pu8; } comm_add;
};
#include "fade_duration.inc"

static void check_fade_commands()
{
    // Both command payloads occur back-to-back in packed enemy scripts.
    // Exercise both alignments, a nonzero high byte and the largest sum.
    constexpr u_char commands[] = {
        1, 50, 100, 60, 0, 60, 0, 120, 0,
        1, 50, 100, 10, 0, 20, 0, 120, 0,
        0, 0, 0, 0x13, 1, 0x27, 2, 0, 0,
        0, 0, 0, 255, 255, 255, 255, 0, 0
    };
    for (unsigned offset = 0; offset < 4; ++offset)
    {
        alignas(4) u_char bytes[sizeof(commands) + 3]{};
        std::memcpy(bytes + offset, commands, sizeof(commands));
        MOVE_BOX mb{{bytes + offset}};
        for (int expected : {120, 30, 0x33a, 131070})
        {
            u_char *start = mb.comm_add.pu8;
            assert(ReadFadeDuration(&mb) == expected);
            assert(mb.comm_add.pu8 == start + 9);
        }
        assert(!std::memcmp(bytes + offset, commands, sizeof(commands)));
    }
}

struct List
{
    TextureListHeader h{{'M', 'P', 'T', 'X'}, 5, 7711, 0, 0, {}};
    uint32_t ids[5] = {2, 0, 1, 999, 3};
};

static void step()
{
    const unsigned before = reads + uploads;
    MikuPan_BakedTexture_StepPreload();
    assert(reads + uploads <= before + 1);
}

static void check_file_priority()
{
    List list;
    list.h.count = 1;
    MikuPan_BakedTexture_BeginTitle();
    MikuPan_BakedTexture_QueueModel(&list, sizeof(list), 1);
    static_assert(TexturePreload::max_deferrals > 0 && TexturePreload::max_deferrals < 255);
    auto active = [](bool on) {
        MikuPan_BakedTexture_SetGameReadBytes(on ? TexturePreload::large_read : 0);
    };
    active(1);
    step(); // Until fast storage is established, do not stall the queue.
    assert(reads == 1 && !uploads && !g_pack->preload.deferred);
    MikuPan_BakedTexture_EndTitle();
    MikuPan_BakedTexture_BeginTitle();
    MikuPan_BakedTexture_QueueModel(&list, sizeof(list), 1);
    assert(!g_pack->preload.fast_read);
    g_pack->preload.fast_read = true; // Deterministic independent of host timing.
    reads = 0;
    step();
    assert(!reads && !uploads && !g_pack->preload.pixels);
    MikuPan_BakedTexture_SetGameReadBytes(TexturePreload::large_read - 1);
    step(); // Smaller files cannot consume the budget.
    assert(reads == 1 && !uploads && g_pack->preload.deferred == 1);
    active(1);
    for (unsigned i = 1; i < TexturePreload::max_deferrals; ++i) step();
    assert(reads == 1 && !uploads && g_pack->preload.filled == 65536);
    step(); // The title budget has been exhausted.
    assert(reads == 2 && !uploads);
    active(0);
    for (unsigned i = reads; i < 4; ++i) step();
    assert(reads == 4 && !uploads);
    active(1);
    step(); // A staged upload never waits for a new file.
    assert(reads == 4 && uploads == 1 && g_pack->prepared[0]);
    List later = list;
    later.ids[0] = 1;
    MikuPan_BakedTexture_QueueModel(&later, sizeof(later), 1);
    step(); // Appending models after an empty queue cannot renew the budget.
    assert(reads == 5 && uploads == 1 && g_pack->preload.filled == 512);
    MikuPan_BakedTexture_EndTitle();
    MikuPan_BakedTexture_DiscardUnused();
    assert(discards == 1);
    MikuPan_BakedTexture_BeginTitle();
    MikuPan_BakedTexture_QueueModel(&list, sizeof(list), 1);
    assert(!g_pack->preload.fast_read);
    g_pack->preload.fast_read = true;
    step();
    assert(reads == 5 && !g_pack->preload.pixels && g_pack->preload.deferred == 1);
    MikuPan_BakedTexture_EndTitle();
    MikuPan_BakedTexture_QueueModel(&list, sizeof(list), 0);
    step(); // READY keeps its original 32 KiB slice.
    assert(reads == 6 && g_pack->preload.filled == 32768 && !g_pack->preload.deferred);
    MikuPan_BakedTexture_ResetPreload();
    active(0);
    discards = reads = uploads = 0;
}

static void check_title()
{
    List player;
    player.h.count = 3;
    player.h.flags = kListFlagPlayer;
    player.h.costume = 3;
    g_pack->entry_sizes = {16 + sizeof(player)};
    assert(!MikuPan_BakedTexture_QueuePlayer(&player, 0));
    MikuPan_BakedTexture_BeginTitle();
    g_player_costume = 5;
    g_player_black_white = 1;
    assert(!MikuPan_BakedTexture_QueuePlayer(nullptr, 0));
    assert(!MikuPan_BakedTexture_QueuePlayer(&player, -1));
    assert(!MikuPan_BakedTexture_QueuePlayer(&player, 1));
    List bad = player;
    bad.h.count = 4;
    assert(!MikuPan_BakedTexture_QueuePlayer(&bad, 0)); // contains id 999
    bad = player;
    bad.h.flags |= 2;
    assert(!MikuPan_BakedTexture_QueuePlayer(&bad, 0));
    bad = player;
    bad.h.count = UINT32_MAX;
    assert(!MikuPan_BakedTexture_QueuePlayer(&bad, 0));
    g_pack->entry_sizes[0] = 16 + sizeof(player.h) + 3 * sizeof(uint32_t) - 1;
    assert(!MikuPan_BakedTexture_QueuePlayer(&player, 0));
    assert(!g_pack->preload.player_count && !g_pack->preload.count);
    assert(g_player_costume == 5 && g_player_black_white == 1);
    g_pack->entry_sizes[0]++;

    for (unsigned trial = 0; trial < 13; ++trial)
    {
        std::fill(g_textures.begin(), g_textures.end(), 0);
        on_demand = reads = uploads = 0;
        g_player_black_white = 1;
        MikuPan_BakedTexture_BeginTitle();
        List temp = player;
        assert(MikuPan_BakedTexture_QueuePlayer(&temp, 0));
        assert(!MikuPan_BakedTexture_QueuePlayer(&temp, 0));
        temp = {}; // next load overwrites the original memory
        temp.ids[0] = 3;
        assert(g_player_costume == 3 && !g_player_black_white);
        assert(g_pack->preload.count == 2 && !g_textures[2]);
        fail_read = trial == 9;
        fail_upload = trial == 10;
        g_cdram_heap.available = trial == 11 ? 262144 : 2 * 1024 * 1024;
        if (trial == 12) g_textures[0] = 42;
        for (unsigned n = 0; n < trial; ++n) step();
        g_player_black_white = 1; // finalization must not re-select a CLUT
        MikuPan_BakedTexture_EndTitle();
        assert(g_player_black_white == 1 && g_textures[0] == g_textures[2]);
        assert(g_textures[0] && g_textures[1] && !g_textures[3]);
        assert(!g_pack->preload.pixels && !g_pack->preload.title);
        if (trial <= 8) assert(on_demand == 2 - (trial >= 5) - (trial >= 7));
        else if (trial == 12) assert(!on_demand && g_textures[2] == 42);
        else assert(on_demand == 2);
    }

    // The title can append mapped models after reading has already begun.
    // A speculative model with no time left must not force a blocking upload.
    std::fill(g_textures.begin(), g_textures.end(), 0);
    List a, b;
    a.h.count = 1;
    b.h.count = 1;
    b.ids[0] = 1;
    MikuPan_BakedTexture_QueueModel(&a, sizeof(a), 1);
    assert(!g_pack->preload.count);
    MikuPan_BakedTexture_BeginTitle();
    MikuPan_BakedTexture_QueueModel(&a, sizeof(a), 0);
    assert(!g_pack->preload.count);
    MikuPan_BakedTexture_QueueModel(&a, sizeof(a), 1);
    step();
    MikuPan_BakedTexture_QueueModel(&b, sizeof(b), 1);
    MikuPan_BakedTexture_QueueModel(&a, sizeof(a), 1);
    assert(g_pack->preload.count == 2);
    for (int i = 0; i < 5; ++i) step();
    MikuPan_BakedTexture_EndTitle();
    assert(g_pack->prepared[0] && !g_textures[0] && !g_textures[1] && !on_demand);
    MikuPan_BakedTexture_DiscardUnused();
    assert(!g_pack->prepared[0] && discards == 1);
    MikuPan_BakedTexture_DiscardUnused();
    assert(discards == 1);

    // The largest original stage texture is 256 x 512. An alias claiming
    // this image transfers ownership before unused textures are released.
    g_pack->directory[2].height = g_pack->directory[0].height = 512;
    g_pack->pixel_file.resize(512 * 256 * 4, 97);
    MikuPan_BakedTexture_BeginTitle();
    MikuPan_BakedTexture_QueueModel(&a, sizeof(a), 1);
    for (int i = 0; i < 9; ++i) step();
    MikuPan_BakedTexture_EndTitle();
    const auto ready = g_pack->prepared[0];
    assert(ready && !g_textures[0] && CreateTexture(2) == ready);
    assert(g_textures[0] == ready && !g_pack->prepared[0] && !on_demand);
    MikuPan_BakedTexture_DiscardUnused();
    assert(discards == 1);
}

int main()
{
    check_fade_commands();
    auto queue = [](List l = {}) { MikuPan_BakedTexture_QueueModel(&l, sizeof(l), 0); };
    queue();
    step();
    g_pack = std::make_unique<Pack>();
    g_pack->header.build_stamp = 7711;
    g_pack->directory[2] = g_pack->directory[0] = {0, 256, 256, 0};
    g_pack->directory[1] = {262144, 16, 8, 1};
    g_pack->directory[3] = {0, 512, 512, 3};
    g_pack->pixel_file.resize(262144 + 512);
    for (size_t i = 0; i < g_pack->pixel_file.size(); ++i)
        g_pack->pixel_file[i] = uint8_t(i / 53 + i % 271);
    g_cdram_heap.available = 2 * 1024 * 1024;

    List bad;
    check_file_priority();
    MikuPan_BakedTexture_QueueModel(&bad, sizeof(bad.h) + sizeof(bad.ids) - 1, 0);
    bad.h.flags = kListFlagPlayer;
    queue(bad);
    bad.h.flags = 0;
    bad.h.build_stamp++;
    queue(bad);
    step();
    assert(!reads && !uploads);

    queue();
    queue();
    assert(g_pack->preload.count == 2);
    for (int i = 0; i < 7; ++i) step();
    assert(reads == 7 && !uploads);
    MikuPan_BakedTexture_ResetPreload();
    assert(!g_pack->preload.pixels && !g_textures[0]);

    // A normal load can win the race between steps. No partial data may
    // be used for the next image or exposed to the renderer.
    queue();
    step();
    g_textures[0] = 3;
    for (int i = 0; i < 5; ++i) step();
    assert(g_textures[0] == 3 && g_textures[1] == 21 && uploads == 1);
    g_textures[0] = 0;
    for (int failure = 0; failure < 4; ++failure)
    {
        fail_read = failure == 0;
        fail_upload = failure == 1;
        g_cdram_heap.available = failure == 2 ? 262144 : 2 * 1024 * 1024;
        for (unsigned i = 1; i < 16; ++i) slots[i].used = failure == 3;
        queue();
        for (int i = 0; i < 12; ++i) step();
        assert(!g_textures[0] && !g_pack->preload.pixels && !g_pack->preload.count);
    }
    assert(uploads == 2);
    slots[1].used = false;
    queue();
    for (int i = 0; i < 9; ++i) step();
    assert(g_textures[0] == 23 && g_textures[1] == 21 && !g_textures[3]);
    queue();
    step();
    assert(uploads == 3 && !g_pack->preload.count);
    check_title();
    std::puts("Title and battle queues passed reads, aliases, interruptions and memory pressure");
}
