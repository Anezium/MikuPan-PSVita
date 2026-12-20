#ifdef __vita__
#include "graphics/graph3d/sg_lightpool.h"
#endif
#include "vita_diag.h"
#include "vita_livearea.h"
#ifdef MIKUPAN_VITA_UPDATER
#include "../update/update.h"
#endif
#include "vita_autotest.h"
#include "power_cb.h"
#include "ffmpeg_probe.h"
#include "../gpu_gxm/boot_presenter.h"
#include "../gpu_null/mikupan_gpu_null.h"
#include "../../tests/ilp32/contract_tests.h"

#include "mikupan/host/engine_api.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <stdio.h>
#include <string.h>
#include <vector>

#ifdef __vita__
#include "mikupan/bake/mikupan_bake_format.h"
#include "mikupan/io/mikupan_disc_image.h"
#include "mikupan/io/mikupan_file.h"
#include "mikupan/io/mikupan_undub_data.h"
#include "mikupan/io/mikupan_vita_paths.h"
#include "mikupan/mikupan_config.h"
#include "mikupan/rendering/mikupan_baked_texture.h"
#include <cctype>
#include <filesystem>
#include <memory>
#include <psp2/io/devctl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>

/* Fixed 128 MiB newlib heap (tunable post-Spike 1) and 4 MiB main thread stack. */
unsigned int _newlib_heap_size_user = 128 * 1024 * 1024;
unsigned int sceUserMainThreadStackSize = 4 * 1024 * 1024;
/* Default stack for pthread_create without attributes (libpthread falls back
 * to 32 KiB). The only such threads are FFmpeg's MPEG-2 slice workers. */
unsigned int _pthread_stack_default_user = 128 * 1024;
#endif

static const MikuPanHost::Engine &GetCompiledEngine(void)
{
#if defined(MIKUPAN_SINGLE_REGION_EU)
    return MikuPanHost::GetEuEngine();
#else
    return MikuPanHost::GetUsEngine();
#endif
}

enum class BootDataProblem { None, MissingGame, WrongRegion, TexturePack };

struct BootRegion
{
    const char *code;
    const char *disc_id;
    const char *title;
    const char *disc_title;
    const char *pack;
    const char *undub_pack;
    int archive_entries;
    int message_entry;
};

static const BootRegion &GetBootRegion(MikuPanHost::Region region)
{
    // Archive counts and message entries come from fnameee.h and enums.h.
    static constexpr BootRegion eu = {"EU", "SLES-50821", "PROJECT ZERO", "Project Zero",
                                      "IMG_TEX_EU.BIN", "IMG_TEX_EU_UNDUB.BIN", 2169, 40};
    static constexpr BootRegion us = {"US", "SLUS-20388", "FATAL FRAME", "Fatal Frame",
                                      "IMG_TEX.BIN", "IMG_TEX_UNDUB.BIN", 1897, 20};
    return region == MikuPanHost::Region::EU ? eu : us;
}

struct BootMessage
{
    const char *lines[8];
    int count = 0;
    char details[2][57];

    BootMessage(BootDataProblem problem, const BootRegion &required, const BootRegion &found)
    {
        lines[count++] = required.title;
        lines[count++] = "";
        if (problem == BootDataProblem::WrongRegion)
        {
            snprintf(details[0], sizeof(details[0]), "Found %s data (%s).", found.code, found.disc_id);
            snprintf(details[1], sizeof(details[1]), "This build needs the %s disc (%s).",
                     required.code, required.disc_id);
            lines[count++] = details[0];
            lines[count++] = details[1];
        }
        else if (problem == BootDataProblem::TexturePack)
        {
            snprintf(details[0], sizeof(details[0]), "%s is missing or does not match", required.pack);
            lines[count++] = details[0];
            lines[count++] = "your game data.";
            lines[count++] = "Bake it on PC and copy it to ux0:data/MikuPan/";
            lines[count++] = "(see the README).";
        }
        else
        {
            snprintf(details[0], sizeof(details[0]), "%s disc (%s) to ux0:data/MikuPan/",
                     required.disc_title, required.disc_id);
            snprintf(details[1], sizeof(details[1]), "and add %s (see the README).", required.pack);
            lines[count++] = "Game data not found.";
            lines[count++] = "Copy IMG_HD.BIN and IMG_BD.BIN from your own";
            lines[count++] = details[0];
            lines[count++] = details[1];
        }
        lines[count++] = "";
        lines[count++] = "Press X or START to exit.";
    }
};

#ifdef __vita__
using BootStream = std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)>;

static BootStream OpenArchive(const char *name)
{
    return BootStream(static_cast<SDL_IOStream *>(MIKUPAN_NAMESPACE::MikuPan_OpenDataFile(name)),
                      SDL_CloseIO);
}

static bool ReadBootData(SDL_IOStream *file, int64_t offset, void *data, size_t size)
{
    return MIKUPAN_NAMESPACE::MikuPan_ReadOpenDataFile(file, offset, data, size);
}

struct BootArchiveEntry
{
    uint32_t sector;
    uint32_t size;

