#include "mikupan/mikupan_lot4_diag.h"
#include "mikupan/mikupan_region.h"
#include "common.h"
#include "typedefs.h"
#include "g2d_main.h"
#include "mikupan/mikupan_rng.h"

#include <stdlib.h>

#include "graphics/graph2d/effect.h"
#include "graphics/graph2d/effect_obj.h"
#include "graphics/graph2d/effect_oth.h"
#include "graphics/graph2d/effect_scr.h"
#include "graphics/graph2d/effect_sub.h"
#include "graphics/graph2d/g2d_debug.h"
#include "graphics/graph2d/message.h"
#include "graphics/graph2d/tim2.h"
#include "graphics/graph2d/tim2_new.h"
#include "ingame/info/inf_disp.h"
#include "ingame/menu/ig_map.h"
#include "ingame/menu/ig_spd_menu.h"
#include "ingame/menu/pause.h"
#include "ingame/photo/pht_make.h"
#include "main/glob.h"
#include "mikupan/rendering/mikupan_profiler.h"
#include "mikupan/rendering/mikupan_renderer.h"

#include <enums.h>

#ifdef BUILD_EU_VERSION
#include "graphics/graph2d/subtitles.h"
#endif

// #include <cstdlib.h>


MIKUPAN_NAMESPACE_BEGIN

#ifdef __vita__
void MikuPan_ScreenCopyPhaseBeginIg2(void);
void MikuPan_ScreenCopyPhaseInvalidate(void);
#endif

G2D_LOAD_FLG g2d_load_flg = {0};

static void gra2dSubLAST();

void gra2dInitBG()
{
	int i;

    g2d_load_flg.dmg = 0;
    g2d_load_flg.hint = 0;
    g2d_load_flg.pazz = 0;
    g2d_load_flg.eneface = 0;

    for (i = 0; i < 4; i++)
    {
        g2d_load_flg.enedmg[i] = 0;
    }

    InitTIM2Files();
    InitMessage();
    InitPerformanceCounter();
}

void gra2dInitST()
{
    InformationDispInit();
    PauseInit();
    SpdMenuInit();
#ifdef BUILD_EU_VERSION
    InitSubtitlesSys();
#endif
}

static void gra2dSubO()
{
    DrawAll2D();
    CallFontTexAndMesPacket();
}

static void gra2dSubG0(int fl)
{
    MikuPan_VitaOtherSectionScope vita_sect_fx(MIKUPAN_VITA_SECT_FX_IG01);
    InitEffectsEF();
    EffectControl(fl);
}

static void gra2dSubG1(int fl)
{
    MikuPan_VitaOtherSectionScope vita_sect_fx(MIKUPAN_VITA_SECT_FX_IG01);
    EffectControl(fl);
}

#ifdef __vita__
static int gra2dNeedsSharedIg2ScreenCopy(void)
{
    EFFECT_CONT *ecm = change_efbank != 0 ? efcntm : efcntm_cnt;
    int deform_count = 0;
    int aura_count = 0;
    int i;

    for (i = 0; i < 48; i++)
    {
        switch (ecm[i].dat.uc8[0])
        {
            case EF_PDEFORM:
            case EF_ENEIN:
                deform_count++;
            break;
            case EF_ENEFIRE:
            case EF_ENEOUT:
                aura_count++;
            break;
        }
    }

    return deform_count > 1 || (deform_count != 0 && aura_count != 0);
}
#endif

static void gra2dSubG2(int fl)
{
#ifdef MIKUPAN_VITA_LOT4_DIAG
    Lot4::Scope section4(Lot4::IG2);
#endif
#ifdef __vita__
    const int share_screen_copy = !mikupan_hidden_game_tick && gra2dNeedsSharedIg2ScreenCopy();

    if (share_screen_copy)
    {
        MikuPan_ScreenCopyPhaseBeginIg2();
    }
#endif
    EffectControl(fl);
#ifdef __vita__
    if (share_screen_copy)
    {
        MikuPan_ScreenCopyPhaseEnd();
    }
#endif
}

