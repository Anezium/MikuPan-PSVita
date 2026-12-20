#include "mikupan/mikupan_region.h"
#include "common.h"
#include "typedefs.h"
#include "sgdma.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ee/kernel.h"
#include "sce/libgraph.h"
#include "sce/libdma.h"
#include "sce/devvif1.h"

#include "graphics/graph3d/libsg.h"
#include "graphics/graph3d/sglib.h"
#include "graphics/graph3d/sgsu.h"
#ifdef __vita__
#include "main/glob.h"
#endif
#include "mikupan/gameplay/mikupan_graph3d_compat.h"
#include "mikupan/debug/mikupan_logging_c.h"
#include "mikupan/mikupan_types.h"
#include "mikupan/rendering/mikupan_baked_texture.h"

#define REG_VIF1_STAT        ((volatile u_int *)(0x10003c00))
#define REG_DMAC_ENABLEW     ((volatile u_int *)(0x1000f590))
#define REG_DMAC_1_VIF1_CHCR ((volatile u_int *)(0x10009000))


MIKUPAN_NAMESPACE_BEGIN

static int DummyFlushData[] = {0, 0, 0, 0};

static u_int send_dma_flg = 1;

static u_int *previous_tri2_prim;
static u_int *push_tri2_prim;


void SetBlackWhiteCLUT()
{
    loadbw_flg = 1;
    MikuPan_OnBlackWhiteClutTransition(&previous_tri2_prim);
}

void ClearBlackWhiteCLUT()
{
    loadbw_flg = 0;
    MikuPan_OnBlackWhiteClutTransition(&previous_tri2_prim);
}

void SendDmaON()
{
    send_dma_flg = 1;
}

void SendDmaOFF()
{
    send_dma_flg = 0;
}

void ClearDMATrans()
{
    sceDevVif1Reset();

    info_log("wait");
}

void CheckDMATrans()
{
}

void CheckDmaSync()
{
    return;
}

static void FlushBuffer()
{
    int i;

    dvif1 = sceDmaGetChan(1);

    ((int *)&cachetag[vu1tag_num])[0] = 1;
    ((int *)&cachetag[vu1tag_num])[1] = (int)DummyFlushData;

    cachetag[vu1tag_num].pad[0] = cachetag[vu1tag_num].pad[1] = 0;

    CheckDMATrans();
    sceDmaSync(dvif1, 0, 0);

    dvif1->chcr.TTE = 1;

    FlushCache(0);

    if (send_dma_flg != 0)
    {
        for (i = 0; i < 1; i++)
        {
            sceDmaSync(dvif1, 0, 0);
            sceDmaSend(dvif1, cachetag);
        }
    }

    tagswap = 1 - tagswap;
    cachetag = cachetagdbuf[tagswap];
    objwork = objworkdbuf[tagswap];
    sbuffer_p = vu1tag_num = 0;
}

void FlushModel(int signal)
{
    if (signal == 1)
    {
        PutDebugSign();
        FlushBuffer();
        return;
    }

    if (model_buffer_size - 0x400 <= sbuffer_p || model_tag_size - 10 <= vu1tag_num)
    {
        if (model_buffer_size <= sbuffer_p || model_buffer_size - 10 <= vu1tag_num)
        {
            //info_log("Serious Buffer Over %d %d", sbuffer_p, vu1tag_num);

            InitialDmaBuffer();
            SetDebugSign(1);
            return;
        }

        //info_log("Buffer Over %d %d", sbuffer_p, vu1tag_num);

        FlushBuffer();
    }
}

void AppendDmaTag(int64_t addr, int size)
{
    SgSourceChainTag *ptag;
    ptag = &cachetag[vu1tag_num];
    ptag->pad[0] = ptag->pad[1] = 0;
    ((int *)ptag)[0] = size | 0x30000000;
    //*(uint64_t*)&((int *)ptag)[1] = addr;
    ((int *)ptag)[1] = addr;

    vu1tag_num++;
}

