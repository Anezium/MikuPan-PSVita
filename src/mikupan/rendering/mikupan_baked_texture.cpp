#include "mikupan/mikupan_region.h"
#include "mikupan_baked_texture.h"

#include "mikupan/bake/mikupan_bake.h"
#include "mikupan/bake/mikupan_bake_format.h"
#include "mikupan/io/mikupan_file.h"
#ifdef MIKUPAN_COMPACT_DATA
#include "mikupan/io/mikupan_compact.h"
#include <SDL3/SDL_iostream.h>
#endif
#include "mikupan/io/mikupan_undub.h"
#include "mikupan/io/mikupan_xbox_costume.h"
#include "mikupan/mikupan_japanese_text.h"
#include "mikupan/mikupan_config.h"
#include "mikupan_gl_compat.h"
#include "mikupan_gpu.h"
#include "mikupan_pipeline.h"
#include "os/eeiop/cdvd/eecdvd.h"
#include "spdlog/spdlog.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>


MIKUPAN_NAMESPACE_BEGIN

extern char* file_name[];
extern int loadbw_flg;

namespace
{

using namespace MikuPanBake;
namespace fs = std::filesystem;

constexpr uint64_t kSectorSize = 0x800;

#ifdef MIKUPAN_USE_GXM_BACKEND
struct TexturePreload
{
    static constexpr unsigned capacity = 128;
    static constexpr unsigned player_capacity = 64;
    static constexpr unsigned max_bytes = 512 * 1024;
    static constexpr unsigned max_deferrals = 24;
    static constexpr unsigned large_read = 256 * 1024;
    uint32_t owners[capacity], player[player_capacity];
    unsigned next = 0, count = 0, filled = 0, allocated = 0, player_count = 0;
    bool title = false, stopped = false, fast_read = false;
    unsigned char deferred = 0;
    std::unique_ptr<uint8_t[]> pixels;
};
#endif

#ifdef MIKUPAN_COMPACT_DATA
struct PackStream
{
    std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)> io{nullptr, SDL_CloseIO};
    explicit operator bool() const { return bool(io); }
};
#else
using PackStream = std::ifstream;
#endif

/// The loaded pack. Archive entries are read on the IOP thread and texture
/// pixels on the render thread, so each has its own file handle.
struct Pack
{
    PackHeader header{};
    std::vector<TextureEntry> directory;
    std::vector<EntryOverride> entries;
    std::vector<uint32_t> entry_sectors;///< IMG_HD.BIN start sector per file
    std::vector<uint32_t> entry_sizes;  ///< IMG_HD.BIN size per file
    std::vector<Tex2DEntry> tex2d;
    std::vector<Tex2DDerived> derived;
    std::vector<PatchRecord> patches;
    std::vector<PatchRange> patch_ranges;
    std::mutex entry_mutex;
    PackStream entry_file;
    PackStream pixel_file;
#ifdef MIKUPAN_USE_GXM_BACKEND
    TexturePreload preload{};
    // Kept separate from g_textures until first use. Some mapped objects
    // are hidden by events or aren't drawn in the starting room.
    std::vector<unsigned int> prepared;
#endif
};

std::unique_ptr<Pack> g_pack;
/// GPU texture per id, 0 until created. Aliases share their owner's texture.
std::vector<unsigned int> g_textures;
std::vector<uint8_t> g_pixels;

std::atomic<int> g_state{MIKUPAN_BAKE_IDLE};
std::thread g_bake_thread;
std::atomic<bool> g_bake_finished{false};
std::atomic<bool> g_bake_cancel{false};
std::atomic<float> g_progress{0.0f};
std::atomic<const char*> g_stage{""};
std::mutex g_error_mutex;
std::string g_error;
bool g_bake_ok = false;

int g_player_costume = 0;
int g_player_black_white = 0;
int g_animation_frame = 0;
bool g_reported_unbaked = false;
bool g_reported_stamp = false;
bool g_reported_read = false;

void SetError(const std::string& error)
{
    std::lock_guard<std::mutex> lock(g_error_mutex);
    g_error = error;
}

/// The undub swaps Miku's model, and its archive has entries of its own, so
/// it keeps a pack of its own, as each release does: switching between them
/// never bakes again.
const char* PackFileName()
{
#ifdef BUILD_EU_VERSION
    return MikuPan_Undub_IsActive() ? "IMG_TEX_EU_UNDUB.BIN" : "IMG_TEX_EU.BIN";
#else
    return MikuPan_Undub_IsActive() ? "IMG_TEX_UNDUB.BIN" : kPackFileName;
#endif
}

std::string PackPath(const char* name = PackFileName())
{
    char path[1024];

    if (!MikuPan_ResolveUserPath(name, path, sizeof(path)))
    {
        return std::string();
    }

    return path;
}

