#!/usr/bin/env python3
"""Exercise the Vita LiveArea lifecycle without an SDK or commercial artwork."""
# SPDX-License-Identifier: AGPL-3.0-only
from pathlib import Path
import hashlib
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ENGINE = ROOT if (ROOT / "src/mikupan").is_dir() else ROOT / "engine/MikuPan"
PLATFORM = ROOT / "vita/platform"
SOURCE = ENGINE / "src"

MODULE = """
#pragma once
enum { SCE_SYSMODULE_LIVEAREA = 0x23, SCE_SYSMODULE_LOADED = 0 };
int sceSysmoduleIsLoaded(int);
int sceSysmoduleLoadModule(int);
int sceSysmoduleUnloadModule(int);
"""

HARNESS = r'''
#include "vita_livearea.h"
#include "vita_diag.h"
#include <psp2/sysmodule.h>
#include <psp2/types.h>
#include <cassert>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
namespace fs = std::filesystem;
static bool loaded, denyStage;
static SceUInt64 installed = 1;
static int revisionResult, queries;
static int loads, unloads, submits, loading, firstResult, syncResult;
static constexpr int rejected = int(0x80101000u);
const fs::path receipt = "game/config/livearea-pzeroeu01.status";
constexpr auto applied = "ad0 " MIKUPAN_LIVEAREA_RECEIPT;
constexpr auto needsVpk = "vpk " MIKUPAN_LIVEAREA_RECEIPT;
const fs::path source = "app0:/sce_sys/livearea/contents";
const fs::path occupied = "game/.livearea-00000001";

std::string read(const fs::path &path)
{
    std::ifstream file(path, std::ios::binary);
    assert(file);
    return {std::istreambuf_iterator<char>(file), {}};
}
extern "C" void MikuPan_DiagLog(const char *, ...) {}
int sceSysmoduleIsLoaded(int id) { assert(id==0x23); return loaded ? 0 : -1; }
int sceSysmoduleLoadModule(int id) { assert(id==0x23); ++loads; return loading; }
int sceSysmoduleUnloadModule(int id) { assert(id==0x23); ++unloads; return 0; }
unsigned sceKernelGetProcessTimeLow() { return 1; }
int sceIoMkdir(const char *p, int) { return !denyStage && fs::create_directory(p) ? 0 : -1; }
int sceIoRmdir(const char *p) { assert(fs::is_empty(p)); return fs::remove(p) ? 0 : -1; }
int sceIoRemove(const char *p) { return fs::remove(p) ? 0 : -1; }
int sceIoSync(const char *p, int flags)
{
    assert(!std::strcmp(p,"ux0:") && !flags);
    return syncResult;
}
extern "C" int sceLiveAreaGetRevision(SceUInt64 *out)
{
    ++queries;
    *out = installed;
    return revisionResult;
}
extern "C" int sceLiveAreaReplaceAllForTitleSync(const char *path, const char *title, const void *tick)
{
    assert(!std::strcmp(title, "PZEROEU01") && tick==nullptr);
    const fs::path stage = path;
    assert(stage == "game/.livearea-00000002");
    assert(read(stage / "bg.png") == "bg.png");
    assert(read(stage / "startup.png") == "startup.png");
    const auto xml = read(stage / "template.xml");
    assert(++submits == 1);
    assert(xml == read(source / "template.xml"));
    assert(xml.find("style=\"ad0\"") != std::string::npos);
    assert(xml.find("<gate") == std::string::npos);
    return firstResult;
}
void run(int expected)
{
    submits = 0;
    VitaLiveArea::Refresh();
    assert(submits == expected);
    assert(read(occupied / "bg.png") == "preserve");
    for (const auto &entry : fs::directory_iterator("game"))
        assert(entry.path() == occupied || entry.path() == receipt.parent_path());
}
int main()
{
    fs::create_directories(receipt.parent_path());
    fs::create_directories(occupied);
    std::ofstream(occupied / "bg.png") << "preserve";
    fs::create_directories(source);
    run(0);
    std::ofstream(source / "template.xml") << R"(<livearea style="ad0"/>)";
    std::ofstream(source / "bg.png") << "bg.png";
    std::ofstream(source / "startup.png") << "stale";
    run(0);
    std::ofstream(source / "startup.png") << "startup.png";
    denyStage = true;
    run(0);
    assert(loads == 0);
    denyStage = false;
    loading = -1;
    run(0);
    assert(unloads == 0);
    loading = 0;
    syncResult = -1;
    run(0);
    syncResult = 0;
    firstResult = -1;
    run(1);
    assert(queries == 0);
    firstResult = rejected;
    installed = 2;
    run(1);
    installed = 1;
    revisionResult = -1;
    run(1);
    assert(!fs::exists(receipt) && queries == 2);
    revisionResult = 0;
    run(1);
    assert(read(receipt) == needsVpk && unloads == 5 && queries == 3);
    const auto loadCount = loads;
    run(0);
    assert(loads == loadCount && queries == 3);
    assert(read(source / "template.xml") == R"(<livearea style="ad0"/>)");
    std::ofstream(receipt) << "vpk " << std::string(64, '0');
    loaded = true;
    firstResult = 0;
    run(1);
    assert(read(receipt) == applied && unloads == 5 && loads == loadCount);
    run(0);
    std::ofstream(receipt) << MIKUPAN_LIVEAREA_RECEIPT;
    run(1);
    assert(read(receipt) == applied);
    std::ofstream(receipt) << "bad " MIKUPAN_LIVEAREA_RECEIPT;
    run(1);
    assert(read(receipt) == applied);
    std::ofstream(receipt, std::ios::app) << "x";
    run(1);
    fs::remove(receipt);
    fs::create_directory(receipt);
    run(1);
    assert(fs::is_directory(receipt));
    run(1);
}
'''