void AppendDmaBuffer(int size)
{
    SgSourceChainTag *ptag;

    ptag = &cachetag[vu1tag_num];

    ptag->pad[0] = ptag->pad[1] = 0;

    ((int *)ptag)[0] = size | 0x30000000;
    // The address starts at byte four of the tag, even on a 64-bit host.
    const uint64_t address = (uintptr_t)&objwork[sbuffer_p];
    memcpy((unsigned char *)ptag + sizeof(u_int), &address, sizeof(address));

    sbuffer_p += size;
    vu1tag_num++;
}

void AppendDmaTagCall(int64_t next_tag_addr)
{
    vu1tag_num++;
}

void AppendDmaTagNextRet(void *tag_addr)
{
}

void AppendDmaBufferFromEndAddress(qword *end_adr)
{
    int size;
    int tmp;
    SgSourceChainTag *ptag;
    u_int *read_p;

    ptag = &cachetag[vu1tag_num];

    tmp = sbuffer_p;

    read_p = (u_int *)getObjWrk();

    size = ((uint64_t)end_adr - (uint64_t)read_p) / 16;

    read_p[0] = 0;
    read_p[1] = 0;
    read_p[2] = 0x11000000;
    read_p[3] = (size - 1 | 0x50000000);

    ((int *)ptag)[0] = size | 0x30000000;
    ((int *)ptag)[1] = (uint64_t)read_p & 0xfffffff;

    ptag->pad[0] = ptag->pad[1] = 0;

    sbuffer_p = tmp + size;
    vu1tag_num++;

    FlushModel(0);
}

void ClearTextureCache()
{
    previous_tri2_prim = NULL;
}

void PushTextureCache()
{
    push_tri2_prim = previous_tri2_prim;
}

void PopTextureCahche()
{
    previous_tri2_prim = push_tri2_prim;
}

void SgSetPacketBuffer(void *packet_buffer, int packet_size, void *tag_buffer, int tag_num)
{
    model_buffer_size = packet_size;
    model_tag_size = tag_num;

    objworkdbuf[0] = (sceVu0FVECTOR *)packet_buffer;
    objworkdbuf[1] = &((sceVu0FVECTOR *)packet_buffer)[packet_size];

    cachetagdbuf[0] = (SgSourceChainTag *)tag_buffer;
    cachetagdbuf[1] = &((SgSourceChainTag *)tag_buffer)[tag_num];

    InitialDmaBuffer();
}

void SetDmaScratch()
{
    return;
}

void SetDmaBSS()
{
    return;
}

void InitialDmaBuffer()
{
    sbuffer_p = tagswap = vu1tag_num = 0;

    cachetag = cachetagdbuf[0];
    objwork = objworkdbuf[0];

    ClearTextureCache();
}

void GsImageProcess(u_int *prim)
{
#ifdef __vita__
    (void)prim;
#else
    AppendDmaTag((u_int)&prim[4], prim[2]);
#endif
}

void SgTEXTransEnable()
{
    loadtri2_flg = 1;
}

void SgTEXTransDisenable()
{
    loadtri2_flg = 0;
}

void LoadTRI2Files(u_int *prim)
{
#ifndef __vita__
    int i;
    int pads;
    int tnum;
    int tri2size;
    u_int *read_p;
#endif

    if (prim == previous_tri2_prim || loadtri2_flg == 0)
    {
        return;
    }

    previous_tri2_prim = prim;

#ifdef __vita__
    return;
#else
    tnum = prim[2];
    pads = prim[3];

    /// SGDTRI2FILEHEADER
    prim = (u_int *)((int64_t)prim + 0x10 + (pads / 4) * 4);

    prim[2] = 0x11000000;

    for (i = 0; i < tnum; i++)
    {
        tri2size = *(u_short *)(prim + 3);

        AppendDmaTag((int64_t)prim, tri2size + 1);

        prim = (u_int *)((int64_t)prim + 0x10 + (u_int)tri2size * 0x10);

        FlushModel(0);
    }

    read_p = (u_int *)getObjWrk();

    read_p[0] = 0x11000000;
    read_p[1] = 0;
    read_p[2] = 0;
    read_p[3] = 0x50000002;
    read_p[4] = 0x8001;
    read_p[5] = 0x10000000;
    read_p[6] = 0xe;
    read_p[10] = 0x3f;

    AppendDmaBuffer(3);
    FlushModel(0);
#endif
}