    uint64_t Offset() const { return uint64_t(sector) * 2048; }
};
static_assert(sizeof(BootArchiveEntry) == 8);

static bool HasOtherRegionData(const BootRegion &other)
{
    // A single-region engine rejects the other release in find_game_data().
    // Recognize it here for the error screen only, without selecting it.
    const auto index = OpenArchive("IMG_HD.BIN");
    const auto archive = OpenArchive("IMG_BD.BIN");
    const size_t index_size = other.archive_entries * sizeof(BootArchiveEntry);
    if (!index || !archive || SDL_GetIOSize(index.get()) != int64_t(index_size))
        return false;
    const int64_t archive_size = SDL_GetIOSize(archive.get());
    std::vector<BootArchiveEntry> entries(other.archive_entries);
    if (archive_size <= 0 || !ReadBootData(index.get(), 0, entries.data(), index_size))
        return false;
    for (const auto &entry : entries)
    {
        if (entry.Offset() + entry.size > uint64_t(archive_size))
            return false;
    }

    // As in CheckGameData, check the message bank to reject mismatched archives.
    const auto &message = entries[other.message_entry];
    uint32_t offsets[512 / sizeof(uint32_t)];
    uint32_t table_size;
    if (message.size < sizeof(table_size) ||
        !ReadBootData(archive.get(), message.Offset(), &table_size, sizeof(table_size)) ||
        table_size < 200 || table_size > sizeof(offsets) || table_size > message.size ||
        table_size % sizeof(uint32_t) != 0 ||
        !ReadBootData(archive.get(), message.Offset(), offsets, table_size))
        return false;
    return std::all_of(offsets, offsets + table_size / sizeof(uint32_t),
                       [&](uint32_t offset) { return offset >= table_size && offset <= message.size; });
}

static std::string FindBootPack(const char *name)
{
    // Preserve the loader's preference for the root pack over game/.
    std::error_code ec;
    std::string path = std::string(MIKUPAN_VITA_DATA_ROOT "/") + name;
    if (std::filesystem::is_regular_file(path, ec))
        return path;
    path = std::string(MIKUPAN_VITA_DATA_ROOT "/game/") + name;
    return std::filesystem::is_regular_file(path, ec) ? path : std::string();
}

static bool HasMatchingBaseTexturePack(const BootRegion &region, int entry_count)
{
    using namespace MIKUPAN_NAMESPACE::MikuPanBake;

    const std::string path = FindBootPack(region.pack);
    const BootStream pack(path.empty() ? nullptr : SDL_IOFromFile(path.c_str(), "rb"), SDL_CloseIO);
    const int64_t pack_size = pack ? SDL_GetIOSize(pack.get()) : -1;
    PackHeader header{};
    if (pack_size < int64_t(sizeof(header)) ||
        !ReadBootData(pack.get(), 0, &header, sizeof(header)) ||
        memcmp(header.magic, kPackMagic, sizeof(kPackMagic)) != 0 ||
        header.version != kPackVersion || header.pack_size != uint64_t(pack_size))
        return false;

    const auto fits = [pack_size](uint64_t offset, uint64_t size) {
        return offset <= uint64_t(pack_size) && size <= uint64_t(pack_size) - offset;
    };
    const auto index = OpenArchive("IMG_HD.BIN");
    const auto archive = OpenArchive("IMG_BD.BIN");
    const size_t index_size = entry_count * sizeof(BootArchiveEntry);
    if (!index || !archive || SDL_GetIOSize(index.get()) != int64_t(index_size) ||
        SDL_GetIOSize(archive.get()) != int64_t(header.source_bd_size) ||
        header.entry_count != uint32_t(entry_count) || header.source_hd_size != index_size ||
        !fits(header.source_hd_offset, index_size))
        return false;

    // Compare archive identity before engine.init, without starting the
    // disabled Vita baker. The per-entry probes are left to the engine's own
    // check: they cost about a thousand card reads and only catch an archive
    // with the same index and size as the one the pack was baked from.
    std::vector<BootArchiveEntry> entries(entry_count);
    std::vector<BootArchiveEntry> baked_entries(entry_count);
    return ReadBootData(index.get(), 0, entries.data(), index_size) &&
           ReadBootData(pack.get(), header.source_hd_offset, baked_entries.data(), index_size) &&
           memcmp(entries.data(), baked_entries.data(), index_size) == 0;
}