/// The pack to read. On PS Vita, also check the optional game subfolder.
/// Baking always writes PackPath().
std::string ReadPackPath(const char* name = PackFileName())
{
    std::string path = PackPath(name);
#ifdef __vita__
    std::error_code ec;
    if (!path.empty() && fs::is_regular_file(path, ec))
    {
        return path;
    }

    const std::string candidate =
        (fs::path("ux0:data/MikuPan/game") / name).generic_string();
    if (fs::is_regular_file(candidate, ec))
    {
        return candidate;
    }
#endif
    return path;
}

void OpenStreamForPack(PackStream& file, const std::string& path)
{
#ifdef MIKUPAN_COMPACT_DATA
    const auto base = MikuPan_Undub_IsActive() ? ReadPackPath("IMG_TEX_EU.BIN") : std::string();
    file.io.reset(MikuPanCompact::OpenTexture(path.c_str(), base.empty() ? nullptr : base.c_str()));
#else
    file.open(path, std::ios::binary);
#endif
}

bool ReadAt(PackStream& file, uint64_t offset, void* dst, size_t size)
{
#ifdef MIKUPAN_COMPACT_DATA
    return !size || MikuPan_ReadOpenDataFile(file.io.get(), offset, dst, size);
#else
    file.clear();
    file.seekg((std::streamoff)offset);
    file.read((char*)dst, (std::streamsize)size);
    return (bool)file;
#endif
}

bool ReadDataFile(const char* name, std::vector<uint8_t>* out)
{
    const u_int size = MikuPan_GetDataFileSize(name);
    out->resize(size);
    return size != 0 && MikuPan_ReadDataFileRange(name, 0, out->data(), size);
}