void RebuildTRI2Files(u_int *prim)
{
    int64_t next_pointer;
    int tnum;
    int pads;
    int tri2size;
    int i;
    u_int maxaddr;
    u_int minaddr;
    u_int maxtbp;
    u_int *search_addr;
    u_int *start_vif_code;
    u_int *fprim;
    u_int tbp;
    u_int tbw;
    u_int psm;
    u_int tsize;
    u_int vtsize;
    qword *base;
    sceGsStoreImage spi = {0};

    /// PC port does not need to reconvert textures for a more efficient
    /// GS Upload
    return;

    fprim = prim;
    next_pointer = (int64_t)GetNextProcUnitHeaderPtr(prim);
    tnum = prim[2];
    pads = prim[3];
    maxaddr = 0;
    minaddr = -1;
    maxtbp = 0;

    if (tnum <= 2)
    {
        return;
    }

    InitialDmaBuffer();

    start_vif_code = (u_int *)((int64_t)&fprim[4] + ((u_int)pads / 4) * 4);

    prim = start_vif_code;

    for (i = 0; i < tnum; prim += (u_int)tri2size * 4 + 4, i++)
    {
        tri2size = *(u_short *)&prim[3];

        AppendDmaTag((u_int)prim, tri2size + 1);
        FlushModel(0);

        search_addr = prim + 4;

        SGDTRI2FILEHEADER * tri2 = (SGDTRI2FILEHEADER *) prim;

        info_log("Packet TRi2 archive request buffer %x %d", (int)tri2->gsli.bitbltbuf.DBP, (int) tri2->gsli.bitbltbuf.DPSM);

        while (((uint64_t)search_addr - (uint64_t)(prim)) / 16 < tri2size - 8)
        {
            tbp = search_addr[5] & 0xffff;
            tbw = search_addr[5] >> 16 & 0x3f;
            psm = search_addr[5] >> 24 & 0x3f;
            tsize = search_addr[20] & 0x7fff;

            if (tbp < minaddr)
            {
                minaddr = tbp;
            }

            if (maxtbp < tbp)
            {
                maxtbp = tbp;

                switch(psm)
                {
                    case SCE_GS_PSMT8:
                    case SCE_GS_PSMT4:
                        vtsize = tsize << (tbw % 2);
                    break;
                    case SCE_GS_PSMCT32:
                    case SCE_GS_PSMCT24:
                    case SCE_GS_PSMCT16:
                    case SCE_GS_PSMCT16S:
                    default:
                        vtsize = tsize;
                    break;
                }

                maxaddr = tbp + vtsize / 16;
            }

            search_addr = &search_addr[24 + tsize * 4];
        }
    }

    base = (qword *)getObjWrk();

    base[0][0] = 0x11000000;
    base[0][1] = 0;
    base[0][2] = 0;
    base[0][3] = 0x50000002;

    base[1][0] = 0x8001;
    base[1][1] = 0x10000000;
    base[1][2] = 0xe;

    base[2][2] = 0x3f;

    AppendDmaBuffer(3);
    FlushModel(1);
    sceGsSyncPath(0,0);

    tsize = maxaddr - minaddr;

    if ((tsize % 32) != 0)
    {
        tsize = (tsize / 32) + 1;
    }
    else
    {
        tsize = tsize / 32;
    }

    if (next_pointer - (int64_t)start_vif_code < tsize * 0x2000 + 0x180)
    {
        info_log("Not Enough Memory %lld %d", next_pointer - (int64_t)start_vif_code, tsize * 0x2000 + 0x180);
        return;
    }

    tnum = 0;

    while (tsize != 0)
    {
        vtsize = tsize < 0x40 ? tsize : 0x3f;

        sceGsSetDefStoreImage(&spi, minaddr, 1, 0, 0, 0, 0x40, vtsize * 0x20);
        FlushCache(0);
        sceGsExecStoreImage(&spi, (u_long128 *)&start_vif_code[28]);
        sceGsSyncPath(0, 0);

        start_vif_code[0] = 0;
        start_vif_code[1] = 0;
        start_vif_code[2] = 0;
        start_vif_code[3] = SCE_VIF1_SET_DIRECT(vtsize * 0x200 + 6, 0);

        *(u_long *)&start_vif_code[4] = SCE_GIF_SET_TAG(1, SCE_GS_FALSE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 4);
        *(u_long *)&start_vif_code[6] = 0xeeee;
        *(u_long *)&start_vif_code[8] = SCE_GS_SET_BITBLTBUF(0, 0, SCE_GS_PSMCT32, minaddr, 1, SCE_GS_PSMCT32);
        *(u_long *)&start_vif_code[10] = SCE_GS_BITBLTBUF;
        *(u_long *)&start_vif_code[12] = SCE_GS_SET_TRXPOS(0, 0, 0, 0, 0);
        *(u_long *)&start_vif_code[14] = SCE_GS_TRXPOS;
        *(u_long *)&start_vif_code[16] = SCE_GS_SET_TRXREG(2 * 32, vtsize * 32);
        *(u_long *)&start_vif_code[18] = SCE_GS_TRXREG;
        *(u_long *)&start_vif_code[20] = SCE_GS_SET_TRXDIR(0);
        *(u_long *)&start_vif_code[22] = SCE_GS_TRXDIR;
        *(u_long *)&start_vif_code[24] = SCE_GIF_SET_TAG(vtsize * 0x200, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_IMAGE, 0);

        start_vif_code = start_vif_code + 4 + (vtsize * 0x200 + 6) * 4;
        tsize -= vtsize;
        minaddr = minaddr + vtsize * 32;
        tnum++;
    }

    fprim[2] = tnum;
}