// Recognizes only undub/ or jp/, with extracted archives or .iso images.
static bool HasVitaJapaneseDisc()
{
    namespace fs = std::filesystem;
    using namespace MIKUPAN_NAMESPACE;
    const auto extension_lower = [](const fs::path &path) {
        std::string extension = path.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char ch) { return std::tolower(ch); });
        return extension;
    };
    const fs::path configured = fs::path(mikupan_configuration.undub_disc_path).lexically_normal();
    const auto reject = [&](const char *reason) {
        if (!configured.empty())
            MikuPan_DiagLog("Vita undub disc path rejected: %s (%s)", configured.c_str(), reason);
        return false;
    };
    for (const fs::path folder : {fs::path(MIKUPAN_VITA_DATA_ROOT "/undub"),
                                  fs::path(MIKUPAN_VITA_DATA_ROOT "/jp")})
    {
        std::error_code ec;
        const auto hd_path = folder / "IMG_HD.BIN";
        const auto bd_path = folder / "IMG_BD.BIN";
        bool extracted = fs::is_regular_file(hd_path, ec) && fs::is_regular_file(bd_path, ec);
        std::string chosen;
        if (!configured.empty())
        {
            if (configured.parent_path() != folder)
                continue;
            const auto extension = extension_lower(configured);
            if (extension == ".iso" && fs::is_regular_file(configured, ec))
            {
                chosen = configured.string();
                extracted = false;
            }
            else if (extension != ".bin" || !extracted)
            {
                if (extension == ".iso")
                    return reject("ISO is not a readable regular file");
                if (extension == ".bin")
                    return reject("expected extracted IMG_HD.BIN and IMG_BD.BIN");
                return reject("expected an ISO image or extracted BIN archives");
            }
        }
        else if (!extracted)
        {
            for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
            {
                if (extension_lower(it->path()) == ".iso" && it->is_regular_file(ec))
                {
                    std::string name = it->path().string();
                    if (chosen.empty() || name < chosen)
                        chosen = std::move(name);
                }
            }
            if (chosen.empty())
                continue;
        }
        std::string problem;
        const auto disc = extracted ? nullptr : MikuPan_DiscImageIndex(chosen.c_str(), &problem);
        const auto open = [&](const fs::path &path) -> BootStream {
            return BootStream(extracted ? SDL_IOFromFile(path.c_str(), "rb")
                          : disc ? MikuPan_DiscIndexOpenFile(*disc, path.filename().string())
                                 : nullptr, SDL_CloseIO);
        };
        const auto hd = open(hd_path);
        const auto bd = open(bd_path);
        const int64_t bd_size = bd ? SDL_GetIOSize(bd.get()) : -1;
        BootArchiveEntry entries[MIKUPAN_UNDUB_JP_FILE_COUNT];
        // Match the disc identity and archive bounds used by the undub loader.
        // An arbitrary ISO or a stale pack alone is not enough.
        const bool valid = hd && bd_size > 0 && bd_size % 2048 == 0 &&
                           SDL_GetIOSize(hd.get()) == int64_t(sizeof(entries)) &&
                           ReadBootData(hd.get(), 0, entries, sizeof(entries)) &&
                           std::all_of(std::begin(mikupan_undub_files), std::end(mikupan_undub_files),
                                       [&](const auto &file) {
                                           const auto &entry = entries[file.jp_file_no];
                                           return entry.size > 0 && entry.Offset() + entry.size <= uint64_t(bd_size);
                                       });
        return valid || reject(problem.empty() ? "missing or invalid Japanese disc archives" : problem.c_str());
    }
    return reject("path must be directly inside undub/ or jp/");
}

static bool HasMatchingTexturePack(const BootRegion &region, int entry_count)
{
    return HasMatchingBaseTexturePack(region, entry_count) ||
           (MIKUPAN_NAMESPACE::mikupan_configuration.undub_enabled &&
            !FindBootPack(region.undub_pack).empty() && HasVitaJapaneseDisc());
}
#endif

/* Host callbacks required by engine_api.h (no runtime region switching on Vita). */
namespace MikuPanHost
{
static SDL_Window *g_kept_window = nullptr;

void RequestRegion(Region region)
{
    MikuPan_DiagLog("RequestRegion(%d) ignored in single-region build", (int)region);
}

bool KeepWindow(SDL_Window *window)
{
    (void)window;
    return false;
}

    SDL_Window *TakeWindow()
    {
        SDL_Window *w = g_kept_window;
        g_kept_window = nullptr;
        return w;
    }
} // namespace MikuPanHost

static void LogTimingSummary(const char *label, const std::vector<uint32_t> &samples, size_t start_idx)
{
    if (samples.size() <= start_idx)
        return;
    std::vector<uint32_t> v(samples.begin() + (ptrdiff_t)start_idx, samples.end());
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    uint64_t sum = 0;
    for (uint32_t x : v)
        sum += x;
    const uint32_t p50 = v[(n * 50) / 100];
    const uint32_t p95 = v[(n * 95) / 100];
    const uint32_t p99 = v[(n * 99) / 100];
    MikuPan_DiagLog("timing[%s] n=%lu min=%u avg=%lu p50=%u p95=%u p99=%u max=%u us",
                    label, (unsigned long)n,
                    (unsigned)v.front(), (unsigned long)(sum / n),
                    (unsigned)p50, (unsigned)p95, (unsigned)p99, (unsigned)v.back());
}