/// Opens the pack and checks that it was baked from the data set the game
/// is about to load. `why` says what is missing or stale.
std::unique_ptr<Pack> OpenPack(std::string* why)
{
    const std::string path = ReadPackPath();
    auto pack = std::make_unique<Pack>();
    OpenStreamForPack(pack->pixel_file, path);
#ifdef MIKUPAN_COMPACT_DATA
    const auto length = pack->pixel_file ? SDL_GetIOSize(pack->pixel_file.io.get()) : -1;
    const uint64_t file_size = length > 0 ? uint64_t(length) : 0;
#else
    std::error_code ec;
    const uint64_t file_size = path.empty() ? 0 : fs::file_size(path, ec);
#endif
    if (!pack->pixel_file || file_size < sizeof(PackHeader))
    {
        *why = "no texture pack yet";
        return nullptr;
    }

    PackHeader& h = pack->header;

    if (!ReadAt(pack->pixel_file, 0, &h, sizeof(h))
        || std::memcmp(h.magic, kPackMagic, 4) != 0
        || h.version != kPackVersion || h.pack_size != file_size)
    {
        *why = "the texture pack is incomplete or from another version";
        return nullptr;
    }

    /// Every table the header describes must lie inside the file before
    /// anything is allocated from its sizes.
    const auto fits = [file_size](uint64_t offset, uint64_t count,
                                  uint64_t item) {
        return count <= file_size / item && offset <= file_size
               && count * item <= file_size - offset;
    };

    if (h.entry_count > 65536 || h.source_hd_size != uint64_t(h.entry_count) * 8
        || h.texture_count > 65536 || h.tex2d_count > 65536
        || h.derived_count > 65536 || h.patch_count > 131072
        || !fits(h.source_hd_offset, h.source_hd_size, 1)
        || !fits(h.texture_directory_offset, h.texture_count,
                 sizeof(TextureEntry))
        || !fits(h.entry_directory_offset, h.entry_count,
                 sizeof(EntryOverride))
        || !fits(h.probe_offset, h.entry_count, sizeof(EntryProbe))
        || !fits(h.tex2d_directory_offset, h.tex2d_count, sizeof(Tex2DEntry))
        || !fits(h.derived_offset, h.derived_count, sizeof(Tex2DDerived))
        || !fits(h.patch_offset, h.patch_count, sizeof(PatchRecord))
        || !fits(h.patch_range_offset, h.entry_count, sizeof(PatchRange)))
    {
        *why = "the texture pack is damaged";
        return nullptr;
    }

    std::vector<uint8_t> hd;
    std::vector<uint8_t> baked_hd(h.source_hd_size);

    if (!ReadDataFile("IMG_HD.BIN", &hd) || hd.size() != h.source_hd_size
        || h.entry_count != hd.size() / 8
        || h.source_hd_offset + h.source_hd_size > file_size
        || !ReadAt(pack->pixel_file, h.source_hd_offset, baked_hd.data(),
                   baked_hd.size())
        || baked_hd != hd
        || h.source_bd_size != MikuPan_GetDataFileSize("IMG_BD.BIN"))
    {
        *why = "the texture pack was baked from other game data";
        return nullptr;
    }

    pack->directory.resize(h.texture_count);
    pack->entries.resize(h.entry_count);

    if (h.texture_directory_offset
                + (uint64_t)h.texture_count * sizeof(TextureEntry)
            > file_size
        || h.entry_directory_offset
                   + (uint64_t)h.entry_count * sizeof(EntryOverride)
               > file_size
        || !ReadAt(pack->pixel_file, h.texture_directory_offset,
                   pack->directory.data(),
                   pack->directory.size() * sizeof(TextureEntry))
        || !ReadAt(pack->pixel_file, h.entry_directory_offset,
                   pack->entries.data(),
                   pack->entries.size() * sizeof(EntryOverride)))
    {
        *why = "the texture pack is damaged";
        return nullptr;
    }

    for (uint32_t id = 0; id < h.texture_count; id++)
    {
        const TextureEntry& e = pack->directory[id];

        if (e.owner >= h.texture_count
            || pack->directory[e.owner].owner != e.owner
            || pack->directory[e.owner].offset != e.offset
            || !e.width || !e.height || e.width > 4096 || e.height > 4096
            || !fits(e.offset, uint64_t(e.width) * e.height, 4))
        {
            *why = "the texture pack is damaged";
            return nullptr;
        }
    }

    std::vector<EntryProbe> probes(h.entry_count);

    if (h.probe_offset + (uint64_t)h.entry_count * sizeof(EntryProbe)
            > file_size
        || !ReadAt(pack->pixel_file, h.probe_offset, probes.data(),
                   probes.size() * sizeof(EntryProbe)))
    {
        *why = "the texture pack is damaged";
        return nullptr;
    }

    /// The pack replaces whole archive entries, so it must have been baked
    /// from these very entries: compare a probe of each with IMG_BD.BIN.
    void* bd = MikuPan_OpenDataFile("IMG_BD.BIN");
    bool same_data = bd != nullptr;
    pack->entry_sectors.resize(h.entry_count);
    pack->entry_sizes.resize(h.entry_count);

    for (uint32_t i = 0; i < h.entry_count; i++)
    {
        uint32_t sector;
        uint32_t size;
        std::memcpy(&sector, &hd[i * 8], 4);
        std::memcpy(&size, &hd[i * 8 + 4], 4);
        pack->entry_sectors[i] = sector;
        pack->entry_sizes[i] = size;

        const EntryOverride& o = pack->entries[i];
        if (o.size == 0)
        {
            continue;
        }

        if (o.size != size || !fits(o.offset, o.size, 1))
        {
            MikuPan_CloseDataFile(bd);
            *why = "the texture pack is damaged";
            return nullptr;
        }

        EntryProbe probe = {};
        same_data = same_data
                    && MikuPan_ReadOpenDataFile(
                        bd, (int64_t)(sector * kSectorSize + ProbeOffset(size)),
                        probe.bytes, std::min<size_t>(size, sizeof(probe)))
                    && std::memcmp(probe.bytes, probes[i].bytes,
                                   sizeof(probe))
                           == 0;
    }

    MikuPan_CloseDataFile(bd);

    if (!same_data)
    {
        *why = "the texture pack was baked from another IMG_BD.BIN";
        return nullptr;
    }

    /// 2D textures: the directory, the derived textures and the stamps.
    pack->tex2d.resize(h.tex2d_count);
    pack->derived.resize(h.derived_count);
    pack->patches.resize(h.patch_count);
    pack->patch_ranges.resize(h.entry_count);

    if (!ReadAt(pack->pixel_file, h.tex2d_directory_offset, pack->tex2d.data(),
                pack->tex2d.size() * sizeof(Tex2DEntry))
        || !ReadAt(pack->pixel_file, h.derived_offset, pack->derived.data(),
                   pack->derived.size() * sizeof(Tex2DDerived))
        || !ReadAt(pack->pixel_file, h.patch_offset, pack->patches.data(),
                   pack->patches.size() * sizeof(PatchRecord))
        || !ReadAt(pack->pixel_file, h.patch_range_offset,
                   pack->patch_ranges.data(),
                   pack->patch_ranges.size() * sizeof(PatchRange)))
    {
        *why = "the texture pack is damaged";
        return nullptr;
    }

    for (const Tex2DEntry& e : pack->tex2d)
    {
        if (e.width == 0 || e.height == 0 || e.width > 4096 || e.height > 4096
            || (e.offset != 0
                && !fits(e.offset, uint64_t(e.width) * e.height, 4))
            || (uint64_t)e.derived_first + e.derived_count > h.derived_count)
        {
            *why = "the texture pack is damaged";
            return nullptr;
        }
    }

    for (const Tex2DDerived& d : pack->derived)
    {
        if (d.id >= h.tex2d_count || pack->tex2d[d.id].offset == 0)
        {
            *why = "the texture pack is damaged";
            return nullptr;
        }
    }

    for (uint32_t i = 0; i < h.entry_count; i++)
    {
        const PatchRange& r = pack->patch_ranges[i];

        if ((uint64_t)r.first + r.count > h.patch_count)
        {
            *why = "the texture pack is damaged";
            return nullptr;
        }

        for (uint32_t k = 0; k < r.count; k++)
        {
            if ((uint64_t)pack->patches[r.first + k].offset + 16
                > pack->entry_sizes[i])
            {
                *why = "the texture pack is damaged";
                return nullptr;
            }
        }
    }

    OpenStreamForPack(pack->entry_file, path);
    if (!pack->entry_file)
    {
        *why = "the texture pack cannot be opened";
        return nullptr;
    }

    return pack;
}