TextureAnimation* GetTextureAnimation(void *sgd_top)
{
    u_int *prim;
    HeaderSection *hs;

    hs = (HeaderSection *)sgd_top;

    //prim = (u_int *)hs->primitives;
    prim = GetTopProcUnitHeaderPtr(hs, 0);

    if (prim == NULL)
    {
        return NULL;
    }

    while(prim[0] != 0)
    {
        if (prim[1] == 12)
        {
            return (TextureAnimation *)&prim[2];
        }

        //prim = (u_int *)prim[0];
        prim = GetNextProcUnitHeaderPtr(prim);
    }

    return NULL;
}

/// SgSortPreProcess(): a texture animation unit met by a pass that does not
/// advance the animation selects the frame its model last showed.
void SelectTextureAnimationFrame(u_int *prim)
{
    TextureAnimation *pta = (TextureAnimation *)&prim[2];
    u_int *list = (u_int *)((int64_t)&prim[4] + (pta->pads / 4) * 4);

    if (MikuPan_BakedTexture_IsList(list))
    {
        MikuPan_BakedTexture_SetAnimationFrame((int)list[6]);
    }
}

#ifdef __vita__
// Block zero can be visited by several passes, or skipped on a hidden
// game tick. Store the tick beside the frame in TextureListHeader::reserved
// so replacement packets start clean even when the arena address is reused.
static void AdvanceTextureAnimation(TextureAnimation &a, u_int *list, u_int tick)
{
    if (!a.AnmON)
    {
        // Furniture scripts can set a frame directly, even within a tick.
        list[6] = a.AnmCnt;
        list[7] = 0;
        return;
    }

    constexpr u_int valid = 0x80000000u;
    u_int elapsed = list[7] & valid ? (tick - list[7]) & (valid - 1) : 1;
    if (!elapsed)
        return;
    if (elapsed >= valid / 2) // game counter reset
        elapsed = 1;
    list[7] = tick | valid;

    const unsigned step = a.AnmStep ? a.AnmStep : 16;
    unsigned counter = a.AnmCnt;
    if (elapsed > 1)
    {
        // The original loop spends a tick displaying frame 0 on reset,
        // then displays it again at counter 0. A byte counter may wrap
        // before the end is reachable, even for a non-looping animation.
        const unsigned end = (a.TexNum * 16u + step - 1) / step;
        if (end >= 256)
            counter = (counter + elapsed - 1) & 255;
        else
        {
            const unsigned untilReset = counter < end ? end - counter : 0;
            if (elapsed - 1 > untilReset)
            {
                if (!a.AnmLoop)
                {
                    a.AnmON = a.AnmCnt = 0;
                    list[6] = list[7] = 0;
                    return;
                }
                counter = (elapsed - 2 - untilReset) % (end + 1);
            }
            else
                counter += elapsed - 1;
        }
    }
    unsigned frame = counter * step / 16;
    if (frame >= a.TexNum)
    {
        if (!a.AnmLoop)
            a.AnmON = 0;
        a.AnmCnt = 0;
        frame = 0;
    }
    else
        a.AnmCnt = (u_char)(counter + 1);
    list[6] = frame;
}