def main():
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        (tmp / "psp2/io").mkdir(parents=True)
        (tmp / "psp2/kernel").mkdir()
        (tmp / "psp2/io/fcntl.h").write_text(
            "int sceIoSync(const char *, int); int sceIoRemove(const char *);\n", encoding="utf-8")
        (tmp / "psp2/io/stat.h").write_text(
            "int sceIoMkdir(const char *, int); int sceIoRmdir(const char *);\n", encoding="utf-8")
        (tmp / "psp2/kernel/processmgr.h").write_text(
            "unsigned sceKernelGetProcessTimeLow();\n", encoding="utf-8")
        (tmp / "psp2/types.h").write_text("using SceUInt64 = unsigned long long;\n", encoding="utf-8")
        (tmp / "psp2/sysmodule.h").write_text(MODULE, encoding="utf-8")
        (tmp / "mikupan/io").mkdir(parents=True)
        (tmp / "mikupan/io/mikupan_vita_paths.h").write_text(
            '#define MIKUPAN_VITA_DATA_ROOT "game"\n', encoding="utf-8")
        harness = tmp / "test.cpp"
        harness.write_text(HARNESS, encoding="utf-8")
        art = "".join(hashlib.sha256(f).hexdigest() for f in (b'<livearea style="ad0"/>', b"bg.png", b"startup.png"))
        revision = hashlib.sha256(art.encode("ascii")).hexdigest()
        binary = tmp / "test"
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-O1", "-Wall", "-Wextra",
                        "-DMIKUPAN_NAMESPACE=EngineEU", "-DMIKUPAN_REFRESH_LIVEAREA",
                        "-DMIKUPAN_LIVEAREA_COMPAT_IMPORT",
                        f'-DMIKUPAN_LIVEAREA_CONTENTS="{art}"', f'-DMIKUPAN_LIVEAREA_RECEIPT="{revision}"',
                        "-I", tmp, "-I", SOURCE, "-I", PLATFORM, harness, PLATFORM / "vita_livearea.cpp",
                        SOURCE / "mikupan/rendering/mikupan_font_identity.cpp",
                        SOURCE / "mikupan/bake/mikupan_tim2.cpp", "-o", binary], check=True)
        subprocess.run([binary], check=True, cwd=tmp)
        print("LiveArea borderless-only submission, legacy refusal, receipts, cleanup and retry passed")


if __name__ == "__main__":
    main()