/// First-launch bake: reads the user's IMG_HD.BIN / IMG_BD.BIN and writes
/// the pack next to the configuration, through a temporary file so an
/// interrupted bake never leaves a pack that looks valid.
void BakeThread()
{
    const std::string path = PackPath();
    const std::string temp = path + ".part";
    std::string error;

    Source source;
    void* bd = MikuPan_OpenDataFile("IMG_BD.BIN");

    source.bd_size = MikuPan_GetDataFileSize("IMG_BD.BIN");
    source.read_bd = [bd](uint64_t offset, void* buffer, size_t size) {
        return MikuPan_ReadOpenDataFile(bd, (int64_t)offset, buffer, size);
    };

    for (int i = 0; i < GetFileNameCount(); i++)
    {
        source.names.push_back(file_name[i]);
    }

    std::fstream out;

    if (path.empty())
    {
        error = "no user folder to store the texture pack in";
    }
    else if (bd == nullptr || !ReadDataFile("IMG_HD.BIN", &source.hd))
    {
        error = "cannot read IMG_HD.BIN / IMG_BD.BIN";
    }
    else
    {
        out.open(temp, std::ios::binary | std::ios::in | std::ios::out
                           | std::ios::trunc);
        if (!out)
        {
            error = "cannot write " + temp;
        }
    }

    bool ok = false;

    if (error.empty())
    {
        Sink sink;
        sink.write = [&out](uint64_t offset, const void* data, size_t size) {
            out.clear();
            out.seekp((std::streamoff)offset);
            out.write((const char*)data, (std::streamsize)size);
            return (bool)out;
        };
        sink.read = [&out](uint64_t offset, void* buffer, size_t size) {
            out.flush();
            out.clear();
            out.seekg((std::streamoff)offset);
            out.read((char*)buffer, (std::streamsize)size);
            return (bool)out;
        };

        Options options;
        options.build_stamp =
            (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count();
        options.verify = true;
        options.progress = [](const char* stage, size_t done, size_t total) {
            g_stage = stage;
            g_progress = total == 0 ? 1.0f : (float)done / (float)total;
        };
        options.log = [](const std::string& line) {
            spdlog::info("Texture bake: {}", line);
        };
        options.cancelled = []() { return g_bake_cancel.load(); };

        const auto t0 = std::chrono::steady_clock::now();
        Stats stats;
        ok = BakeTextures(source, options, &sink, &stats, &error);
        out.close();

        if (ok)
        {
            std::error_code ec;
            fs::remove(path, ec);
            fs::rename(temp, path, ec);

            if (ec)
            {
                ok = false;
                error = "cannot store the texture pack: " + ec.message();
            }
            else
            {
                spdlog::info(
                    "Texture bake: {} entries, {} meshes, {} images "
                    "({:.1f} MB), pack {:.1f} MB, {:.1f} s",
                    stats.files_rewritten, stats.slots, stats.images,
                    stats.image_bytes / 1e6, stats.pack_size / 1e6,
                    std::chrono::duration<double>(
                        std::chrono::steady_clock::now() - t0)
                        .count());
            }
        }
    }

    if (!ok)
    {
        std::error_code ec;
        out.close();
        fs::remove(temp, ec);
        SetError(error);
        spdlog::error("Texture bake failed: {}", error);
    }

    MikuPan_CloseDataFile(bd);
    g_bake_ok = ok;
    g_bake_finished = true;
}

void StartBake()
{
#ifdef __vita__
    /// PS Vita cannot bake (vita/stubs/bake_stub.cpp), and creating the bake
    /// thread aborts the app before the caller's fallback can run: fail now.
    SetError("the texture pack must be baked on PC");
    g_state = MIKUPAN_BAKE_FAILED;
    return;
#endif
    g_bake_finished = false;
    g_bake_cancel = false;
    g_progress = 0.0f;
    g_stage = "bake";
    g_state = MIKUPAN_BAKE_RUNNING;
    g_bake_thread = std::thread(BakeThread);
}

unsigned int CreateTexture(uint32_t id)
{
    Pack& pack = *g_pack;
    const TextureEntry& e = pack.directory[id];
    const uint32_t owner = e.owner;

#ifdef MIKUPAN_USE_GXM_BACKEND
    if (!g_textures[owner] && pack.prepared[owner])
    {
        g_textures[owner] = pack.prepared[owner];
        pack.prepared[owner] = 0;
    }
#endif
    if (g_textures[owner] == 0)
    {
        const size_t bytes = (size_t)e.width * e.height * 4;
        g_pixels.resize(bytes);

        if (!ReadAt(pack.pixel_file, e.offset, g_pixels.data(), bytes))
        {
            if (!g_reported_read)
            {
                spdlog::error("Cannot read texture {} from the texture pack",
                              id);
                g_reported_read = true;
            }

            return 0;
        }

        g_textures[owner] = MikuPan_GPUCreateTextureRGBA8(
            e.width, e.height, g_pixels.data(), e.width * 4, 1, 0);
    }

    g_textures[id] = g_textures[owner];
    return g_textures[id];
}

}// namespace

