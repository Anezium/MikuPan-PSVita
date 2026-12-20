#include "vita_livearea.h"
#include "vita_diag.h"
#include "mikupan/io/mikupan_vita_paths.h"
#include "mikupan/rendering/mikupan_font_identity.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/sysmodule.h>
#include <psp2/types.h>
#ifdef MIKUPAN_LIVEAREA_COMPAT_IMPORT
extern "C" int sceLiveAreaGetRevision(SceUInt64 *);
extern "C" int sceLiveAreaReplaceAllForTitleSync(const char *, const char *, const void *);
#else
#include <psp2/livearea.h>
#endif
#include <cstdio>
#include <iterator>
#include <memory>
#include <new>
#include <string_view>

namespace VitaLiveArea
{
namespace
{
constexpr char kSource[] = "app0:/sce_sys/livearea/contents";
constexpr char kReceipt[] = MIKUPAN_VITA_DATA_ROOT "/config/livearea-pzeroeu01.sha256";
constexpr std::string_view kArt = MIKUPAN_LIVEAREA_CONTENTS;
constexpr std::string_view kRevision = MIKUPAN_LIVEAREA_RECEIPT;
static_assert(kRevision.size() == 64 && kArt.size() == 3 * 64);
constexpr char kTitle[] = "PZEROEU01";

bool Current()
{
    char bytes[65];
    auto *file = std::fopen(kReceipt, "rb");
    if (!file) return false;
    const auto size = std::fread(bytes, 1, sizeof(bytes), file);
    const bool match = !std::ferror(file) && std::string_view(bytes, size) == kRevision;
    std::fclose(file);
    return match;
}

void Remember()
{
    auto *file = std::fopen(kReceipt, "wb");
    if (file)
    {
        const auto size = std::fwrite(kRevision.data(), 1, kRevision.size(), file);
        if (std::fclose(file) == 0 && size == kRevision.size()) return;
    }
    // A missing or incomplete receipt causes one more attempt on a future
    // launch. It must never prevent the game from starting.
    MikuPan_DiagLog("[LiveArea] could not save revision");
}

constexpr const char *kNames[] = {"template.xml", "bg.png", "startup.png"};

struct Stage
{
    char path[128]{};
    bool created = false;

    bool Create()
    {
        const unsigned start = sceKernelGetProcessTimeLow();
        for (unsigned i = 0; i < 16; ++i)
        {
            std::snprintf(path, sizeof(path), MIKUPAN_VITA_DATA_ROOT "/.livearea-%08x", start + i);
            if (sceIoMkdir(path, 0777) == 0)
            {
                created = true;
                return true;
            }
        }
        return false;
    }

    ~Stage()
    {
        if (!created) return;
        char file[160];
        for (const char *name : kNames)
        {
            std::snprintf(file, sizeof(file), "%s/%s", path, name);
            sceIoRemove(file);
        }
        sceIoRmdir(path);
    }
};

bool Write(const Stage &stage, const char *name, const void *bytes, size_t size)
{
    char path[160];
    std::snprintf(path, sizeof(path), "%s/%s", stage.path, name);
    auto *output = std::fopen(path, "wb");
    if (!output) return false;
    const auto written = std::fwrite(bytes, 1, size, output);
    return std::fclose(output) == 0 && written == size;
}

bool CopyVerified(const Stage &stage, size_t index)
{
    char path[160];
    std::snprintf(path, sizeof(path), "%s/%s", kSource, kNames[index]);
    auto closeFile = [](FILE *file) { std::fclose(file); };
    std::unique_ptr<FILE, decltype(closeFile)> file(std::fopen(path, "rb"), closeFile);
    if (!file || std::fseek(file.get(), 0, SEEK_END)) return false;
    const long length = std::ftell(file.get());
    if (length <= 0 || length > 2 * 1024 * 1024 || std::fseek(file.get(), 0, SEEK_SET))
        return false;
    const auto size = static_cast<size_t>(length);
    std::unique_ptr<uint8_t[]> bytes(new (std::nothrow) uint8_t[size]);
    if (!bytes || std::fread(bytes.get(), 1, size, file.get()) != size ||
        MIKUPAN_NAMESPACE::MikuPanFonts::HashBytes(bytes.get(), size) != kArt.substr(index * 64, 64))
        return false;
    file.reset();
    return Write(stage, kNames[index], bytes.get(), size);
}

int Submit(const Stage &stage)
{
    // Passing app0: itself to the shell can unmount the running game's files.
    // The title-scoped service accepts a private copy under ux0:data instead.
    const int sync = sceIoSync("ux0:", 0);
    if (sync < 0) return sync;
    return sceLiveAreaReplaceAllForTitleSync(stage.path, kTitle, nullptr);
}

int Update(const Stage &stage)
{
    const int result = Submit(stage);
#ifdef MIKUPAN_LIVEAREA_GATE_REV
    // An older a1 install can reject the ad0 layout even when both PNGs
    // are valid. Keep its central launch gate and replace both images.
    if (static_cast<unsigned>(result) == 0x80101000u)
    {
        // Out of range is not specific to layout changes. Never send an
        // a1 gate to a borderless or unknown installation. The EU packages
        // using a1 shipped with content-rev 1, ad0 starts at revision 2.
        SceUInt64 installed = 0;
        if (sceLiveAreaGetRevision(&installed) != 0 || installed != 1)
            return result;
        constexpr char gate[] =
            "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
            "<livearea style=\"a1\" format-ver=\"01.00\" content-rev=\"" MIKUPAN_LIVEAREA_GATE_REV "\">\n"
            "  <livearea-background>\n    <image>bg.png</image>\n  </livearea-background>\n"
            "  <gate><startup-image>startup.png</startup-image></gate>\n"
            "</livearea>\n";
        if (Write(stage, "template.xml", gate, sizeof(gate) - 1))
        {
            MikuPan_DiagLog("[LiveArea] retaining original launch gate");
            return Submit(stage);
        }
    }
#endif
    return result;
}

void Apply()
{
    Stage stage;
    if (!stage.Create())
    {
        MikuPan_DiagLog("[LiveArea] staging directory unavailable");
        return;
    }
    for (size_t i = 0; i < std::size(kNames); ++i)
    {
        if (!CopyVerified(stage, i))
        {
            MikuPan_DiagLog("[LiveArea] missing, mismatched or unwritable %s", kNames[i]);
            return;
        }
    }

    const bool ownModule = sceSysmoduleIsLoaded(SCE_SYSMODULE_LIVEAREA) != SCE_SYSMODULE_LOADED;
    if (ownModule && sceSysmoduleLoadModule(SCE_SYSMODULE_LIVEAREA) < 0)
    {
        MikuPan_DiagLog("[LiveArea] service unavailable");
        return;
    }
    const int result = Update(stage);
    if (ownModule) sceSysmoduleUnloadModule(SCE_SYSMODULE_LIVEAREA);
    if (result == 0)
    {
        MikuPan_DiagLog("[LiveArea] updated content");
        Remember();
    }
    else
        MikuPan_DiagLog("[LiveArea] refresh deferred 0x%08x", unsigned(result));
}
}

void Refresh()
{
    if (Current()) return;
    try
    {
        Apply();
    }
    catch (...)
    {
        MikuPan_DiagLog("[LiveArea] refresh unavailable");
    }
}
}
