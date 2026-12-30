#!/usr/bin/env python3
"""Check scratch lifetime with the actual alias, GS transfer and raw store code."""
import re
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


ROOT = Path(os.environ.get("MIKUPAN_ROOT", Path(__file__).resolve().parents[1]))

EFFECT = (ROOT / "src/graphics/graph2d/effect_sub.cpp").read_text(encoding="utf-8")

STUBS = r'''
#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>
#include "sce/libgraph.h"

struct { unsigned count; } sys_wrk;
constexpr int kBlockMask = 0x3fff, kPsmCt32 = SCE_GS_PSMCT32, kPsmCt16 = SCE_GS_PSMCT16;
constexpr int bytes = SCR_WIDTH * SCR_HEIGHT * 4;
struct RawImage {
    int width, height, dbw, psm;
    unsigned owner, generation;
    std::vector<uint8_t> data;
};
std::unique_ptr<RawImage> g_raw[kBlockMask+1];
unsigned g_owner[kBlockMask+1];
std::vector<int> loads;
int scene_reads, resolved_reads;

void Init() {}
int StoredPsm(int fmt) { return fmt; }
int BytesPerPixel(int fmt) { assert(fmt == kPsmCt32); return 4; }
namespace spdlog { void warn(const char*, int) { std::abort(); } }

void MikuPan_TexSlots_UploadRaw(int block, int dbw, int fmt, int x, int y,
                                int w, int h, const void *data) {
    assert(!x && !y && w == SCR_WIDTH && h == SCR_HEIGHT && fmt == kPsmCt32);
    loads.push_back(block);
    auto p = static_cast<const uint8_t*>(data);
    g_raw[block].reset(new RawImage{w,h,dbw,fmt,++g_owner[block],1,{p,p+bytes}});
}
int MikuPan_ReadSceneFeedbackFramebufferRGBA8TopLeft(int w, int h, unsigned char *dst) {
    ++scene_reads;
    memset(dst, 0x51, w*h*4);
    return 1;
}
int MikuPan_ReadResolvedFramebufferRGBA8TopLeft(int w, int h, unsigned char *dst) {
    ++resolved_reads;
    memset(dst, 0x82, w*h*4);
    return 1;
}
'''

CHECKS = r'''
void check(int addr, int value) {
    const auto &data = g_raw[addr]->data;
    assert(data.size() == bytes);
    assert(std::all_of(data.begin(), data.end(), [=](int x){return x == value;}));
}
int main() {
    static_assert(sizeof(s_effect_sub_fb_scratch) == 560*1024);
    assert(reinterpret_cast<uintptr_t>(s_effect_sub_fb_scratch) % 64 == 0);
    constexpr int a = 0x2d00, b = 0x3700, c = 0x1700;
    EffectSubMarkLiveFramebufferCopy(a);
    EffectSubCopyGsPsmct32(a, 0);
    assert(EffectSubHasDeferredLiveCopy(a) && loads.empty());
    EffectSubMarkLiveFramebufferCopy(b);
    assert(resolved_reads == 1 && loads == std::vector<int>{a});
    check(a,0x82);

    // Non-displayed framebuffer and deferred alias use one resolved read.
    loads.clear();
    EffectSubDeferLiveCopy(b);
    assert(EffectSubUploadMainFramebufferToGs(2240,c));
    assert((loads == std::vector<int>{c,b}) && resolved_reads == 2 && !scene_reads);
    check(c,0x82);
    check(b,0x82);

    // The nested flush may overwrite scratch only after a's load has finished.
    loads.clear();
    EffectSubDeferLiveCopy(c);
    assert(EffectSubUploadMainFramebufferToGs(0,a));
    assert((loads == std::vector<int>{a,c}) && resolved_reads == 3 && scene_reads == 1);
    check(a,0x51);
    check(c,0x82);

    loads.clear();
    EffectSubCopyGsPsmct32(a,a);
    assert((loads == std::vector<int>{a,a}) && resolved_reads == 4);
    check(a,0x82);
    EffectSubCopyGsPsmct32(a,b);
    check(b,0x82);
    loads.clear();
    EffectSubCopyGsPsmct32(b,c);
    EffectSubCopyGsPsmct32(b,c);
    assert(loads == std::vector<int>{c});
    check(c,0x82);
    EffectSubCopyGsPsmct32(0x3333,c);
    check(c,0);
}
'''


def section(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)]


class FramebufferTest(unittest.TestCase):
    def test_one_scratch(self):
        arrays = re.findall(r"static\s+\w+\s+(\w+)\s*\[[^\]]*(?:SCR_WIDTH|640)"
                            r"\s*\*\s*(?:SCR_HEIGHT|224)\s*\*\s*4[^\]]*\]", EFFECT)
        self.assertEqual(arrays, ["s_effect_sub_fb_scratch"])

    def test_transfers(self):
        raw = (ROOT / "src/mikupan/rendering/mikupan_texture_slots.cpp").read_text(encoding="utf-8")
        gs = (ROOT / "sdk/sce/libgraph.cpp").read_text(encoding="utf-8")
        source = (STUBS + section(raw, "void MikuPan_TexSlots_StoreRaw(",
                                  "unsigned int MikuPan_TexSlots_Resolve(")
                  + section(gs, "int sceGsSetDefStoreImage(", "int sceGsSetDefDrawEnv(")
                  + section(EFFECT, "static int EffectSubIsMainFramebufferAddress(",
                            "static int EffectSubIsLiveFramebufferTexture(")
                  + section(EFFECT, "static int EffectSubReadResolvedMainFramebuffer(",
                            "static int EffectSubTex1UsesNearest(")
                  + section(EFFECT, "/*\n * The last full-screen GS copies",
                            "static void EffectSubDrawGsPsmct32ToMainFramebuffer(")
                  + CHECKS)
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "test"
            cmd = shlex.split(os.environ.get("CXX", "c++"))
            cmd += ["-std=gnu++20", "-O1", "-UNDEBUG", "-DBUILD_EU_VERSION",
                    "-idirafter", ROOT / "src", "-idirafter", ROOT / "sdk"]
            if flags := os.environ.get("MIKUPAN_SANITIZE"):
                cmd += ["-fsanitize=" + flags, "-fno-sanitize-recover=all",
                        "-fno-omit-frame-pointer", "-no-pie"]
            subprocess.run(cmd + ["-x", "c++", "-", "-o", exe], cwd=tmp,
                           input=source, text=True, check=True)
            subprocess.run([exe], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