MIKUPAN_EXTERN_C {

int MikuPan_BakedTexture_Prepare(void)
{
    if (g_state == MIKUPAN_BAKE_READY)
    {
        return 1;
    }

    if (g_state == MIKUPAN_BAKE_FAILED
        || (g_state == MIKUPAN_BAKE_RUNNING && !g_bake_finished))
    {
        return 0;
    }

    const bool baked = g_state == MIKUPAN_BAKE_RUNNING;

    if (baked)
    {
        g_bake_thread.join();

        if (!g_bake_ok)
        {
            g_state = MIKUPAN_BAKE_FAILED;
            return 0;
        }
    }

    std::string why;
    g_pack = OpenPack(&why);

    if (g_pack != nullptr)
    {
        g_textures.assign(g_pack->header.texture_count, 0);
#ifdef MIKUPAN_USE_GXM_BACKEND
        g_pack->prepared.assign(g_textures.size(), 0);
#endif
        g_state = MIKUPAN_BAKE_READY;
        spdlog::info("Texture pack loaded: {} textures, {} 2D textures",
                     g_textures.size(), g_pack->tex2d.size());
        return 1;
    }

    if (baked)
    {
        SetError("the new texture pack does not load: " + why);
        g_state = MIKUPAN_BAKE_FAILED;
        return 0;
    }

    spdlog::info("Baking the textures ({})", why);
    StartBake();
    return 0;
}

MikuPan_BakeState MikuPan_BakedTexture_GetState(void)
{
    return (MikuPan_BakeState)g_state.load();
}

float MikuPan_BakedTexture_GetProgress(const char** stage)
{
    if (stage != nullptr)
    {
        *stage = g_stage.load();
    }

    return g_progress;
}

const char* MikuPan_BakedTexture_GetError(void)
{
    std::lock_guard<std::mutex> lock(g_error_mutex);
    static std::string copy;
    copy = g_error;
    return copy.c_str();
}

void MikuPan_BakedTexture_Retry(void)
{
    if (g_state == MIKUPAN_BAKE_FAILED)
    {
        SetError("");
        StartBake();
    }
}

int MikuPan_BakedTexture_ReadEntry(int file_no, unsigned int start_sector,
                                   unsigned int size, void* dst)
{
    Pack* pack = g_pack.get();

    if (pack == nullptr || file_no < 0
        || (size_t)file_no >= pack->entries.size())
    {
        return 0;
    }

    const EntryOverride& o = pack->entries[file_no];

    if (o.size == 0)
    {
        return 0;
    }

    const int64_t delta =
        ((int64_t)start_sector - pack->entry_sectors[file_no]) * kSectorSize;

    if (delta < 0 || (uint64_t)delta + size > o.size)
    {
        spdlog::warn("Archive entry {} read outside its baked copy", file_no);
        return 0;
    }

    std::lock_guard<std::mutex> lock(pack->entry_mutex);
    return ReadAt(pack->entry_file, o.offset + (uint64_t)delta, dst, size)
               ? 1
               : 0;
}

void MikuPan_BakedTexture_StampEntry(int file_no, unsigned int start_sector,
                                     unsigned int size, void* dst)
{
    const Pack* pack = g_pack.get();

    if (pack == nullptr || file_no < 0
        || (size_t)file_no >= pack->patch_ranges.size() || dst == nullptr)
    {
        return;
    }

    const PatchRange& r = pack->patch_ranges[file_no];
    const int64_t delta =
        ((int64_t)start_sector - pack->entry_sectors[file_no]) * kSectorSize;
    uint8_t* bytes = (uint8_t*)dst;

#ifdef BUILD_EU_VERSION
    if (delta == 0)
        JapaneseText::pack.ApplyMenuLabels(file_no, bytes, size);
#endif

    for (uint32_t k = 0; k < r.count; k++)
    {
        const PatchRecord& p = pack->patches[r.first + k];
        const int64_t at = (int64_t)p.offset - delta;

        /// Only over the bytes the bake saw: a loose file that replaces the
        /// entry keeps its own data.
        if (at >= 0 && at + 16 <= (int64_t)size
            && std::memcmp(bytes + at, p.before, 16) == 0)
        {
            std::memcpy(bytes + at, p.after, 16);
        }
    }
}

static inline uint32_t SelectedMeshTexture(uint32_t id, uint32_t info)
{
    if (id == kNoTexture || !g_pack) return kNoTexture;
    if (info & kInfoCostume) id += (uint32_t)g_player_costume;
    const uint32_t frames = info & kInfoFramesMask;
    if (frames > 1)
        id += (uint32_t)std::min(std::max(g_animation_frame, 0), (int)frames - 1);
    return id;
}

#ifdef MIKUPAN_VITA_MESH_REFRESH
int MikuPan_BakedTexture_CanBatchMesh(const void *slot)
{
    uint32_t w[4];
    std::memcpy(w, slot, sizeof(w));
    if (w[2] != kSlotMarker) return 0;
    if (w[0] == kNoTexture) return 1;
    if (w[1] & kInfoXbox) return MikuPan_XboxCostumeTexture(w[0]) != 0;
    const uint32_t id = SelectedMeshTexture(w[0], w[1]);
    return id < g_textures.size() && g_textures[id] != 0;
}
#endif

void MikuPan_BakedTexture_BindMesh(const void* slot)
{
    uint32_t w[4];
    std::memcpy(w, slot, sizeof(w));

    if (w[2] != kSlotMarker)
    {
        if (!g_reported_unbaked)
        {
            spdlog::error("A mesh with an unbaked texture slot was drawn");
            g_reported_unbaked = true;
        }

        return;
    }

    const uint32_t info = w[1];
    unsigned int texture = 0;

    if (info & kInfoXbox)
    {
        /// An Xbox costume's mesh: the id is one of its own images.
        texture = MikuPan_XboxCostumeTexture(w[0]);
    }
    else
    {
        const uint32_t id = SelectedMeshTexture(w[0], info);
        if (id >= g_textures.size())
        {
            return;
        }

        texture = g_textures[id] != 0 ? g_textures[id] : CreateTexture(id);
    }

    if (texture == 0)
    {
        return;
    }

#ifdef MIKUPAN_USE_GXM_BACKEND
    MikuPan_VitaGpuTouchTexture(texture);
#endif

    MikuPan_ActiveTextureCached(GL_TEXTURE0);
    MikuPan_BindTexture2DCached(texture);

    const int black_white =
        (info & kInfoPlayerClut) ? g_player_black_white : loadbw_flg;
    MikuPan_GPUSetBlackWhiteTexel((info & kInfoBlackWhite) != 0
                                  && black_white != 0);
}

int MikuPan_BakedTexture_IsList(const void* data)
{
    return data != nullptr && std::memcmp(data, kPackMagic, 4) == 0;
}

static void ApplyListState(const TextureListHeader &h)
{
    if (h.flags & kListFlagPlayer)
    {
        /// The costume's TIM2 files used to upload colour CLUTs.
        g_player_costume = (int)h.costume;
        g_player_black_white = 0;
    }
}

#ifdef MIKUPAN_USE_GXM_BACKEND
static std::atomic<unsigned> g_game_read_bytes{0};

void MikuPan_BakedTexture_SetGameReadBytes(unsigned bytes)
{
    g_game_read_bytes.store(bytes, std::memory_order_relaxed);
}

void MikuPan_BakedTexture_ResetPreload(void)
{
    if (g_pack) g_pack->preload = {};
}

void MikuPan_BakedTexture_DiscardUnused(void)
{
    if (!g_pack) return;
    for (auto &id : g_pack->prepared)
    {
        if (id) MikuPan_GPUReleaseTexture(id);
        id = 0;
    }
}

void MikuPan_BakedTexture_BeginTitle(void)
{
    MikuPan_BakedTexture_ResetPreload();
    MikuPan_BakedTexture_DiscardUnused();
    if (g_pack) g_pack->preload.title = true;
}

static bool PreloadHeader(const void *list, unsigned size, TextureListHeader &h)
{
    if (!g_pack || size < sizeof(h) || !MikuPan_BakedTexture_IsList(list))
        return false;
    std::memcpy(&h, list, sizeof(h));
    return h.build_stamp == g_pack->header.build_stamp &&
           h.count <= (size - sizeof(h)) / sizeof(uint32_t);
}

static void QueueImages(const void *list, unsigned count)
{
    auto &q = g_pack->preload;
    const auto *ids = static_cast<const uint8_t *>(list) + sizeof(TextureListHeader);
    for (unsigned i = 0; i < count && q.count < q.capacity; ++i)
    {
        uint32_t id;
        std::memcpy(&id, ids + i * sizeof(id), sizeof(id));
        if (id >= g_textures.size()) continue;
        const TextureEntry &e = g_pack->directory[id];
        const uint32_t owner = e.owner;
        if (g_textures[owner] || g_pack->prepared[owner] ||
            std::find(q.owners, q.owners + q.count, owner) != q.owners + q.count)
            continue;

        const auto &image = g_pack->directory[owner];
        const uint64_t bytes = uint64_t(e.width) * e.height * 4;
        if (!bytes || bytes > q.max_bytes || e.width != image.width || e.height != image.height)
            continue;
        q.owners[q.count++] = owner;
    }
}

void MikuPan_BakedTexture_QueueModel(const void *list, unsigned size, int title)
{
    TextureListHeader h;
    if (!g_pack || g_pack->preload.title != (title != 0) || g_pack->preload.stopped ||
        !PreloadHeader(list, size, h) || h.flags)
        return;
    QueueImages(list, h.count);
}

int MikuPan_BakedTexture_QueuePlayer(const void *list, int file_no)
{
    if (!g_pack || !g_pack->preload.title || file_no < 0 ||
        (size_t)file_no >= g_pack->entry_sizes.size())
        return 0;

    auto &q = g_pack->preload;
    const unsigned size = g_pack->entry_sizes[file_no];
    TextureListHeader h;
    if (q.player_count || q.stopped || size < 16 || !PreloadHeader(list, size - 16, h) ||
        (h.flags & ~kListFlagPlayer) || !h.count || h.count > q.player_capacity)
        return 0;

    // The following MPK overwrites this PK2. Save the original ids, including
    // aliases, and select the costume at exactly the normal call site.
    std::memcpy(q.player, static_cast<const uint8_t *>(list) + sizeof(h),
                h.count * sizeof(q.player[0]));
    for (unsigned i = 0; i < h.count; ++i)
        if (q.player[i] >= g_textures.size()) return 0;
    q.player_count = h.count;
    ApplyListState(h);
    QueueImages(list, h.count);
    return 1;
}

void MikuPan_BakedTexture_EndTitle(void)
{
    if (!g_pack || !g_pack->preload.title) return;

    // The player list replaces a real load. Publish all its aliases and
    // finish missing images synchronously even after a short read or skip.
    // Other models keep their regular first-use LoadList calls.
    auto &q = g_pack->preload;
    q.pixels.reset();
    for (unsigned i = 0; i < q.player_count; ++i)
    {
        const uint32_t id = q.player[i];
        if (!g_textures[id]) CreateTexture(id);
    }
    MikuPan_BakedTexture_ResetPreload();
}

// One bounded read OR one upload per frame of the mission title or READY.
// Never publish a partial texture or force reclamation during preloading.
void MikuPan_BakedTexture_StepPreload(void)
{
    if (!g_pack) return;
    auto &q = g_pack->preload;
    if (q.stopped || q.next == q.count) return;
    const uint32_t id = q.owners[q.next];
    unsigned &target = q.title ? g_pack->prepared[id] : g_textures[id];
    if (!g_textures[id] && !target)
    {
        const auto &e = g_pack->directory[id];
        const unsigned bytes = (unsigned)e.width * e.height * 4;
        if (q.filled < bytes)
        {
            // The archive and texture pack share a storage device. Leave
            // large game reads alone for at most part of the title. Never
            // defer READY or the upload of a slice already in memory.
            if (q.title && q.fast_read && q.deferred < q.max_deferrals &&
                g_game_read_bytes.load(std::memory_order_relaxed) >= q.large_read)
            {
                ++q.deferred;
                return;
            }

            if (q.allocated < bytes)
            {
                q.pixels.reset();
                q.pixels.reset(new (std::nothrow) uint8_t[bytes]);
                q.allocated = q.pixels ? bytes : 0;
            }
            const unsigned take = std::min(bytes - q.filled, q.title ? 65536u : 32768u);
            // Very slow storage needs every step. Keep the original schedule
            // until a full 64 KiB title slice has fit inside a single refresh.
            using Clock = std::chrono::steady_clock;
            const bool measure = q.title && !q.fast_read && take == 65536;
            const auto start = measure ? Clock::now() : Clock::time_point{};
            if (q.pixels && ReadAt(g_pack->pixel_file, e.offset + q.filled,
                                   q.pixels.get() + q.filled, take))
            {
                q.filled += take;
                if (measure && Clock::now() - start < std::chrono::milliseconds(16))
                    q.fast_read = true;
                return;
            }
        }
        else if (MikuPan_VitaGpuCanPreloadTexture(e.width, e.height))
        {
            target = MikuPan_GPUCreateTextureRGBA8(e.width, e.height, q.pixels.get(),
                                                   e.width * 4, 1, 0);
        }

        if (!target)
        {
            q.pixels.reset();
            q.stopped = true;
            if (!q.title) MikuPan_BakedTexture_ResetPreload();
            return;
        }
    }

    q.filled = 0;
    if (++q.next == q.count)
    {
        q.pixels.reset();
        q.next = q.count = q.allocated = 0;
    }
}
#endif

void MikuPan_BakedTexture_LoadList(const void* list)
{
    if (!MikuPan_BakedTexture_IsList(list) || g_pack == nullptr)
    {
        return;
    }

    TextureListHeader h;
    std::memcpy(&h, list, sizeof(h));

    if (h.build_stamp != g_pack->header.build_stamp)
    {
        if (!g_reported_stamp)
        {
            spdlog::error("A model was baked into a different texture pack; "
                          "delete {} to bake again",
                          PackFileName());
            g_reported_stamp = true;
        }

        return;
    }

    ApplyListState(h);

    const uint8_t* ids = (const uint8_t*)list + sizeof(h);

#ifdef MIKUPAN_USE_GXM_BACKEND
    // Mark already-resident entries in this list hot first so creating missing
    // textures later in the same list can never evict an earlier sibling.
    for (uint32_t i = 0; i < h.count; i++)
    {
        uint32_t id;
        std::memcpy(&id, ids + i * 4, 4);

        if (id < g_textures.size() && g_textures[id] != 0)
        {
            MikuPan_VitaGpuTouchTexture(g_textures[id]);
        }
    }
#endif

    for (uint32_t i = 0; i < h.count; i++)
    {
        uint32_t id;
        std::memcpy(&id, ids + i * 4, 4);

        if (id < g_textures.size() && g_textures[id] == 0)
        {
            CreateTexture(id);
        }
    }
}

void MikuPan_BakedTexture_SetAnimationFrame(int frame)
{
    g_animation_frame = frame;
}

void MikuPan_BakedTexture_SetPlayerBlackWhite(int black_white)
{
    g_player_black_white = black_white != 0;
}

void MikuPan_BakedTexture_Shutdown(void)
{
    if (g_bake_thread.joinable())
    {
        g_bake_cancel = true;
        g_bake_thread.join();
    }

    if (g_pack != nullptr)
    {
#ifdef MIKUPAN_USE_GXM_BACKEND
        MikuPan_BakedTexture_DiscardUnused();
#endif
        for (size_t id = 0; id < g_textures.size(); id++)
        {
            if (g_textures[id] != 0 && g_pack->directory[id].owner == id)
            {
                MikuPan_GPUReleaseTexture(g_textures[id]);
            }
        }
    }

    g_textures.clear();
    g_pack.reset();
    MikuPan_XboxCostumeShutdown();
    g_state = MIKUPAN_BAKE_IDLE;
}

#ifdef MIKUPAN_USE_GXM_BACKEND
size_t MikuPan_BakedTexture_DiscardPreparedForEviction(int force)
{
    if (!g_pack || (!force && g_pack->preload.title))
    {
        return 0;
    }

    size_t freed = 0;
    for (unsigned int& id : g_pack->prepared)
    {
        if (id == 0)
        {
            continue;
        }
        uint32_t last_frame = 0;
        size_t bytes = 0;
        int is_cdram = 0;
        if (MikuPan_VitaGpuGetTextureUsage(id, &last_frame, &bytes, &is_cdram))
        {
            freed += bytes;
        }
        MikuPan_GPUReleaseTexture(id);
        id = 0;
    }
    return freed;
}

void MikuPan_BakedTexture_CollectEvictable(
    void (*callback)(uint32_t owner, unsigned int gpu_id, void *userdata),
    void *userdata)
{
    if (!g_pack || !callback)
    {
        return;
    }

    const size_t count = g_textures.size();
    for (size_t id = 0; id < count; ++id)
    {
        if (g_textures[id] != 0 && g_pack->directory[id].owner == id)
        {
            callback((uint32_t)id, g_textures[id], userdata);
        }
    }
}

int MikuPan_BakedTexture_EvictOwner(uint32_t owner)
{
    if (!g_pack || owner >= g_textures.size()
        || g_pack->directory[owner].owner != owner || g_textures[owner] == 0)
    {
        return 0;
    }

    const unsigned int gpu_id = g_textures[owner];
    g_textures[owner] = 0;
    MikuPan_GPUReleaseTexture(gpu_id);
    return 1;
}

void MikuPan_BakedTexture_ClearEvictedAliases(void)
{
    if (!g_pack)
    {
        return;
    }

    const size_t count = g_textures.size();
    for (size_t id = 0; id < count; ++id)
    {
        if (g_textures[id] != 0
            && g_textures[g_pack->directory[id].owner] == 0)
        {
            g_textures[id] = 0;
        }
    }
}
#endif

}// MIKUPAN_EXTERN_C

namespace MikuPanBakedTexture2D
{

uint32_t Count()
{
    return g_pack != nullptr ? (uint32_t)g_pack->tex2d.size() : 0;
}

const Tex2DEntry* Entry(uint32_t id)
{
    return id < Count() ? &g_pack->tex2d[id] : nullptr;
}

const Tex2DDerived* Derived(uint32_t index)
{
    return g_pack != nullptr && index < g_pack->derived.size()
               ? &g_pack->derived[index]
               : nullptr;
}

bool ReadPixels(uint32_t id, std::vector<uint8_t>* out)
{
    const Tex2DEntry* e = Entry(id);

    if (e == nullptr || e->offset == 0)
    {
        return false;
    }

    out->resize((size_t)e->width * e->height * 4);

    if (!ReadAt(g_pack->pixel_file, e->offset, out->data(), out->size()))
    {
        if (!g_reported_read)
        {
            spdlog::error("Cannot read 2D texture {} from the texture pack",
                          id);
            g_reported_read = true;
        }

        return false;
    }

    return true;
}

}// namespace MikuPanBakedTexture2D

MIKUPAN_NAMESPACE_END