static void ProbeStorageAndCardSpeed(int run_read_benchmark)
{
#ifdef __vita__
    SceIoDevInfo devinfo;
    memset(&devinfo, 0, sizeof(devinfo));
    int drc = sceIoDevctl("ux0:", 0x3001, NULL, 0, &devinfo, sizeof(devinfo));
    if (drc == 0)
    {
        double free_gib = (double)devinfo.free_size / (1024.0 * 1024.0 * 1024.0);
        double max_gib = (double)devinfo.max_size / (1024.0 * 1024.0 * 1024.0);
        MikuPan_DiagLog("ux0: free=%.2f GiB / total=%.2f GiB (cluster=%u)",
                        free_gib, max_gib, (unsigned)devinfo.cluster_size);
    }
    if (!run_read_benchmark)
        return;

    /* Measure sequential card read throughput & > 2 GiB seek if an archive/ISO exists. */
    const char *candidates[] = {
        "ux0:data/MikuPan/game/Fatal Frame (USA).iso",
        "ux0:data/MikuPan/IMG_BD.BIN",
        "ux0:data/MikuPan/game/IMG_BD.BIN",
        "ux0:data/MikuPan/IMG_TEX.BIN",
        "ux0:data/MikuPan/IMG_TEX_EU.BIN",
        "ux0:data/MikuPan/game/IMG_TEX.BIN",
        "ux0:data/MikuPan/game/IMG_TEX_EU.BIN",
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i)
    {
        SDL_IOStream *io = SDL_IOFromFile(candidates[i], "rb");
        if (!io)
            continue;
        Sint64 sz = SDL_GetIOSize(io);
        std::vector<unsigned char> buf(256 * 1024);
        const uint64_t t0 = SDL_GetPerformanceCounter();
        const uint64_t freq = SDL_GetPerformanceFrequency();
        size_t total = 0;
        const size_t target = 16 * 1024 * 1024;
        while (total < target)
        {
            size_t got = SDL_ReadIO(io, buf.data(), buf.size());
            if (got == 0)
                break;
            total += got;
        }
        const uint64_t dt_us = (freq > 0) ? ((SDL_GetPerformanceCounter() - t0) * 1000000ULL) / freq : 1;
        double mbps = dt_us > 0 ? ((double)total / (1024.0 * 1024.0)) / ((double)dt_us / 1000000.0) : 0.0;
        int high_seek_ok = -1;
        if (sz > (Sint64)0x80010000LL)
        {
            unsigned char probe[64] = {};
            if (SDL_SeekIO(io, (Sint64)0x80010000LL, SDL_IO_SEEK_SET) == (Sint64)0x80010000LL &&
                SDL_ReadIO(io, probe, sizeof(probe)) == sizeof(probe))
            {
                high_seek_ok = 1;
            }
            else
            {
                high_seek_ok = 0;
            }
        }
        MikuPan_DiagLog("card_probe path=%s size=%lld read=%lu B in %llu us (%.2f MiB/s) high_seek_2g=%d",
                        candidates[i], (long long)sz, (unsigned long)total,
                        (unsigned long long)dt_us, mbps, high_seek_ok);
        SDL_CloseIO(io);
        break;
    }
#endif
}

#ifdef __vita__
template <size_t N>
static void SetVitaStartupPath(char (&path)[N], const char *fallback)
{
    const std::string resolved = MikuPan_VitaDataPath(path);
    if (resolved.empty() || resolved.size() >= N)
    {
        MikuPan_DiagLog("Ignoring startup path outside the Vita data folder or too long: %s", path);
        SDL_strlcpy(path, fallback, N);
    }
    else
        SDL_strlcpy(path, resolved.c_str(), N);
}
#endif

#ifdef MIKUPAN_USE_GXM_BACKEND
extern "C" void MikuPan_GxmConsumePerfDetail(char *out, size_t out_sz, int frames);
extern "C" void MikuPan_GxmLogHeaps(const char *tag);
extern "C" unsigned int MikuPan_GxmTakeLateFlips(void);
extern "C" void MikuPan_GxmStartTraceGpu(int scene_markers);
#endif
extern "C" void MikuPan_VitaSectionStatsConsume(char *out, size_t out_sz, int frames);

static uint64_t g_win_verts_prev = 0;
static uint64_t g_win_copies_prev = 0;

#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
static constexpr char kTracePath[] = "ux0:data/MikuPan/logs/frametrace.bin";
static constexpr char kTraceExitPath[] = "ux0:data/MikuPan/logs/frametrace-exit.bin";
#endif