// DrawOneRoom only sorts the near model during hidden ticks. Advance
// its companion's animation without selecting textures or issuing draws.
void AdvanceHiddenRoomAnimations(HeaderSection *hs)
{
    for (u_int *p = GetTopProcUnitHeaderPtr(hs, 0); p && p[0]; p = GetNextProcUnitHeaderPtr(p))
    {
        if (p[1] != 12)
            continue;
        auto &a = *(TextureAnimation *)&p[2];
        u_int *list = p + 4 + a.pads / 4;
        if (MikuPan_BakedTexture_IsList(list))
            AdvanceTextureAnimation(a, list, (u_int)sys_wrk.count);
    }
}
#endif

void LoadTextureAnimation(u_int *prim)
{
#ifdef __vita__
    auto &a = *(TextureAnimation *)&prim[2];
    u_int *list = prim + 4 + a.pads / 4;
    if (MikuPan_BakedTexture_IsList(list))
    {
        const u_int tick = (u_int)sys_wrk.count;
        if (a.AnmON && list[7] == (tick | 0x80000000u))
        {
            // Same tick, different pass. The texture bind can recreate
            // an evicted frame on demand without walking the whole list.
            MikuPan_BakedTexture_SetAnimationFrame((int)list[6]);
            return;
        }
        AdvanceTextureAnimation(a, list, tick);
        MikuPan_BakedTexture_SetAnimationFrame((int)list[6]);
        MikuPan_BakedTexture_LoadList(list);
    }
#else
    TextureAnimation *pta;
    int i;
    int tnum;
    int tri2size;
    u_int *data_p;

    pta = (TextureAnimation *)&prim[2];

    if (pta->AnmON != 0)
    {
        if (pta->AnmStep != 0)
        {
            tnum = (pta->AnmCnt * pta->AnmStep) / 16;
        }
        else
        {
            tnum = pta->AnmCnt;
        }

        pta->AnmCnt++;

        if (pta->TexNum <= tnum)
        {
            if (pta->AnmLoop == 0)
            {
                pta->AnmON = 0;
            }

            tnum = 0;
            pta->AnmCnt = 0;
        }
    }
    else
    {
        tnum = pta->AnmCnt;
    }

    prim = (u_int *)((int64_t)&prim[4] + (pta->pads / 4) * 4);

    /// Baked: the frames became a texture list, and frame `tnum` is the
    /// texture id + tnum of the animated meshes. Keep the frame in the list
    /// header (reserved[0]) for passes that draw the model again.
    if (MikuPan_BakedTexture_IsList(prim))
    {
        prim[6] = tnum;
        MikuPan_BakedTexture_SetAnimationFrame(tnum);
        MikuPan_BakedTexture_LoadList(prim);
        return;
    }

    /// Unbaked frames: the texture pack is required, nothing shows them.
    return;

    tri2size = *(u_short *)&prim[3];

    prim[2] = 0x11000000;

    AppendDmaTag((u_int)prim, tri2size + 1);
    FlushModel(0);

    data_p = (u_int *)getObjWrk();

    data_p[0] = 0x11000000;
    data_p[1] = 0;
    data_p[2] = 0;
    data_p[3] = 0x50000002;
    data_p[4] = 0x8001;
    data_p[5] = 0x10000000;
    data_p[6] = 0xe;
    data_p[10] = 0x3f;

    AppendDmaBuffer(3);
    FlushModel(0);
#endif
}

MIKUPAN_NAMESPACE_END