static void gra2dSubG3(int fl)
{
#ifdef MIKUPAN_VITA_LOT4_DIAG
    Lot4::Scope section4(Lot4::IG3);
#endif
#ifdef __vita__
    /* In normal combat PhotoMakeSave() is an immediate no-op. Once capture
     * or review is active it can copy/draw full-screen state before IG31;
     * that must never be hidden from the aura bridge. */
    const int photo_bridge_risk = plyr_wrk.mode == PMODE_FINDER &&
        (pic_save_flag != 0 ||
         (photo_wrk.mode >= PHOTO_MODE_CNG_PHOTO &&
          photo_wrk.mode < PHOTO_MODE_END));
#endif
    MikuPan_VitaSectionBegin(MIKUPAN_VITA_SECT_PHOTO);
    PhotoMakeSave();
    MikuPan_VitaSectionEnd(MIKUPAN_VITA_SECT_PHOTO);
#ifdef __vita__
    if (photo_bridge_risk || pic_save_flag != 0)
    {
        MikuPan_ScreenCopyPhaseInvalidate();
    }
#endif
    /* The ghost aura (IG31) and the finder blur mask (InformationDispMain)
     * share one screen copy: see MikuPan_ScreenCopyPhaseBegin. */
    MikuPan_ScreenCopyPhaseBegin();
    {
        MikuPan_VitaOtherSectionScope vita_sect_fx(MIKUPAN_VITA_SECT_FX_IG3);
        EffectControl(GRA2D_CALL_IG31);
    }
    IngameMiniMapDisp();
    {
        MikuPan_VitaOtherSectionScope vita_sect_hud(MIKUPAN_VITA_SECT_FINDER_HUD);
        InformationDispMain();
    }
    MikuPan_ScreenCopyPhaseEnd();
    MikuPan_VitaSectionBegin(MIKUPAN_VITA_SECT_PHOTO);
    PhotoMakeSave2();
    MikuPan_VitaSectionEnd(MIKUPAN_VITA_SECT_PHOTO);
    {
        MikuPan_VitaOtherSectionScope vita_sect_fx(MIKUPAN_VITA_SECT_FX_IG3);
        EffectControl(GRA2D_CALL_IG32);
    }
    InformationDispLateFinderMask();
    PauseDisp();
#ifdef BUILD_EU_VERSION
    CallSubtitles();
#endif
    CheckHintTex();
    CallVibrate();
    gra2dSubLAST();
    SetScreenSaver();
}

static void gra2dSubLAST()
{
#ifdef BUILD_EU_VERSION
    CheckSubtitlesFlag();
#endif
    EffectEndSet();
    MesPassCheck();
    InitHeatHaze();
    InitMessageEF();
}

void gra2dDraw(int fl)
{
    SetVURand(MikuPan_Rand() / (float)MikuPan_RAND_MAX);

    switch (fl)
    {
        case GRA2D_CALL_OG:
            gra2dSubO();
        break;
        case GRA2D_CALL_IG0:
        case GRA2D_CALL_IG0E:
            gra2dSubG0(fl);
        break;
        case GRA2D_CALL_IG1:
        case GRA2D_CALL_IG1E:
            gra2dSubG1(fl);
        break;
        case GRA2D_CALL_IG2:
            gra2dSubG2(fl);
        break;
        case GRA2D_CALL_IG3:
            gra2dSubG3(fl);
        break;
        case GRA2D_LOAD_FONT:
        break;
        case GRA2D_CACHE_DRAW:
        break;
        case GRA2D_RESETDEF:
        break;
        case 0xff:
        break;
    }

    if (SELECT_PRESSED() != 0 && dbg_wrk.oth_perf != 0)
    {
        InitPerformanceCounter();
    }
}

MIKUPAN_NAMESPACE_END