int main(int argc, char **argv)
{
#ifdef __vita__
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
#endif

    MikuPan_DiagInit();
    MikuPan_DiagMarker("main_entry");
    VitaLiveArea::Refresh();

    MikuPan_StartupConfig cfg;
    MikuPan_DiagLoadStartupConfig(&cfg, argc, argv);
#ifdef __vita__
    SetVitaStartupPath(cfg.data_dir, MIKUPAN_VITA_DATA_ROOT);
    SetVitaStartupPath(cfg.census_path, MIKUPAN_VITA_DATA_ROOT "/logs/census.csv");
#endif
    MikuPan_DiagMarker("startup");

    /* Inert unless ux0:data/MikuPan/autotest.cfg exists. */
    MikuPan_AutotestInit();

    MikuPan_PowerInit();
    MikuPan_DiagMarker("io_wrap");

    MikuPan_DiagMarker("mem");
    MikuPan_DiagLogMemoryAndClocks("boot");

    if (cfg.run_ilp32_tests)
    {
        MikuPan_DiagMarker("ilp32_tests");
        if (!MikuPan_RunIlp32ContractTests())
        {
            MikuPan_DiagLog("FATAL: ILP32 contract tests failed");
            MikuPan_PowerShutdown();
            MikuPan_DiagShutdown();
            return 2;
        }
    }

    if (cfg.run_ffmpeg_probe)
    {
        if (!MikuPan_RunFfmpegProbe())
        {
            MikuPan_DiagLog("FATAL: FFmpeg MPEG-2 probe failed");
            MikuPan_PowerShutdown();
            MikuPan_DiagShutdown();
            return 3;
        }
    }

    MikuPan_DiagMarker("sdl_init");
    SDL_InitFlags sdl_flags = SDL_INIT_GAMEPAD | SDL_INIT_SENSOR;
#ifdef __vita__
    sdl_flags |= SDL_INIT_VIDEO;
#endif
#ifdef MIKUPAN_USE_GXM_BACKEND
    sdl_flags |= SDL_INIT_AUDIO;
#else
    if (cfg.enable_audio)
        sdl_flags |= SDL_INIT_AUDIO;
#endif

    if (!SDL_Init(sdl_flags))
    {
        MikuPan_DiagLog("SDL_Init(0x%x) failed: %s", (unsigned)sdl_flags, SDL_GetError());
    }
    else
    {
        MikuPan_DiagLog("SDL_Init OK (was_init=0x%x)", (unsigned)SDL_WasInit(0));
    }

    SDL_Window *window = nullptr;
#ifdef __vita__
    window = SDL_CreateWindow("Fatal Frame Vita", 960, 544, 0);
    MikuPan_DiagLog("SDL_CreateWindow -> %p", (void *)window);
#endif

    MikuPan_DiagMarker("fs_probe");
    ProbeStorageAndCardSpeed(cfg.run_storage_probe);
    const MikuPanHost::Engine &engine = GetCompiledEngine();
    MikuPan_DiagLog("Compiled engine: region=%s file_count=%d message_file=%d base_dir=%s",
                    engine.region == MikuPanHost::Region::EU ? "EU" : "US",
                    engine.file_count(), engine.message_file, engine.base_directory());

    MikuPanHost::Region found_region = engine.region;
    bool has_data = engine.find_game_data(&found_region);
#ifdef __vita__
    if (!has_data)
    {
        const auto other = engine.region == MikuPanHost::Region::EU ? MikuPanHost::Region::US
                                                                    : MikuPanHost::Region::EU;
        if (HasOtherRegionData(GetBootRegion(other)))
        {
            has_data = true;
            found_region = other;
        }
    }
#endif
    const BootRegion &required = GetBootRegion(engine.region);
    const BootRegion &found = GetBootRegion(found_region);
    MikuPan_DiagLog("find_game_data -> %d (region=%s)",
                    has_data ? 1 : 0, found.code);

    BootDataProblem boot_problem = !has_data ? BootDataProblem::MissingGame
        : found_region != engine.region ? BootDataProblem::WrongRegion : BootDataProblem::None;
    bool late_texture_failure = false;
#ifdef __vita__
    if (boot_problem == BootDataProblem::None)
    {
        MikuPan_DiagMarker("texture_pack_preflight");
        if (!HasMatchingTexturePack(required, engine.file_count()))
            boot_problem = BootDataProblem::TexturePack;
    }
#endif

    int presenter_ok = 0;
    if (cfg.use_gxm_presenter
#ifdef MIKUPAN_USE_GXM_BACKEND
        && boot_problem != BootDataProblem::None
#endif
    )
    {
        MikuPan_DiagMarker("gpu_init");
        presenter_ok = MikuPan_BootPresenterInit();
        MikuPan_DiagLog("BootPresenterInit -> %d", presenter_ok);
    }

    if (boot_problem == BootDataProblem::None)
    {
        MikuPan_DiagMarker("engine_start");
        /* Hand off the existing Vita window so SDL_AppInit reuses it. */
        if (window)
        {
            MikuPanHost::g_kept_window = window;
            window = nullptr;
        }
        void *state = nullptr;
        SDL_AppResult rc = engine.init(&state, argc, argv);
        MikuPan_DiagLog("engine.init -> %d", (int)rc);
        MikuPan_DiagLogMemoryAndClocks("after_engine_init");
        if (rc == SDL_APP_CONTINUE)
        {
            MikuPan_DiagMarker("first_tick");
            std::vector<uint32_t> work_us;
            std::vector<uint32_t> wall_us;
#ifdef MIKUPAN_USE_GXM_BACKEND
            const bool run_forever = (cfg.max_frames <= 0);
            const int sample_capacity = run_forever ? 7200 : std::min(cfg.max_frames, 7200);
#else
            const bool run_forever = false;
            const int sample_capacity = std::clamp(cfg.max_frames, 1, 7200);
#endif
            work_us.reserve(sample_capacity);
            wall_us.reserve(sample_capacity);
            const uint64_t perf_freq = SDL_GetPerformanceFrequency();
#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
            const bool trace_enabled = cfg.frame_trace || MikuPan_AutotestWantsTrace();
            const bool trace_ok = trace_enabled && MikuPan_TraceInit(perf_freq, cfg.gpu_scene_markers);
            if (trace_ok)
                MikuPan_GxmStartTraceGpu(cfg.gpu_scene_markers);
            else if (trace_enabled)
                MikuPan_DiagLog("frametrace allocation failed");
            else if (cfg.gpu_scene_markers)
                MikuPan_DiagLog("gpu_scene_markers inactive without frame tracing");
#endif
            MikuPan_DiagStartDeferred();
#ifdef MIKUPAN_VITA_UPDATER
            VitaUpdate::start();
#endif
            uint32_t seen_resume_epoch = MikuPan_PowerGetResumeEpoch();
            uint64_t win_start_ticks = SDL_GetPerformanceCounter();
            uint64_t win_work_us = 0;
            uint64_t win_draws_prev = 0;
            MikuPan_NullGpuStats win_stats_prev = {};
            int win_frames = 0;
#ifdef __vita__
            bool saw_bake_failure = false;
#endif

            for (int f = 0; run_forever || f < cfg.max_frames; ++f)
            {
                if (f == 0)
                    MikuPan_DiagMarker("frame");
#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
                if (trace_ok)
                    MikuPan_TraceBegin((uint32_t)f, SDL_GetPerformanceCounter());
#endif
                if (f != 0 && cfg.perf_log_period > 0 && (f % cfg.perf_log_period) == 0)
                {
                    const uint64_t now = SDL_GetPerformanceCounter();
                    if (MikuPan_TraceFrame *trace = MikuPan_TraceCurrent())
                        trace->flags |= MIKUPAN_TRACE_PERF_LOG;
                    const double dt_s = (perf_freq > 0 && now > win_start_ticks)
                                            ? (double)(now - win_start_ticks) / (double)perf_freq
                                            : 1.0;
                    const MikuPan_NullGpuStats *st = MikuPan_NullGpuGetStats();
                    const uint64_t tot_draws = st->draw_arrays_calls + st->draw_elements_calls;
                    const double fps = win_frames > 0 ? (double)win_frames / dt_s : 0.0;
                    const double avg_work_ms = win_frames > 0 ? ((double)win_work_us / (double)win_frames) / 1000.0 : 0.0;
                    const double draws_pf = win_frames > 0 ? (double)(tot_draws - win_draws_prev) / (double)win_frames : 0.0;
                    const double verts_pf = win_frames > 0 ? (double)(st->total_vertices - g_win_verts_prev) / (double)win_frames : 0.0;
                    const double copies_pf = win_frames > 0 ? (double)(st->copy_tex_calls - g_win_copies_prev) / (double)win_frames : 0.0;
                    const double ticks_pf = win_frames > 0 ? (double)(st->game_ticks - win_stats_prev.game_ticks) / win_frames : 0.0;
                    const uint64_t skipped = st->skipped_ticks - win_stats_prev.skipped_ticks;
                    const double tick1_ms = perf_freq > 0 && skipped > 0
                        ? 1000.0 * (double)(st->tick1_counter - win_stats_prev.tick1_counter) / perf_freq / skipped
                        : 0.0;
                    unsigned int late_flips = 0;
#ifdef MIKUPAN_USE_GXM_BACKEND
                    late_flips = MikuPan_GxmTakeLateFlips();
#endif
                    char frame_rate_detail[160];
                    snprintf(frame_rate_detail, sizeof(frame_rate_detail),
                             "ticks=%.2f tick1=%.2fms skipcap=%llu skipoff=%llu fs_backoff=%llu fs_late=%u",
                             ticks_pf, tick1_ms,
                             (unsigned long long)(st->skip_captures - win_stats_prev.skip_captures),
                             (unsigned long long)(st->skip_offscreen - win_stats_prev.skip_offscreen),
                             (unsigned long long)(st->full_speed_backoff_flips - win_stats_prev.full_speed_backoff_flips),
                             late_flips);
#ifdef MIKUPAN_USE_GXM_BACKEND
                    char detail[512] = "";
                    char sect[640] = "";
                    MikuPan_GxmConsumePerfDetail(detail, sizeof(detail), win_frames);
                    MikuPan_VitaSectionStatsConsume(sect, sizeof(sect), win_frames);
                    MikuPan_DiagLogDeferred("perf frame=%d fps=%.1f work_avg=%.2f ms draws/f=%.1f verts/f=%.0f copies/f=%.1f | %s %s",
                                    f, fps, avg_work_ms, draws_pf, verts_pf, copies_pf, detail, frame_rate_detail);
                    if (sect[0] != '\0')
                    {
                        MikuPan_DiagLogDeferred("%s", sect);
                    }
                    MikuPan_GxmLogHeaps("perf");
#else
                    MikuPan_DiagLogDeferred("perf frame=%d fps=%.1f work_avg=%.2f ms draws/f=%.1f %s",
                                    f, fps, avg_work_ms, draws_pf, frame_rate_detail);
#endif
                    g_win_verts_prev = st->total_vertices;
                    g_win_copies_prev = st->copy_tex_calls;
                    char mk[32];
                    snprintf(mk, sizeof(mk), "frame_%d", f);
                    MikuPan_DiagMarkerDeferred(mk);
                    MikuPan_TraceDiagnostics(now, SDL_GetPerformanceCounter());
                    win_start_ticks = now;
                    win_work_us = 0;
                    win_draws_prev = tot_draws;
                    win_stats_prev = *st;
                    win_frames = 0;
                }

                uint32_t cur_epoch = MikuPan_PowerGetResumeEpoch();
                if (cur_epoch != seen_resume_epoch)
                {
                    seen_resume_epoch = cur_epoch;
                    MikuPan_DiagLog("engine_resume_observed epoch=%u frame=%d",
                                    (unsigned)cur_epoch, f);
                }

                const uint64_t t0 = SDL_GetPerformanceCounter();
                SDL_Event ev;
                while (SDL_PollEvent(&ev))
                {
                    rc = engine.event(state, &ev);
                    if (rc != SDL_APP_CONTINUE)
                        break;
                }
                if (rc != SDL_APP_CONTINUE)
                    break;
                rc = engine.iterate(state);
#ifdef MIKUPAN_VITA_UPDATER
                if (rc == SDL_APP_CONTINUE)
                    VitaUpdate::poll();
#endif
                MikuPan_AutotestFrame();
                const uint64_t t1 = SDL_GetPerformanceCounter();

                uint32_t dt_wall = (perf_freq > 0 && t1 >= t0)
                                       ? (uint32_t)(((t1 - t0) * 1000000ULL) / perf_freq)
                                       : 0U;
                uint32_t dt_work = (uint32_t)MikuPan_NullGpuGetStats()->last_frame_work_us;
                win_work_us += dt_work;
                ++win_frames;
                if (work_us.size() < 7200)
                {
                    wall_us.push_back(dt_wall);
                    work_us.push_back(dt_work);
                }

                if (presenter_ok)
                {
                    MikuPan_BootPresenterFlip(f);
                    if (f == 0)
                        MikuPan_DiagMarker("swap");
                }
                else if (f == 0)
                {
                    MikuPan_DiagMarker("swap");
                }
                MikuPan_DiagPublishDeferred();
                if (f % 60 == 0)
                    MikuPan_DiagHeartbeat();
#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
                // Check at a frame boundary, outside the measured work/wall
                // window. Steady frames never write the trace to storage.
                const bool trace_done = MikuPan_AutotestTakeTraceDone() != 0;
                const bool dump_flag = trace_ok && MikuPan_TraceDumpRequested();
                if (trace_done || dump_flag)
                {
                    const bool dumped = trace_ok && MikuPan_TraceDump(kTracePath);
                    if (dump_flag)
                        MikuPan_TraceFinishDumpRequest(dumped);
                    if (trace_done)
                        MikuPan_DiagLog("[AUTOTEST] done frame=%d trace=%d", f, dumped ? 1 : 0);
                    else if (!dumped)
                        MikuPan_DiagLog("frametrace on-demand dump failed");
                }
#endif
#ifdef __vita__
                // FAILED can only be reached before game initialization.
                // Give the engine's undub-to-base fallback another iteration.
                const bool bake_failed = MIKUPAN_NAMESPACE::MikuPan_BakedTexture_GetState() ==
                                         MIKUPAN_NAMESPACE::MIKUPAN_BAKE_FAILED;
                if (bake_failed && saw_bake_failure)
                {
                    late_texture_failure = true;
                    boot_problem = BootDataProblem::TexturePack;
                    break;
                }
                saw_bake_failure = bake_failed;
#endif
                if (rc != SDL_APP_CONTINUE)
                    break;
            }
#ifdef MIKUPAN_VITA_UPDATER
            VitaUpdate::shutdown();
#endif
            MikuPan_DiagStopDeferred();
            LogTimingSummary("work_all", work_us, 0);
            LogTimingSummary("wall_all", wall_us, 0);
            if (work_us.size() > 240)
            {
                LogTimingSummary("work_3d_steady", work_us, 240);
                LogTimingSummary("wall_3d_steady", wall_us, 240);
            }
            MikuPan_DiagLogMemoryAndClocks("after_engine_run");
            engine.quit(state, late_texture_failure ? SDL_APP_SUCCESS : rc);
#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
            // The engine's existing shutdown drains the last display entries
            // and joins the GPU observer before the final trace read.
            if (trace_ok && !MikuPan_TraceDump(kTraceExitPath))
                MikuPan_DiagLog("frametrace exit dump failed");
            MikuPan_TraceShutdown();
#endif
        }
    }

    if (late_texture_failure && !presenter_ok)
    {
        MikuPan_DiagMarker("gpu_init");
        presenter_ok = MikuPan_BootPresenterInit();
        MikuPan_DiagLog("BootPresenterInit -> %d", presenter_ok);
    }
    if (boot_problem != BootDataProblem::None)
    {
        const BootMessage message(boot_problem, required, found);
        for (int i = 0; i < message.count; ++i)
        {
            if (message.lines[i][0] != '\0')
                MikuPan_DiagLog("%s", message.lines[i]);
        }
        if (presenter_ok)
        {
            MikuPan_DiagSetWatchdogArmed(0);
            SDL_Gamepad *pad = nullptr;
            int pad_count = 0;
            SDL_JoystickID *pad_ids = SDL_GetGamepads(&pad_count);
            if (pad_ids && pad_count > 0)
            {
                pad = SDL_OpenGamepad(pad_ids[0]);
                MikuPan_DiagLog("SDL_OpenGamepad(%u) -> %p (%s)",
                                (unsigned)pad_ids[0], (void *)pad,
                                pad ? SDL_GetGamepadName(pad) : SDL_GetError());
            }
            if (pad_ids)
                SDL_free(pad_ids);

            uint32_t seen_resume_epoch = MikuPan_PowerGetResumeEpoch();
            SDL_IOStream *resume_probe_io = nullptr;
            unsigned char probe_before[16] = {};
            size_t probe_len = 0;
#ifdef __vita__
            resume_probe_io = SDL_IOFromFile("ux0:data/MikuPan/config/startup.txt", "rb");
            if (resume_probe_io)
            {
                probe_len = SDL_ReadIO(resume_probe_io, probe_before, sizeof(probe_before));
            }
#endif
            int f = 0;
            bool redraw = true;
            for (;;)
            {
                uint32_t cur_epoch = MikuPan_PowerGetResumeEpoch();
                if (cur_epoch != seen_resume_epoch)
                {
                    seen_resume_epoch = cur_epoch;
                    int probe_ok = -1;
                    if (resume_probe_io && probe_len > 0)
                    {
                        unsigned char probe_after[16] = {};
                        Sint64 seek_rc = SDL_SeekIO(resume_probe_io, 0, SDL_IO_SEEK_SET);
                        size_t got = (seek_rc == 0)
                                         ? SDL_ReadIO(resume_probe_io, probe_after, probe_len)
                                         : 0;
                        probe_ok = (got == probe_len && memcmp(probe_before, probe_after, probe_len) == 0) ? 1 : 0;
                    }
                    MikuPan_DiagLog("power_resume_observed epoch=%u flip=%d io_reopen_probe=%d",
                                    (unsigned)cur_epoch, f, probe_ok);
                    MikuPan_DiagSetWatchdogArmed(0);
                    redraw = true;
                }

                // The display keeps scanning out the message while we wait for input.
                if (redraw && !MikuPan_PowerIsSuspended())
                {
                    if (!MikuPan_BootPresenterShowMessage(message.lines, message.count, f))
                        break;
                    if (f++ == 0)
                        MikuPan_DiagMarker("swap");
                    redraw = false;
                }

                SDL_Event ev;
                if (!SDL_WaitEventTimeout(&ev, 16))
                    continue;
                if (ev.type == SDL_EVENT_GAMEPAD_ADDED && !pad)
                {
                    pad = SDL_OpenGamepad(ev.gdevice.which);
                    MikuPan_DiagLog("SDL_OpenGamepad(added %u) -> %p",
                                    (unsigned)ev.gdevice.which, (void *)pad);
                }
                else if (ev.type == SDL_EVENT_GAMEPAD_REMOVED && pad &&
                         ev.gdevice.which == SDL_GetGamepadID(pad))
                {
                    SDL_CloseGamepad(pad);
                    pad = nullptr;
                }
                else if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
                         (ev.gbutton.button == SDL_GAMEPAD_BUTTON_START ||
                          ev.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH))
                {
                    MikuPan_DiagLog("pad_exit_%s flip=%d",
                                    ev.gbutton.button == SDL_GAMEPAD_BUTTON_START ? "start" : "cross", f);
                    break;
                }
            }
            if (pad)
                SDL_CloseGamepad(pad);
            if (resume_probe_io)
                SDL_CloseIO(resume_probe_io);
            MikuPan_DiagSetWatchdogArmed(1);
        }
    }

    if (cfg.enable_census)
    {
        MikuPan_NullGpuWriteCensusCsv(cfg.census_path);
        const MikuPan_NullGpuStats *st = MikuPan_NullGpuGetStats();
        MikuPan_DiagLog("census frames=%llu draws=%llu+%llu verts=%llu readbacks=%llu depthq=%llu",
                        (unsigned long long)st->frames,
                        (unsigned long long)st->draw_arrays_calls,
                        (unsigned long long)st->draw_elements_calls,
                        (unsigned long long)st->total_vertices,
                        (unsigned long long)st->read_rgba8_calls,
                        (unsigned long long)st->depth_query_calls);
    }

    if (presenter_ok)
        MikuPan_BootPresenterShutdown();
    if (window)
        SDL_DestroyWindow(window);
    SDL_Quit();

#ifdef __vita__
    MikuPanLightPool::Stop();
#endif
    MikuPan_DiagMarker("exit");
    MikuPan_PowerShutdown();
    MikuPan_DiagShutdown();
#ifdef __vita__
    sceKernelExitProcess(0);
#endif
    return 0;
}
