#include "contract_tests.h"
#include "../../vita/platform/vita_diag.h"

#include "mikupan/mikupan_region.h"
#include "typedefs.h"
#include "ee/eestruct.h"
#include "main/glob_types.h"
#include "mikupan/mikupan_memory.h"
#include "mikupan/rendering/mikupan_gpu.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Compile-time ILP32 & ABI layout assertions (frozen in docs/01-architecture.md). */
static_assert(sizeof(u_long) == 8, "u_long must be 64-bit for PS2 EE registers/packets");
static_assert(sizeof(u_long128) == 16, "u_long128 must be 16 bytes");
static_assert(alignof(u_long128) == 16, "u_long128 must be 16-byte aligned");
static_assert(sizeof(Q_WORDDATA) == 16, "Q_WORDDATA must be 16 bytes");
static_assert(sizeof(P_INT) == 8, "P_INT must remain 8 bytes for save/ENE_WRK ABI");
#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__)
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "PS Vita and host targets must be little-endian");
#endif

#if defined(__vita__) || (UINTPTR_MAX == 0xFFFFFFFFu)
/* Verified ARM ILP32 struct layouts (preserve 4-enemy save block = 4288 bytes). */
static_assert(sizeof(void *) == 4, "ILP32 pointer width expected");
static_assert(sizeof(MIKUPAN_NAMESPACE::MOVE_BOX) == 144, "MOVE_BOX layout drift");
static_assert(sizeof(MIKUPAN_NAMESPACE::PLYR_WRK) == 1024, "PLYR_WRK layout drift");
static_assert(sizeof(MIKUPAN_NAMESPACE::ENE_WRK) == 1072, "ENE_WRK layout drift");
static_assert(offsetof(MIKUPAN_NAMESPACE::ENE_WRK, acomm_add_top) == 872, "ENE_WRK::acomm_add_top offset drift");
static_assert(sizeof(MIKUPAN_NAMESPACE::ENE_WRK) * 4 == 4288, "4-enemy save block must be 4288 bytes");
#endif

static int Check(int cond, const char *name)
{
    if (!cond)
    {
        MikuPan_DiagLog("ilp32 FAIL: %s", name);
        return 0;
    }
    return 1;
}

int MikuPan_RunIlp32ContractTests(void)
{
    int ok = 1;

    /* 1. Q_WORDDATA lane stride & u_long128_from_u64 high-half zeroing. */
    Q_WORDDATA q;
    memset(&q, 0xA5, sizeof(q));
    q.ul128 = u_long128_from_u64(0x1122334455667788ULL);
    ok &= Check(q.ul64[0] == 0x1122334455667788ULL, "Q_WORDDATA.ul64[0]");
    ok &= Check(q.ul64[1] == 0ULL, "Q_WORDDATA.ul64[1] zero-extended");
    ok &= Check(q.ui32[0] == 0x55667788U && q.ui32[1] == 0x11223344U, "Q_WORDDATA.ui32 lanes");
    ok &= Check(q.uc8[0] == 0x88U && q.uc8[7] == 0x11U && q.uc8[8] == 0x00U, "Q_WORDDATA.uc8 little-endian");

    /* 2. sceGsTex0 64-bit bitfield packing. */
    static_assert(sizeof(MIKUPAN_NAMESPACE::sceGsTex0) == 8, "sceGsTex0 must be 8 bytes");
    MIKUPAN_NAMESPACE::sceGsTex0 tex0;
    memset(&tex0, 0, sizeof(tex0));
    tex0.TBP0 = 0x1234;
    tex0.TBW = 8;
    tex0.PSM = 0x13;
    tex0.TW = 7;
    tex0.TH = 6;
    tex0.TCC = 1;
    tex0.CLD = 1;
    u_long raw_tex0 = 0;
    memcpy(&raw_tex0, &tex0, sizeof(raw_tex0));
    ok &= Check((raw_tex0 & 0x3FFFULL) == 0x1234ULL, "sceGsTex0.TBP0");
    ok &= Check(((raw_tex0 >> 61) & 0x7ULL) == 1ULL, "sceGsTex0.CLD high bits (>31)");

    /* 3. GS ALPHA FIX bits 32..39 must survive u_long parameter passing and enum return. */
    static_assert(sizeof(MIKUPAN_NAMESPACE::MikuPan_GPUBlendMode) >= 4,
                  "MikuPan_GPUBlendMode must be >= 32-bit for packed GS FIX bits");
    const u_long gs_alpha_fix = 0x0000008000000064ULL; /* FIX=0x80, mode=0x64 (fixed alpha) */
    const unsigned int blend_raw =
        (unsigned int)MIKUPAN_NAMESPACE::MikuPan_GPUBlendModeFromGSAlpha(gs_alpha_fix);
    ok &= Check(((blend_raw >> 8) & 0xFFU) == 0x80U, "GS ALPHA FIX bits 32..39 preserved");

    /* 4. High-bit pointer widening (0x81xxxxxx on Vita must NEVER sign-extend). */
    uintptr_t fake_vita_addr = (uintptr_t)0x81234560ULL;
    const void *fake_ptr = (const void *)fake_vita_addr;
    int64_t wide = MikuPan_PtrToI64(fake_ptr);
    ok &= Check(wide > 0, "MikuPan_PtrToI64 does not sign-extend bit 31");
    ok &= Check((uint64_t)wide == (uint64_t)fake_vita_addr, "MikuPan_PtrToI64 exact zero-extend");

    /* 5. Real stack/BSS pointer round-trip through ps2_virtual_ram mapper. */
    void *ps2_base = MIKUPAN_NAMESPACE::MikuPan_GetHostPointer(0x00001000);
    int back_off = MIKUPAN_NAMESPACE::MikuPan_GetPs2OffsetFromHostPointer(ps2_base);
    ok &= Check(back_off == 0x00001000, "ps2_virtual_ram host->offset round-trip");
    ok &= Check(MIKUPAN_NAMESPACE::MikuPan_IsPs2MemoryPointer(MikuPan_PtrToI64(ps2_base)) != 0,
                "MikuPan_IsPs2MemoryPointer accepts live host address");

    /* 6. P_INT cursor behavior with upper-half bits / pointer increment. */
    uint16_t words[4] = { 0x1234, 0x5678, 0x9ABC, 0xDEF0 };
    P_INT p;
    p.wrk = MikuPan_PtrToI64(words);
    ok &= Check(*p.pu16 == 0x1234, "P_INT initial pu16 dereference");
    p.pu16++;
    ok &= Check(*p.pu16 == 0x5678, "P_INT post-increment pu16 dereference");

    /* 7. 64-bit sector arithmetic beyond 2 GiB (sector 0x100001 * 0x800 > 2 GiB). */
    const uint32_t high_sector = 0x00100001U;
    const uint64_t byte_off = (uint64_t)high_sector * 0x800ULL;
    ok &= Check(byte_off == 0x80000800ULL, "64-bit sector offset > 2 GiB");

    MikuPan_DiagLog("ilp32_tests %s (sizeof(void*)=%lu sizeof(u_long)=%lu sizeof(ENE_WRK)=%lu ps2_base=%p)",
                    ok ? "PASS" : "FAIL",
                    (unsigned long)sizeof(void *), (unsigned long)sizeof(u_long),
                    (unsigned long)sizeof(MIKUPAN_NAMESPACE::ENE_WRK), ps2_base);
    return ok;
}
