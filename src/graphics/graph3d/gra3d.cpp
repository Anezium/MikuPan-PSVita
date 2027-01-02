#include "mikupan/mikupan_lot4_diag.h"
#include "mikupan/mikupan_region.h"
#include "mikupan/mikupan_vita_finder_diag.h"
#include "common.h"
#include "typedefs.h"
#include "gra3d.h"

#include "cglm/call/mat4.h"
#include "cglm/mat4.h"
#include "enums.h"

#if defined(__vita__) && (defined(__ARM_NEON__) || defined(__ARM_NEON))
#include <arm_neon.h>
#endif
#include <stdlib.h>
#include <string.h>

#include "mikupan/mikupan_memory.h"
#include "mikupan/rendering/mikupan_profiler.h"
#include "sce/libvu0.h"
#include "sce/libdma.h"
#include "sce/sifdev.h"

#include "graphics/graph2d/effect_ene.h"
#include "graphics/graph2d/effect_oth.h"
#include "graphics/graph2d/effect_sub2.h"
#include "graphics/graph2d/g2d_main.h"
#include "graphics/graph2d/tim2.h"
#include "graphics/graph3d/libsg.h"
#include "graphics/graph3d/load3d.h"
#include "graphics/graph3d/mirror.h"
#include "graphics/graph3d/object.h"
#include "graphics/graph3d/sgcam.h"
#ifdef __vita__
#include "graphics/graph3d/sg_skinpool.h"
#include "graphics/graph2d/effect_scr.h"
#endif
#include "graphics/graph3d/sgdma.h"/// Normally not included for matching
#include "graphics/graph3d/sglib.h"
#include "graphics/graph3d/sglight.h"
#include "graphics/graph3d/sgsgd.h"
#include "graphics/graph3d/sgsu.h"
#include "graphics/graph3d/sgsup.h"
#include "graphics/graph3d/shadow.h"
#include "graphics/motion/accessory.h"
#include "graphics/motion/acs_dat.h"
#include "graphics/motion/mdlact.h"
#include "graphics/motion/mdldat.h"
#include "graphics/motion/mdlwork.h"
#include "graphics/motion/mime.h"
#include "graphics/motion/motion.h"
#include "graphics/scene/scene.h"
#ifdef __vita__
#include "ingame/event/ev_load.h"
#endif
#include "ingame/ig_glob.h"
#include "ingame/map/door_ctl.h"
#include "ingame/map/furn_ctl.h"
#include "ingame/map/furn_dat.h"
#include "ingame/map/map_ctrl.h"
#include "ingame/camera/camera.h"
#include "main/glob.h"
#include "mikupan/gameplay/mikupan_first_person.h"
#include "mikupan/gameplay/mikupan_graph3d_compat.h"
#include "mikupan/rendering/mikupan_flashlight_dust.h"
#include "mikupan/rendering/mikupan_renderer.h"
#include "mikupan/gameplay/mikupan_title_scene.h"
#include "mikupan/ui/mikupan_ui.h"
#include "mikupan/ui/mikupan_ui_cheats.h"
#include "mikupan/ui/mikupan_ui_debug.h"
#include "os/system.h"

#define SCR_WIDTH 640
#define SCR_HEIGHT 224

#define GS_X_COORD(x) ((2048 - (SCR_WIDTH / 2) + x) * 16)
#define GS_Y_COORD(y) ((2048 - (SCR_HEIGHT / 2) + y) * 16)

#define UNCACHED(ptr)          ((void*)((int64_t)(ptr) | CachedBuffer))
#define UNCACHED_ACCEL(ptr)    ((void*)((int64_t)(ptr) | 0x30000000))


MIKUPAN_NAMESPACE_BEGIN

extern unsigned int dma;

static u_int ene_display[4] = {0, 0, 0, 0};
u_int fly_display[3] = {0, 0, 0};
#include "data/fog_param.h"        // sceVu0FVECTOR fog_param[64];
#include "data/fog_rgb.h"          // sceVu0IVECTOR fog_rgb[64];
#include "data/fog_param_finder.h" // sceVu0FVECTOR fog_param_finder[64];
#include "data/fog_rgb_finder.h"   // sceVu0IVECTOR fog_rgb_finder[64];
u_char mimchodo_num[] = {6, 7, 8, 13, 14, 36};
u_int *pmanmodel[70] = {NULL};
u_int *pmanmpk[70] = {NULL};
u_int *pmanpk2[70] = {NULL};

static u_int *ptexture = 0;
static u_int *ctexture = 0;
static u_int *itexture = 0;
int disp_frame_counter = 0;
u_int *pgirlbase = 0;
u_int *pgirlshadow = 0;
u_int *pgirlacs[2] = {NULL, NULL};

static int mir_reflect_flg;
static int mir_room_workno;
static int disp3d_all;
static int disp3d_room;
static int disp3d_room_shadow;
static int disp3d_furn;
static int disp3d_girl;
static int disp3d_girl_shadow;
static int disp3d_enemy;
static int disp3d_mirror;
static int disp3d_2ddraw;
static int room_no[2];

static SPOT_WRK mir_reflect_spot;
static SgSourceChainTag tag_buffer[2][6144];
static SgLIGHT lights[16];
static SgLIGHT slights[16];

static inline int Gra3dHiddenVisualTick(void)
{
#ifdef __vita__
    return mikupan_hidden_game_tick && !LoadUncoverPending();
#else
    return 0;
#endif
}

static float *GetCurrentCameraZDir(void)
{
    return nowcamera != NULL ? nowcamera->zd : camera.zd;
}

#define PI_HALF 1.5707964f
#define PI 3.1415927f
#define PI_alt 3.1415925f
#define PI2 6.2831855f

u_int* LoadDataFromDVD(u_char *fname)
{
    int rfd;
    int len;
    u_int *buf;

    rfd = sceOpen((char *)fname, SCE_RDONLY);

    if (rfd < 0)
    {
        exit(1);
    }

    len = sceLseek(rfd, 0, SCE_SEEK_END);
    buf = (u_int *)malloc(len + 16);
    sceLseek(rfd, 0, SCE_SEEK_SET);
    sceRead(rfd, buf, len);
    sceClose(rfd);

    return buf;
}

u_int* LoadDataFromDVD2(u_char *fname, u_int *addr)
{
    int rfd;
    int len;

    rfd = sceOpen((char *)fname, SCE_RDONLY);

    if (rfd < 0)
    {
        exit(1);
    }

    len = sceLseek(rfd, 0, SCE_SEEK_END);
    sceLseek(rfd, 0, SCE_SEEK_SET);
    sceRead(rfd, addr, len);
    sceClose(rfd);

    return addr + (len + 16) / 4;
}

void LoadPackedTextureFromMemory(u_int *pointer)
{
    TIM2_PICTUREHEADER *ph;

    pointer += 4;

    while (*pointer - 1 < 0x7fffffff)
    {
        Tim2CheckFileHeaer(pointer + 4);

        ph = Tim2GetPictureHeader(pointer + 4, 0);

        if (ph != NULL)
        {
            // Tim2LoadImage: When tbp specification is -1, get tbp and tbw from GsTex0 member specified in picture header
            // Tim2LoadClut: If there is no cbp specification, get value from GsTex0 member of picture header
            Tim2LoadPicture(ph, -1, -1);
        }
        else
        {
            exit(1);
        }

        pointer += *pointer / 4 + 4;
    }
}

void LoadPackedTexture(u_char *fname)
{
    int rfd;
    int len;
    u_int *pointer;

    rfd = sceOpen((char *)fname, SCE_RDONLY);

    if (rfd < 0)
    {
        exit(1);
    }

    len = sceLseek(rfd, 0, SCE_SEEK_END);
    pointer = (u_int *)malloc(len + 16);
    sceLseek(rfd, 0, SCE_SEEK_SET);
    sceRead(rfd, pointer, len);
    sceClose(rfd);
    LoadPackedTextureFromMemory(pointer);
    free(pointer);
}

void CalcRoomCoord(void *sgd_top, float *pos)
{
    SgCOORDUNIT *cp;
    float *v0;
    float *v1;
    HeaderSection* hs;

    hs = (HeaderSection*)sgd_top;

    //cp = hs->coordp;
    cp = GetCoordP(hs);

    sceVu0RotMatrixX(cp->matrix, runit_mtx, PI);

    Vu0CopyVector(cp->matrix[3], pos);

    cp->matrix[3][3] = 1.0f;

    CalcCoordinate(cp, hs->blocks - 1);
}

void SetUpRoomCoordinate(int disp_room, float *pos)
{
    if (area_read_wrk.stat != AR_STAT_NO || disp_room == 0xff)
    {
        return;
    }

    if (room_addr_tbl[disp_room].near_sgd == NULL)
    {
        return;
    }

    CalcRoomCoord(room_addr_tbl[disp_room].near_sgd, pos);

    if (room_addr_tbl[disp_room].ss_sgd != NULL)
    {
        CalcRoomCoord(room_addr_tbl[disp_room].ss_sgd, pos);
    }

    if (room_addr_tbl[disp_room].sh_sgd != NULL)
    {
        CalcRoomCoord(room_addr_tbl[disp_room].sh_sgd, pos);
    }
}

void ChoudoPreRender(FURN_WRK* furn) {
    u_int* tmpModelp;
    u_int* lit_dat;
    int disp_chodo;
    int room_no;
    float grot;
    SgCOORDUNIT* cp;
    static SgLIGHT lights[3];
    static SgLIGHT plights[16];
    static SgLIGHT slights[16];
    sceVu0FVECTOR ambient;
    HeaderSection *hs;

    disp_chodo = furn->furn_no;

    if (disp_chodo >= 1000)
    {
        tmpModelp = door_addr_tbl[disp_chodo - 1000];
    }
    else
    {
        tmpModelp = furn_addr_tbl[disp_chodo];
    }

    if (tmpModelp == NULL)
    {
        return;
    }

    hs = (HeaderSection *)tmpModelp;

    cp = GetCoordP(hs);

    if ((int64_t)cp->matrix % 16) // check for sceVu0FMATRIX address alignment (should be aligned 16)
    {
        return;
    }

    if (abs((int64_t)cp->matrix - (int64_t)hs) <= 512) // matrix can't be too far from the header it's being used in ???
    {
        sceVu0RotMatrixX(cp->matrix, runit_mtx, PI);

        // I've seen this pattern often, I'm pretty sure it's a MACRO
        grot = furn->rotate[1] + PI > PI ? (furn->rotate[1] + PI) - PI2 : furn->rotate[1] + PI;

        sceVu0RotMatrixY(cp->matrix, cp->matrix, grot);
        sceVu0RotMatrixX(cp->matrix, cp->matrix, furn->rotate[0]);
        sceVu0RotMatrixZ(cp->matrix, cp->matrix, furn->rotate[2]);

        Vu0CopyVector(cp->matrix[3], furn->pos);
        cp->matrix[3][3] = 1.0f;

        CalcCoordinate(cp, hs->blocks - 1);

        room_no = furn->room_id;

        if (room_addr_tbl[room_no].near_sgd != NULL)
        {
            lit_dat = room_addr_tbl[room_no].lit_data;

            if (lit_dat != NULL)
            {
                SgReadLights(room_addr_tbl[room_no].near_sgd, lit_dat, ambient, lights, 3, plights, 16, slights, 16);
                SgSetAmbient(ambient);
                SgSetInfiniteLights(camera.zd, lights, lights[0].num);
                SgSetPointLights(plights, plights[0].num);
                SgSetSpotLights(slights, slights[0].num);
                SgResetPreRender((void *)hs);
                SgPreRenderDbgOff();
            }
        }
    }
}

void ChoudoPreRenderDual(FURN_WRK *furn)
{
    u_int *tmpModelp;
    u_int *lit_dat;
    int disp_chodo;
    int room_no;
    static SgLIGHT lights[3];
    static SgLIGHT plights[16];
    static SgLIGHT slights[16];
    sceVu0FVECTOR ambient;

    disp_chodo = furn->furn_no;

    if (disp_chodo < 1000)
    {
        return;
    }

    tmpModelp = door_addr_tbl[disp_chodo - 1000];

    if (tmpModelp == NULL)
    {
        return;
    }

    SgClearPreRender(tmpModelp, -1);
    ChoudoPreRender(furn);

    if (room_wrk.disp_no[0] == furn->room_id)
    {
        room_no = room_wrk.disp_no[1];
    }
    else
    {
        room_no = room_wrk.disp_no[0];
    }

    if (room_no != 0xff)
    {
        if (room_addr_tbl[room_no].near_sgd != NULL)
        {
            lit_dat = room_addr_tbl[room_no].lit_data;

            if (lit_dat != NULL)
            {
                SgReadLights(room_addr_tbl[room_no].near_sgd, lit_dat, ambient, lights, 3, plights, 16, slights, 16);
                SgSetAmbient(ambient);
                SgSetInfiniteLights(camera.zd, lights, lights[0].num);
                SgSetPointLights(plights, plights[0].num);
                SgSetSpotLights(slights, slights[0].num);
                SgPreRender(tmpModelp, -1);
            }
        }
    }
}

void SetPreRender(void *buf, void *light_buf)
{
    static SgLIGHT lights[3];
    static SgLIGHT plights[16];
    static SgLIGHT slights[16];
    SgCOORDUNIT *cp;
    int i;
    HeaderSection *hs;

    hs = (HeaderSection *)buf;
    cp = GetCoordP(hs);

    sceVu0UnitMatrix(cp[0].matrix);

    for (i = 0; i < hs->blocks - 1; i++)
    {
        cp[i].flg = 0;
    }

    for (i = 0; i < hs->blocks - 1; i++)
    {
        SetLWS(&cp[i], &camera);
    }

    lights[0].num = plights[0].num = slights[0].num = 0;

    if (light_buf == NULL)
    {
        SgReadLights(buf, NULL, room_ambient_light, lights, 3, plights, 16, slights, 16);
    }
    else
    {
        SgReadLights(buf, light_buf, room_ambient_light, lights, 3, plights, 16, slights, 16);
    }

    // Empty groups must also replace the previous room's lights.
    SgSetAmbient(room_ambient_light);
    SgSetInfiniteLights(camera.zd, lights, lights[0].num);
    SgSetPointLights(plights, plights[0].num);
    SgSetSpotLights(slights, slights[0].num);

    SgPreRender(buf, -1);

    cp[0].flg = 0;
}

void ScenePrerender()
{
    int i;
    int disp_room;
    int disp_model;
    u_int *tmpModelp;
    sceVu0FVECTOR ambient;
    static SgLIGHT lights;
    static SgLIGHT ilights[3];
    static SgLIGHT plights[16];
    static SgLIGHT slights[16];

    SgSetAmbient(room_ambient_light);
    SgSetInfiniteLights(camera.zd, room_pararell_light, room_pararell_light[0].num);
    SgSetPointLights(room_point_light, room_point_light[0].num);
    SgSetSpotLights(room_spot_light, room_spot_light[0].num);

    disp_room = room_wrk.disp_no[0];

    tmpModelp = disp_room < 64 ? room_addr_tbl[disp_room].near_sgd : NULL;

    if (tmpModelp != NULL)
    {

        SgResetPreRender(tmpModelp);

        tmpModelp = room_addr_tbl[disp_room].ss_sgd;

        if (tmpModelp != NULL)
        {

            SgResetPreRender(tmpModelp);
        }
    }

    for (i = 0; i < 60; i++)
    {
        disp_model = furn_wrk[i].furn_no;

        if (disp_model == 0xffff)
        {
            break;
        }

        if (disp_model >= 1000)
        {
            tmpModelp = door_addr_tbl[disp_model - 1000];
        }
        else
        {
            tmpModelp = furn_addr_tbl[disp_model];
        }

        if (tmpModelp != NULL && furn_wrk[i].room_id == disp_room)
        {

            SgResetPreRender(tmpModelp);
        }
    }

    disp_room = room_wrk.disp_no[1];

    if (disp_room >= 64)
    {
        return;
    }

    if (room_addr_tbl[disp_room].near_sgd != NULL || room_addr_tbl[disp_room].lit_data != NULL)
    {
        SgReadLights(room_addr_tbl[disp_room].near_sgd, room_addr_tbl[disp_room].lit_data, ambient, ilights, 3, plights, 16, slights, 16);
        SgSetAmbient(ambient);
        SgSetInfiniteLights(camera.zd, ilights, ilights[0].num);
        SgSetPointLights(plights, plights[0].num);
        SgSetSpotLights(slights, slights[0].num);
        SgResetPreRender(room_addr_tbl[disp_room].near_sgd);

        tmpModelp = room_addr_tbl[disp_room].ss_sgd;

        if (tmpModelp != NULL)
        {
            SgResetPreRender(tmpModelp);
        }

        for (i = 0; i < 60; i++)
        {
            disp_model = furn_wrk[i].furn_no;

            if (disp_model == 0xffff)
            {
                break;
            }

            if (disp_model < 1000)
            {
                tmpModelp = furn_addr_tbl[disp_model];

                if (tmpModelp != NULL && furn_wrk[i].room_id == disp_room)
                {
                    SgResetPreRender(tmpModelp);
                }
            }
        }
    }
}

void RequestBlackWhiteMode()
{
    if (loadbw_flg != 0)
    {
        return;
    }

    dbg_wrk.black_white = 1;

    SetBlackWhiteCLUT();

    if (realtime_scene_flg != 0)
    {
        SceneScenePrerender();
    }
    else
    {
        ScenePrerender();
    }

    SetPlyrClut(loadbw_flg);
}

void CancelBlackWhiteMode()
{
    if (loadbw_flg == 0)
    {
        return;
    }

    dbg_wrk.black_white = 0;

    ClearBlackWhiteCLUT();

    if (realtime_scene_flg != 0)
    {
        SceneScenePrerender();
    }
    else
    {
        ScenePrerender();
    }

    SetPlyrClut(loadbw_flg);
}

void SetEnvironment()
{
#ifdef __vita__
    return;
#else
    qword *base;

    base = getObjWrk() + 1;

    base[0][0] = (int)(SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 10) >>  0); // first half
    base[0][1] = (int)(SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 10) >> 32); // second half
    base[0][2] = 0 \
        | SCE_GIF_PACKED_AD << (0 * 4)
        | SCE_GIF_PACKED_AD << (1 * 4)
        | SCE_GIF_PACKED_AD << (2 * 4)
        | SCE_GIF_PACKED_AD << (3 * 4)
        | SCE_GIF_PACKED_AD << (4 * 4)
        | SCE_GIF_PACKED_AD << (5 * 4)
        | SCE_GIF_PACKED_AD << (6 * 4)
        | SCE_GIF_PACKED_AD << (7 * 4);
    base[0][3] = 0 \
        | SCE_GIF_PACKED_AD << (0 * 4)
        | SCE_GIF_PACKED_AD << (1 * 4);

    base[1][2] = SCE_GS_TEXFLUSH;

    base[2][2] = SCE_GS_ALPHA_1;
    base[2][0] = (int)(SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0x40) >>  0); // first half
    base[2][1] = (int)(SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0x40) >> 32); // second half

    base[3][2] = SCE_GS_TEX1_1;
    *(long long *)base[3] = SCE_GS_SET_TEX1_1(0, 0, SCE_GS_LINEAR, SCE_GS_LINEAR, 0, 0, 0);

    base[4][2] = SCE_GS_CLAMP_1;
    base[4][0] = (int)(SCE_GS_SET_CLAMP_1(SCE_GS_REPEAT, SCE_GS_REPEAT, 0, 0, 0, 0) >>  0); // first half
    base[4][1] = (int)(SCE_GS_SET_CLAMP_1(SCE_GS_REPEAT, SCE_GS_REPEAT, 0, 0, 0, 0) >> 32); // second half

    base[5][2] = SCE_GS_TEST_1;
    base[5][0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GEQUAL, 1, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);

    base[6][2] = SCE_GS_SCISSOR_1;
    *(long long *)base[6] = *(long long *)&pdrawenv->scissor1;

    base[7][2] = SCE_GS_ZBUF_1;
    *(long long *)base[7] = *(long long *)&pdrawenv->zbuf1;

    base[8][2] = SCE_GS_FRAME_1;
    *(long long *)base[8] = *(long long *)&pdrawenv->frame1;

    base[9][2] = SCE_GS_XYOFFSET_1;
    *(long long *)base[9] = *(long long *)&pdrawenv->xyoffset1;

    base[10][2] = SCE_GS_DTHE;
    base[10][0] = SCE_GS_SET_DTHE(0);

    AppendDmaBufferFromEndAddress(base + 11);
#endif
}

void SetEnvironment2()
{
#ifdef __vita__
    return;
#else
    qword *base;

    base = getObjWrk() + 1;

    base[0][0] = (int)(SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 10) >>  0); // first half
    base[0][1] = (int)(SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 10) >> 32); // second half
    base[0][2] = 0 \
        | SCE_GIF_PACKED_AD << (0 * 4)
        | SCE_GIF_PACKED_AD << (1 * 4)
        | SCE_GIF_PACKED_AD << (2 * 4)
        | SCE_GIF_PACKED_AD << (3 * 4)
        | SCE_GIF_PACKED_AD << (4 * 4)
        | SCE_GIF_PACKED_AD << (5 * 4)
        | SCE_GIF_PACKED_AD << (6 * 4)
        | SCE_GIF_PACKED_AD << (7 * 4);
    base[0][3] = 0 \
        | SCE_GIF_PACKED_AD << (0 * 4)
        | SCE_GIF_PACKED_AD << (1 * 4);

    base[1][2] = SCE_GS_TEXFLUSH;

    base[2][2] = SCE_GS_ALPHA_1;
    base[2][0] = (int)(SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0x40) >>  0); // first half
    base[2][1] = (int)(SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0x40) >> 32); // second half

    base[3][2] = SCE_GS_TEX1_1;
    *(long long *)base[3] = SCE_GS_SET_TEX1_1(0, 0, SCE_GS_LINEAR, SCE_GS_LINEAR, 0, 0, 0);

    base[4][2] = SCE_GS_CLAMP_1;
    base[4][0] = (int)(SCE_GS_SET_CLAMP_1(SCE_GS_REPEAT, SCE_GS_REPEAT, 0, 0, 0, 0) >>  0); // first half
    base[4][1] = (int)(SCE_GS_SET_CLAMP_1(SCE_GS_REPEAT, SCE_GS_REPEAT, 0, 0, 0, 0) >> 32); // second half

    base[5][2] = SCE_GS_TEST_1;
    base[5][0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GEQUAL, 1, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);

    base[6][2] = SCE_GS_SCISSOR_1;
    *(long long *)base[6] = *(long long *)&pdrawenv->scissor1;

    base[7][2] = SCE_GS_ZBUF_1;
    *(long long *)base[7] = *(long long *)&pdrawenv->zbuf1;

    base[8][2] = SCE_GS_FRAME_1;
    *(long long *)base[8] = *(long long *)&pdrawenv->frame1;

    base[9][2] = SCE_GS_XYOFFSET_1;
    *(long long *)base[9] = *(long long *)&pdrawenv->xyoffset1;

    base[10][2] = SCE_GS_DTHE;
    base[10][0] = SCE_GS_SET_DTHE(0);

    AppendDmaBufferFromEndAddress(base + 11);
#endif
}

void ClearFrame()
{
    dword *base;

    base = (dword *)SgGetWorkBase();

    base[0][0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 6, SCE_GIF_PACKED, 4);
    base[0][1] = 0 \
        | SCE_GS_RGBAQ << (4 * 0)
        | SCE_GS_XYZF2 << (4 * 1)
        | SCE_GS_RGBAQ << (4 * 2)
        | SCE_GS_XYZF2 << (4 * 3);

    base++;

    // SCE_GS_RGBAQ
    ((qword *)base)[0][0] = 0x80;
    ((qword *)base)[0][1] = 0;
    ((qword *)base)[0][2] = 0;
    ((qword *)base)[0][3] = 0x80;

    // SCE_GS_XYZF2
    ((qword *)base)[1][0] = GS_X_COORD(0);
    ((qword *)base)[1][1] = GS_Y_COORD(0);
    ((qword *)base)[1][2] = 0x3a980;
    ((qword *)base)[1][3] = 0;

    base += 2;

    // SCE_GS_RGBAQ
    ((qword *)base)[0][0] = 0x80;
    ((qword *)base)[0][1] = 0;
    ((qword *)base)[0][2] = 0;
    ((qword *)base)[0][3] = 0x80;

    // SCE_GS_XYZF2
    ((qword *)base)[1][0] = GS_X_COORD(SCR_WIDTH);
    ((qword *)base)[1][1] = GS_Y_COORD(SCR_HEIGHT);
    ((qword *)base)[1][2] = 0x3a980;
    ((qword *)base)[1][3] = 0;

    base += 2;

    SgSetWorkBase((qword *)base);
}

void SetLWS(SgCOORDUNIT *cp, SgCAMERA *camera)
{
    if (cp->flg != 0)
    {
        return;
    }

    if (cp->parent == 0)
    {
        sceVu0CopyMatrix(cp->lwmtx, cp->matrix);
    }
    else
    {
        SgCOORDUNIT *parent = GetCoordPParent(cp);
        SetLWS(parent, camera);
        sceVu0MulMatrix(cp->lwmtx, parent->lwmtx, cp->matrix);
    }

#ifndef __vita__
    // Vita skinning and culling use lwmtx directly. Keep the workm field
    // in the on-disc coordinate layout, but skip the legacy GS projection.
    sceVu0MulMatrix(cp->workm, camera->ws, cp->lwmtx);
#endif
    cp->flg = 1;
}

template<bool reuse_siblings>
static void CalcCoordinateImpl(SgCOORDUNIT *cp, int blocks)
{
    MIKUPAN_PERF_SCOPE(PERF_SECT_COORD_CALC);
    int i;

    for (i = 0; i < blocks; i++)
    {
        cp[i].flg = 0;
    }

    for (i = 0; i < blocks; i++)
    {
        SetLWS(&cp[i], &camera);
#if defined(__vita__) && (defined(__ARM_NEON__) || defined(__ARM_NEON))
        // The first sibling resolved its parent, even for forward links.
        // Equal local matrices under that same parent give bit-identical
        // world matrices. No data survives this sequence of siblings.
        if (reuse_siblings && i + 1 < blocks && !cp[i + 1].flg && cp[i].parent == cp[i + 1].parent)
        {
            const int parent = cp[i].parent;
            const auto local = vld1q_u8_x4((const uint8_t *)cp[i].matrix);
            const auto world = vld1q_u8_x4((const uint8_t *)cp[i].lwmtx);
            do
            {
                const auto next = vld1q_u8_x4((const uint8_t *)cp[i + 1].matrix);
                uint8x16_t diff = veorq_u8(local.val[0], next.val[0]);
                for (int j = 1; j < 4; ++j)
                    diff = vorrq_u8(diff, veorq_u8(local.val[j], next.val[j]));
                const auto bits = vreinterpret_u32_u8(vorr_u8(vget_low_u8(diff), vget_high_u8(diff)));
                if (vget_lane_u32(vpmax_u32(bits, bits), 0))
                    break;
                ++i;
                vst1q_u8_x4((uint8_t *)cp[i].lwmtx, world);
                cp[i].flg = 1;
            } while (i + 1 < blocks && !cp[i + 1].flg && cp[i + 1].parent == parent);
        }
#endif
    }
}

void CalcCoordinate(SgCOORDUNIT *cp, int blocks)
{
    CalcCoordinateImpl<false>(cp, blocks);
}

// Only full pose passes. A sibling shares the resolved parent address and
// all 64 local bytes. Cloth and attachments still get independent outputs.
static inline void CalcCharacterCoordinate(SgCOORDUNIT *cp, int blocks)
{
    CalcCoordinateImpl<true>(cp, blocks);
}

static inline void CalcFurnitureCoordinate(SgCOORDUNIT *cp, int blocks)
{
#ifdef __vita__
    if (blocks == 0)
    {
        return;
    }

    if (blocks == 1 && cp[0].parent == 0)
    {
        sceVu0CopyMatrix(cp[0].lwmtx, cp[0].matrix);
        cp[0].flg = 1;
        return;
    }
#endif

    CalcCoordinate(cp, blocks);
}

#ifdef __vita__
/* Input pass for motPlayerActCtrl(): it only reads the root position (event
 * look-at), the bone-5 chain (neck target and the inverse kinematics parents)
 * and the bone-13 frame (neck direction). SetLWS resolves each bone from its
 * own parent chain, so propagating just those chains is bit-identical to the
 * full pass for every bone the action control can read. */
static void CalcPlayerActInputCoordinate(SgCOORDUNIT *cp, int blocks)
{
    int i;

    for (i = 0; i < blocks; i++)
    {
        cp[i].flg = 0;
    }

    if (blocks > 0)
    {
        SetLWS(&cp[0], &camera);
    }

    if (blocks > 5)
    {
        SetLWS(&cp[5], &camera);
    }

    if (blocks > 13)
    {
        SetLWS(&cp[13], &camera);
    }
}
#endif

void CopyCoordinate(SgCOORDUNIT *dcp, SgCOORDUNIT *scp, int blocks)
{
    int i;

    for (i = 0; i < blocks; i++)
    {
        dcp[i] = scp[i];
    }
}

char* appendchar(char *dest, char *source, char *append)
{
    strcpy(dest, source);
    strcat(dest, append);

    return dest;
}

void SetUnitMatrix(u_int *pmodel)
{
    HeaderSection *hs;
    SgCOORDUNIT *cp;
    int i;

    hs = (HeaderSection*)pmodel;

    cp = GetCoordP(hs);

    for (i = 0; i < (hs->blocks - 1); i++)
    {
        sceVu0UnitMatrix(cp[i].matrix);
    }
}

void InitializeRoom(RMDL_ADDR *room_tbl)
{
    u_int pack_num;
    u_int *prim;

    prim = room_tbl->pk2;

    pack_num = prim[0];
    prim = &prim[4];

    room_tbl->near_sgd = &prim[4];
    prim = &prim[0] + (prim[0] / 4 + 4);

    room_tbl->far_sgd = &prim[4];
    prim = &prim[0] + (prim[0] / 4 + 4);

    if (pack_num == 4)
    {
        room_tbl->ss_sgd = &prim[4];
        prim = &prim[0] + (prim[0] / 4 + 4);

        room_tbl->sh_sgd = &prim[4];
    }
    else
    {
        room_tbl->ss_sgd = NULL;
        room_tbl->sh_sgd = NULL;
    }

    SgMapUnit(room_tbl->near_sgd, true);
    SgMapUnit(room_tbl->far_sgd);
    SgMapUnit(room_tbl->lit_data);

    room_tbl->far_sgd[2] = room_tbl->near_sgd[2];

    SetPreRender(room_tbl->near_sgd, room_tbl->lit_data);

    if (CheckMirrorModel(room_tbl->near_sgd) != 0)
    {
        ((char *)room_tbl->near_sgd)[5] |= 2;
    }

    if (room_tbl->ss_sgd != NULL)
    {
        SgMapUnit(room_tbl->ss_sgd, true);
        SetPreRender(room_tbl->ss_sgd, room_tbl->lit_data);
    }

    if (room_tbl->sh_sgd != NULL)
    {
        SgMapUnit(room_tbl->sh_sgd);
    }
}

void gra3dInitFirst()
{
    sceDmaChan *d1;

    sceVu0UnitMatrix(runit_mtx);

    runit_mtx[0][0] = 25.0f;
    runit_mtx[1][1] = 25.0f;
    runit_mtx[2][2] = 25.0f;

    SgSetPacketBuffer(MikuPan_GetHostPointer(OBJ_WRK_ADDRESS), 0x17830, tag_buffer, 0x1800);
    SgSetVNBuffer((sceVu0FVECTOR *)MikuPan_GetHostPointer(VNBufferAddress), 4000);

    SgInit3D();
    objInit();

    d1 = sceDmaGetChan(1);
    d1->chcr.TTE = 1;

    sceDmaSync(d1, 0, 0);
    sceDmaSend(d1, &dma);
}

int64_t PlayerModelInit()
{
    int i;
    u_int *tmpp;
    u_int *p;

    tmpp = (u_int *)MikuPan_GetHostAddress(PLYR_FILE_ADDRESS);

    pmanmodel[0] = &tmpp[0];
    pmanmpk[0] = &tmpp[0];

    tmpp = &tmpp[4];

    i = 0;

    while (tmpp[0] - 1 < 0x7fffffff)
    {
        p = &tmpp[4];

        if (i == 0)
        {
            pgirlbase = p;
        }

        i++;

        SgMapUnit(p);

        tmpp += tmpp[0] / 4 + 4;
    }

    return (int64_t)tmpp;
}

int64_t PlayerAccessoryInit(int64_t addr)
{
    int i;
    u_int *tmpp;

    tmpp = (u_int *)addr;
    tmpp = &tmpp[4];

    i = 0;

    while (tmpp[0] - 1 < 0x7fffffff)
    {
        if (i < 2)
        {
            pgirlacs[i] = &tmpp[4];

            SgMapUnit(&tmpp[4], true);

            tmpp += tmpp[0] / 4 + 4;
        }
        else
        {
            ShadowForgetPlayerCaster();
            pgirlshadow = &tmpp[4];

            SgMapUnit(&tmpp[4]);

            tmpp += tmpp[0] / 4 + 4;

            pgirlshadow[2] = pgirlbase[2];
        }

        i++;
    }

    item_addr_tbl[1] = pgirlacs[1];

    return (int64_t)tmpp;
}

int64_t SGDLoadInit(u_int *addr, int size)
{
    ShadowForgetPlayerCaster();
    pgirlshadow = addr;

    SgMapUnit(addr);

    pgirlshadow[2] = pgirlbase[2];

    addr += (size + 16) / 4;

    return (int64_t)addr;
}

void gra3dInit()
{
    int i;

    for (i = 0; i < 64; i++)
    {
        if (fog_param[i][1] == 0.0f)
        {
            fog_param[i][0] = 0.0f;
            fog_param[i][1] = 255.0f;
            fog_param[i][2] = 1000.0f;
            fog_param[i][3] = 10000.0f;

            fog_rgb[i][0] = 35.0f;
            fog_rgb[i][1] = 35.0f;
            fog_rgb[i][2] = 35.0f;
        }
    }
}

void Init3D()
{
    SgInit3D();

    objInit();

    InitialDmaBuffer();

    SetShadowFundamentScale(1000);
}

void SetDefaultLightPower(float pow)
{
    lights[4].diffuse[0] = pow;
    lights[4].diffuse[1] = pow;
    lights[4].diffuse[2] = pow;
    lights[4].diffuse[3] = 255.0f;

    lights[4].specular[0] = pow;
    lights[4].specular[1] = pow;
    lights[4].specular[2] = pow;
    lights[4].specular[3] = 255.0f;

    lights[4].ambient[0] = pow;
    lights[4].ambient[1] = pow;
    lights[4].ambient[2] = pow;
    lights[4].ambient[3] = 0.0f;
}

void RequestSpirit(int no, int swch)
{
    ene_display[no] = swch;
}

void InitRequestSpirit()
{
    u_int i;

    for (i = 0; i < 4; i++)
    {
        ene_display[i] = 0;
    }
}

void RequestFly(int no, int swch)
{
    fly_display[no] = swch;
}

void InitRequestFly()
{
    u_int i;

    for (i = 0; i < 3; i++)
    {
        fly_display[i] = 0;
    }
}

void SetSgSpotLight(SPOT_WRK *spot, SgLIGHT *plight)
{
    Vu0CopyVector(spot->pos, plight->pos);
    Vu0CopyVector(spot->direction, plight->direction);
    Vu0CopyVector(spot->diffuse, plight->diffuse);

    spot->intens = plight->intens;
    spot->power = plight->power;
}

void SetMyLight(LIGHT_PACK *light_pack, float *eyevec)
{
    int i;
    int num;
    static SgLIGHT parallel[6];
    static SgLIGHT point[6];
    static SgLIGHT spot[6];

    MikuPan_SetupAmbientLighting(light_pack, eyevec);

    SgSetAmbient(light_pack->ambient);

    num = light_pack->parallel_num;

    if (num > 3)
    {
        num = 3;
    }

    for (i = 0; i < 3; i++)
    {
        Vu0ZeroVector(parallel[i].diffuse);
        Vu0ZeroVector(parallel[i].specular);
        Vu0ZeroVector(parallel[i].ambient);
    }

    for (i = 0; i < num; i++)
    {
        Vu0CopyVector(parallel[i].direction, light_pack->parallel[i].direction);
        Vu0CopyVector(parallel[i].diffuse, light_pack->parallel[i].diffuse);
        Vu0CopyVector(parallel[i].specular, parallel[i].diffuse);

        parallel[i].Enable = 0;
    }

    SgSetInfiniteLights(eyevec, parallel, num);

    num = light_pack->point_num;

    if (num > 3)
    {
        num = 3;
    }

    for (i = 0; i < num; i++)
    {
        Vu0CopyVector(point[i].pos, light_pack->point[i].pos);
        Vu0CopyVector(point[i].diffuse, light_pack->point[i].diffuse);
        Vu0CopyVector(point[i].specular, point[i].diffuse);

        point[i].power = light_pack->point[i].power;
        point[i].Enable = 0;
        point[i].SEnable = 0;
    }

    SgSetPointLights(point, num);

    num = light_pack->spot_num;

    if (num > 3)
    {
        num = 3;
    }

    for (i = 0; i < num; i++)
    {
        Vu0CopyVector(spot[i].pos, light_pack->spot[i].pos);
        Vu0CopyVector(spot[i].direction, light_pack->spot[i].direction);
        Vu0CopyVector(spot[i].diffuse, light_pack->spot[i].diffuse);
        Vu0CopyVector(spot[i].specular, spot[i].diffuse);

        spot[i].intens = light_pack->spot[i].intens;
        spot[i].power = light_pack->spot[i].power;
        spot[i].Enable = 0;
        spot[i].SEnable = 0;
    }

    SgSetSpotLights(spot, num);
}

void TransMyLight(LIGHT_PACK *dest_pack, LIGHT_PACK *light_pack, sceVu0FVECTOR pos)
{
    int i;
    int j;
    int k;
    int num;
    int nbuf[9];
    int stocks;
    sceVu0FVECTOR subvec;
    sceVu0FVECTOR mulvec;
    sceVu0FVECTOR dirbuf[9];
    sceVu0FVECTOR difbuf[9];
    float len;
    float lenbuf[9];

    stocks = 0;

    num = light_pack->parallel_num > 3 ? 3 : light_pack->parallel_num;  // need to call this twice to fix stack allocation order !!
    num = light_pack->parallel_num > 3 ? 3 : light_pack->parallel_num;

    if (num != 0)
    {
        for (i = 0; i < num; i++)
        {
            Vu0CopyVector(difbuf[stocks],  light_pack->parallel[i].diffuse);
            Vu0CopyVector(dirbuf[stocks],  light_pack->parallel[i].direction);

            nbuf[stocks] = stocks;
            lenbuf[stocks] = difbuf[stocks][0] + difbuf[stocks][1] + difbuf[stocks][2];

            stocks++;
        }
    }

    num = light_pack->point_num > 3 ? 3 : light_pack->point_num;

    if (num != 0)
    {
        for (i = 0; i < num; i++)
        {
            sceVu0SubVector(subvec, light_pack->point[i].pos, pos);
            sceVu0MulVector(mulvec, subvec, subvec);

            const float distance = SgSqrtf(mulvec[0] + mulvec[1] + mulvec[2]);
            len = distance > 0.0f ? light_pack->point[i].power / distance : 0.0f;

            sceVu0ScaleVector(difbuf[stocks], light_pack->point[i].diffuse, len * 6.0f);
            Vu0CopyVector(dirbuf[stocks],  subvec);

            nbuf[stocks] = stocks;
            lenbuf[stocks] = difbuf[stocks][0] + difbuf[stocks][1] + difbuf[stocks][2];

            stocks++;
        }
    }

    num = light_pack->spot_num > 3 ? 3 : light_pack->spot_num;

    for (i = 0; i < num; i++)
    {
        sceVu0SubVector(subvec, light_pack->spot[i].pos, pos);
        sceVu0MulVector(mulvec, subvec, subvec);

        const float distance = SgSqrtf(mulvec[0] + mulvec[1] + mulvec[2]);
        len = distance > 0.0f ? light_pack->spot[i].power / distance : 0.0f;

        sceVu0ScaleVector(difbuf[stocks], light_pack->spot[i].diffuse, len * 0.25f);
        Vu0CopyVector(dirbuf[stocks], light_pack->spot[i].direction);

        nbuf[stocks] = stocks;
        lenbuf[stocks] = difbuf[stocks][0] + difbuf[stocks][1] + difbuf[stocks][2];

        stocks++;
    }

    for (j = 0; j < stocks - 1; j++)
    {
        for (i = j + 1; i < stocks; i++)
        {
            if (lenbuf[j] < lenbuf[i])
            {
                float f;

                f = lenbuf[j];
                lenbuf[j] = lenbuf[i];
                lenbuf[i] = f;

                k = nbuf[j];
                nbuf[j] = nbuf[i];
                nbuf[i] = k;
            }
        }
    }

    dest_pack->spot_num = 0;
    dest_pack->point_num = 0;

    if (stocks > 3)
    {
        int dest_num;
        int source_num;
        float ad;
        float as;
        float total;
        sceVu0FVECTOR ld;
        sceVu0FVECTOR ls;

        dest_num = nbuf[2];
        source_num = nbuf[3];

        total = lenbuf[2] + lenbuf[3];
        // A pair of dark lights has no blend ratio. Keep the third
        // direction instead of feeding NaNs to the character normalizer.
        ad = total != 0.0f ? lenbuf[2] / total : 1.0f;
        as = total != 0.0f ? lenbuf[3] / total : 0.0f;

        sceVu0ScaleVector(ld, difbuf[dest_num], ad);
        sceVu0ScaleVector(ls, difbuf[source_num], as);
        Vu0AddVector(difbuf[dest_num], ld, ls);

        sceVu0ScaleVector(ld, dirbuf[dest_num], ad);
        sceVu0ScaleVector(ls, dirbuf[source_num], as);
        Vu0AddVector(dirbuf[dest_num], ld, ls);

        stocks = 3;
    }

    for (i = 0; i < stocks; i++)
    {
        Vu0CopyVector(dest_pack->parallel[i].diffuse,  difbuf[nbuf[i]]);
        _NormalizeVector(dest_pack->parallel[i].direction, dirbuf[nbuf[i]]);
    }

    dest_pack->parallel_num = stocks;
}

void CalcReflectLight()
{
    SPOT_WRK *psp;
    sceVu0FVECTOR cdir;
    sceVu0FVECTOR sdirection;
    sceVu0FVECTOR ipos;
    float ip;
    float ip2;
    float intens;
    float len;

    if (mir_reflect_flg != 0 || mirror_points < 4 || room_wrk.mylight[0].spot_num <= 0)
    {
        return;
    }

    psp = &room_wrk.mylight[0].spot[0];

    Vu0SubVector(cdir, psp->pos, mir_center);

    len = SgSqrtf(cdir[0] * cdir[0] + cdir[1] * cdir[1] + cdir[2] * cdir[2]);

    _NormalizeVector(cdir, cdir);
    _NormalizeVector(sdirection, psp->direction);

    ip = sceVu0InnerProduct(cdir, sdirection);
    ip2 = sceVu0InnerProduct(sdirection, mir_norm);

    if (ip < 0.0f || ip2 < 0.1f)
    {
        return;
    }

    if ((psp->intens > ip && len > 600.0f) || len > 2200.0f)
    {
        return;
    }

    intens = psp->intens;

    if (1500.0f < len)
    {
        ip2 *= (2200.0f - len) / 700.0f;
    }

    mir_reflect_flg = 1;

    Vu0SubVector(ipos, psp->pos, psp->direction);
    Vu0LoadMatrix(mir_mtx);
    Vu0ApplyVectorInline(mir_reflect_spot.pos, psp->pos);
    Vu0ApplyVectorInline(mir_reflect_spot.direction, ipos);
    Vu0SubVector(mir_reflect_spot.direction, mir_reflect_spot.pos, mir_reflect_spot.direction);

    Vu0CopyVector(mir_reflect_spot.diffuse, psp->diffuse);

    mir_reflect_spot.intens = intens;
    mir_reflect_spot.power = psp->power * ip2;
}

void AppendReflectLight(LIGHT_PACK *light_pack)
{
    if (mir_reflect_flg != 0)
    {
        light_pack->spot[light_pack->spot_num] = mir_reflect_spot;

        light_pack->spot_num++;
    }
}

void DeleteReflectLight(LIGHT_PACK *light_pack)
{
    if (mir_reflect_flg != 0)
    {
        light_pack->spot_num--;
    }
}
void SetMyLightObj(LIGHT_PACK *trans_pack, LIGHT_PACK *light_pack, float *cam_zd, float *pos)
{
    int old_parallel_num = light_pack->parallel_num;
    int old_spot_num = light_pack->spot_num;
    int old_point_num = light_pack->point_num;

    if (old_spot_num >= 0 && old_spot_num < 3)
    {
        AppendReflectLight(light_pack);
    }

    TransMyLight(trans_pack, light_pack, pos);
    SetMyLight(trans_pack, cam_zd);

    if (old_spot_num >= 0 && old_spot_num < 3)
    {
        DeleteReflectLight(light_pack);
    }

    light_pack->parallel_num = old_parallel_num;
    light_pack->spot_num = old_spot_num;
    light_pack->point_num = old_point_num;
}

void SetMyLightRoom(LIGHT_PACK *light_pack, float *eyevec)
{
    int old_spot_num;

    old_spot_num = light_pack->spot_num >= 0 && light_pack->spot_num < 3;

    if (old_spot_num != 0)
    {
        AppendReflectLight(light_pack);
    }

    SetMyLight(light_pack, eyevec);

    if (old_spot_num != 0)
    {
        DeleteReflectLight(light_pack);
    }
}

void SceneSortUnit()
{
    search_num2 = 0;
    search_num = 0;

    CalcReflectLight();
    DrawRoom(mir_room_workno);
#ifdef __vita__
    MikuPan_SgFinishAsyncWeightedSkin();
    if (!mikupan_hidden_game_tick) GrainTrySubmit();
#endif
    DrawFurniture(room_wrk.disp_no[mir_room_workno]);
    DrawGirl(1);
    SetMyLight(room_wrk.mylight, GetCurrentCameraZDir());
}

static void SceneSortRoomBackgroundUnit()
{
    search_num2 = 0;
    search_num = 0;

    CalcReflectLight();
    DrawRoom(mir_room_workno);
#ifdef __vita__
    MikuPan_SgFinishAsyncWeightedSkin();
#endif
    DrawFurniture(room_wrk.disp_no[mir_room_workno]);

    SetMyLight(room_wrk.mylight, GetCurrentCameraZDir());
}

static void Gra3dDrawMirrorRooms(SgCAMERA *render_camera, void (*render_func)())
{
    int disp_room;
    int draw_source_token;
    const int saved_slot = mir_room_workno;

    if (render_camera == NULL || render_func == NULL)
    {
        return;
    }

    map_wrk.mirror_flg = 0;
    mir_reflect_flg = 0;

    disp_room = room_wrk.disp_no[0];

    if (
        disp_room != 0xff &&
        room_addr_tbl[disp_room].near_sgd != NULL &&
        ((HeaderSection *)room_addr_tbl[disp_room].near_sgd)->kind & 2 &&
        disp3d_mirror != 0
    )
    {
        if (Gra3dHiddenVisualTick())
        {
            if (disp_room != R008_KAIROU || !(plyr_wrk.move_box.pos[1] > -300.0f))
            {
                map_wrk.mirror_flg = 1;
            }
        }
        else
        {
            SetWScissorBox(disp_room);

            if (disp_room != R008_KAIROU || !(plyr_wrk.move_box.pos[1] > -300.0f))
            {
                mir_room_workno = 0;
                draw_source_token = MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_MIRROR_PASS, disp_room, 0);
                MirrorDraw(render_camera, room_addr_tbl[disp_room].near_sgd, render_func);
                mir_room_workno = saved_slot;
                MikuPan_DrawSourcePop(draw_source_token);

                map_wrk.mirror_flg = 1;

                CalcReflectLight();
            }

            ReSetWScissorBox();
        }
    }

    disp_room = room_wrk.disp_no[1];

    if (
        disp_room != 0xff &&
        room_addr_tbl[disp_room].near_sgd != NULL &&
        ((HeaderSection *)room_addr_tbl[disp_room].near_sgd)->kind & 2 &&
        disp_room != RO26_OYASHIRO &&
        disp3d_mirror != 0
    )
    {
        if (Gra3dHiddenVisualTick())
        {
            map_wrk.mirror_flg = 1;
        }
        else
        {
            draw_source_token = MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_MIRROR_PASS, disp_room, 1);
            mir_room_workno = 1;
            MirrorDraw(render_camera, room_addr_tbl[disp_room].near_sgd, render_func);
            mir_room_workno = saved_slot;
            MikuPan_DrawSourcePop(draw_source_token);

            map_wrk.mirror_flg = 1;

            CalcReflectLight();
        }
    }
}

void Kagu027Control(void *sgd_top)
{
    static float trans_rate = 128.0f;
    static float trans_added = -0.035555556; // ~ -8.0f/225.0f
    TextureAnimation *pta;
    SgMaterial *matp;
    u_int *phead;
    HeaderSection *hs;

    pta = (TextureAnimation *)GetTextureAnimation(sgd_top);

    if (pta != NULL && pta->AnmON == 0)
    {
        pta->AnmON = 1;
        pta->AnmLoop = 1;
        pta->AnmStep = 8;
        pta->AnmCnt = 0;
    }

    hs = (HeaderSection *)sgd_top;

    //matp = hs->matp;
    //phead = hs->phead;

    matp = GetMatP(hs);
    phead = GetPHead(hs);

    while ((int64_t)matp < (int64_t)phead)
    {
        if (strncmp("sha_", matp->name, 4) == 0)
        {
            matp->Diffuse[3] = trans_rate;
            ++MikuPan_SgLightEpoch;
        }

        matp++;
    }
}

static u_char bak_cam_door_or = 0;
static int locked_fog_room_no = -1;
static u_char fog_lock = 0;

void MakeDebugValue()
{
    disp3d_all = dbg_wrk.disp_3d_all;
    disp3d_room = dbg_wrk.disp_3d_room != 0 && disp3d_room_req != 0;
    disp3d_furn = dbg_wrk.disp_3d_furn != 0 && disp3d_furn_req != 0;
    disp3d_girl = dbg_wrk.disp_3d_girl;
    disp3d_enemy = dbg_wrk.disp_3d_enemy;
    disp3d_girl_shadow = dbg_wrk.disp_3d_girl_shadow;
    disp3d_room_shadow = dbg_wrk.disp_3d_room_shadow;
    disp3d_mirror = dbg_wrk.disp_3d_mirror;
    disp3d_2ddraw = dbg_wrk.disp_3d_2ddraw;

    if (dbg_wrk.black_white != 0)
    {
        if (loadbw_flg == 0)
        {
            RequestBlackWhiteMode();
        }

        if (dbg_wrk.black_white != 0)
        {
            return;
        }
    }

    if (loadbw_flg == 0)
    {
        return;
    }

    CancelBlackWhiteMode();
}

void AppendSearchModel(void *sgd_top, int room_no)
{
    if (room_no == room_wrk.disp_no[0])
    {
        if (search_num < 15)
        {
            ssearch_models[search_num] = (u_int *)sgd_top;
            search_num++;
        }
    }
    else
    {
        if (search_num2 < 15)
        {
            ssearch_models2[search_num2++] = (u_int *)sgd_top;
        }
    }
}

static inline void SortRoomModel(void *model)
{
#ifdef __vita__
    // On a hidden gameplay tick no preset mesh or material consumes the
    // intermediate transforms. The debug overlay still draws before culling.
    const bool batch = !SgShouldPrepareMesh() && !MikuPan_IsBoundingBoxRendering();
    if (batch)
        MikuPan_SetRoomTransformBatch(true);
#endif
    SgSortUnitP(model, -1);
#ifdef __vita__
    if (batch)
        MikuPan_SetRoomTransformBatch(false);
#endif
}

void DrawOneRoom(int no)
{
    int disp_room;
    void *mdl_addr;
    SgCOORDUNIT *cp;
    HeaderSection *hs;
    int draw_source_token;

    disp_room = room_wrk.disp_no[no];
    if (disp_room == 0xff)
    {
        return;
    }

    mdl_addr = room_addr_tbl[disp_room].near_sgd;
    hs = (HeaderSection *)mdl_addr;

    if (hs == NULL || hs->VersionID != 0x1050)
    {
        return;
    }

    cp = GetCoordP(hs);

    if (cp->flg == 0)
    {
        SetUpRoomCoordinate(disp_room, room_wrk.pos[no]);
    }

    Vu0CopyVector(room_wrk.mylight[no].ambient, room_ambient_light);

    if (Gra3dHiddenVisualTick())
    {
        /* Keep block-0 texture animation & TRI2 streaming advancing at 60 Hz;
         * SgSortUnitP skips blocks 1..N when !SgShouldPrepareMesh(). */
        SgSortUnitP(mdl_addr, -1);
        return;
    }

    SetMyLightRoom(&room_wrk.mylight[no], GetCurrentCameraZDir());
    draw_source_token = MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_ROOM_NEAR, disp_room, no);
    SortRoomModel(mdl_addr);
    AppendSearchModel(mdl_addr, disp_room);
    MikuPan_DrawSourcePop(draw_source_token);

    mdl_addr = room_addr_tbl[disp_room].ss_sgd;

    if (mdl_addr != NULL)
    {
        draw_source_token = MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_ROOM_SS, disp_room, no);
        SortRoomModel(mdl_addr);
        AppendSearchModel(mdl_addr, disp_room);
        MikuPan_DrawSourcePop(draw_source_token);
    }
}

void DrawRoom(int disp_no)
{
    int j;

    if (disp3d_room == 0)
    {
        return;
    }

    if (disp_no == -1)
    {
        for (j = 1; j >= 0; j--)
        {
            DrawOneRoom(j);
        }
    }
    else
    {
        DrawOneRoom(disp_no);
    }
}

int CalcShadowDirecion(ShadowHandle *shandle)
{
    HeaderSection *hs;
    SgCOORDUNIT *cp;
    sceVu0FVECTOR center;
    sceVu0FVECTOR interest;
    sceVu0FVECTOR tmpvec;
    sceVu0FVECTOR sdirection;
    float degree;
    int num;
    int i;
    SPOT_WRK *psp;
    static int chk_bound[4] = {0, 1, 4, 5};

    shandle->color[0] = 0x80;
    shandle->color[1] = 0x80;
    shandle->color[2] = 0x80;
    shandle->color[3] = 0x50;

    if (plyr_wrk.shadow_direction[3] == 1.0f)
    {
        Vu0CopyVector(shandle->direction, plyr_wrk.shadow_direction);

        return 1;
    }

    psp = &room_wrk.mylight[0].spot[0];

    _NormalizeVector(sdirection, psp->direction);

    hs = (HeaderSection *)shandle->shadow_model;
    cp = GetCoordP(hs);

    sceVu0AddVector(center, shandle->bbox[0], shandle->bbox[5]);
    sceVu0ScaleVector(center, center, 0.5f);

    num = shandle->smodel_num < 0 ? 0 : shandle->smodel_num;

    // Corners 0 and 5 span the base. Corner 7 is opposite 0 in all three axes.
    center[1] = shandle->bbox[0][1] * 0.7f + shandle->bbox[7][1] * 0.3f;
    center[3] = 1.0f;

    sceVu0ApplyMatrix(center,cp[num].lwmtx, center);
    sceVu0SubVector(tmpvec, psp->pos, center);
    _NormalizeVector(tmpvec, tmpvec);

    degree = sceVu0InnerProduct(tmpvec, sdirection);

    if (degree * degree - psp->intens < 0.0f)
    {
        for (i = 0; i < 4; i++)
        {
            sceVu0ApplyMatrix(tmpvec, cp[num].lwmtx, shandle->bbox[chk_bound[i]]);
            sceVu0SubVector(tmpvec, psp->pos, tmpvec);
            _NormalizeVector(tmpvec, tmpvec);
            degree = sceVu0InnerProduct(tmpvec, sdirection);
            if (degree * degree - psp->intens > 0.0f)
            {
                break;
            }
        }
    }

    sceVu0SubVector(interest, psp->pos, center);
    _NormalizeVector(interest, interest);
    sceVu0ScaleVector(interest, interest, 0.9f);
    sceVu0ScaleVector(tmpvec, sdirection, 0.1f);
    sceVu0AddVector(shandle->direction, interest, tmpvec);
    _NormalizeVector(shandle->direction, shandle->direction);

    if (shandle->direction[1] > -0.1f)
    {
        shandle->direction[1] = -0.1f;

        _NormalizeVector(shandle->direction, shandle->direction);
    }

    shandle->direction[3] = 1.0f;

    degree = sceVu0InnerProduct(shandle->direction, sdirection);
    degree = (SgACosf(degree) * 180.0f) / PI_alt;

    if (degree > 50.0f)
    {
        degree = (degree - 50.0f) * -1.6f + 80.0f;

        if (degree <= 1.0f)
        {
            return 0;
        }

        shandle->color[3] = degree;
    }

    return 1;
}

u_int* SearchBoundingBoxPacket(u_int *prim)
{
    if (prim == NULL)
    {
        return NULL;
    }

    while (*prim != 0)
    {
        if (prim[1] == 4)
        {
            return prim;
        }

        //prim = *(u_int **)prim;
        prim = GetNextProcUnitHeaderPtr(prim);
    }

    return NULL;
}

void DrawRoomShadow()
{
    int i;
    int disp_room;
    int draw_source_token;
    SgCOORDUNIT *cp;
    SgCOORDUNIT oldcoord;
    ShadowHandle shandle;
    u_int *prim;
    HeaderSection *hs;
    u_int **pprim;

#ifdef __vita__
    /*
     * Opt-in Vita dynamic shadows. Every room caster below costs one mid-frame
     * scene split (a full 960x544 colour+depth store and reload) plus a
     * receiver re-draw of every room mesh the projector touches, and the walk
     * itself is what burns ~0.4 ms of CPU here even with its draws gated off.
     * With shadows off, or in a player-only mode, none of it is needed: the
     * caller sets the environment on both sides of this call, so no global
     * state is left behind by returning here.
     */
    if (!MikuPan_IsShadowEnabled() || !MikuPan_ShadowRoomCastersEnabled())
    {
        return;
    }
#endif

    if (Gra3dHiddenVisualTick())
    {
        return;
    }

    if (disp3d_room_shadow == 0)
    {
        return;
    }

    disp_room = room_wrk.disp_no[0];

    if (disp_room == 0xff)
    {
        return;
    }

    if (room_addr_tbl[disp_room].near_sgd == NULL)
    {
        return;
    }

    if (room_addr_tbl[disp_room].sh_sgd == NULL)
    {
        return;
    }

    hs = (HeaderSection *)room_addr_tbl[disp_room].sh_sgd;

    if (room_addr_tbl[disp_room].ss_sgd == NULL)
    {
        return;
    }

    //cp = hs->coordp;
    cp = GetCoordP(hs);

    // *((HeaderSection *)room_addr_tbl[disp_room].near_sgd)->coordp;
    *cp = *GetCoordP(((HeaderSection *)room_addr_tbl[disp_room].near_sgd));

    CalcCoordinateImpl<true>(cp, hs->blocks - 1);

    shandle.search_model = (void **)ssearch_models;
    shandle.source_model = room_addr_tbl[disp_room].ss_sgd;
    shandle.shadow_model = hs;
    shandle.search_num = search_num;
    shandle.camera = nowcamera;

    draw_source_token = MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_ROOM_SHADOW, disp_room, 0);
    SgSortUnitP(hs, 0);

    pprim = (u_int **)&hs->primitives;

    for (i = 1; i < hs->blocks - 1; i++)
    {
        //prim = SearchBoundingBoxPacket(pprim[i]);
        prim = SearchBoundingBoxPacket(GetTopProcUnitHeaderPtr(hs, i));

        if (prim != NULL)
        {
            shandle.smodel_num = i;
            shandle.bbox = (sceVu0FVECTOR *)&prim[4];

            if (CalcShadowDirecion(&shandle) != 0)
            {
                DrawShadow(&shandle, SetEnvironment);
            }
        }
    }

    nowcamera = shandle.camera;

    SetEnvironment();
    MikuPan_DrawSourcePop(draw_source_token);
}

#if defined(__vita__) && (defined(__ARM_NEON__) || defined(__ARM_NEON))
struct FurnitureBasis
{
    float angles[3];
    bool valid;
    sceVu0FVECTOR vectors[3];
};
static FurnitureBasis furniture_basis[sizeof(furn_wrk) / sizeof(furn_wrk[0])];
#endif

static void SetFurnitureBasis(sceVu0FMATRIX matrix, int slot)
{
    const float *angles = furn_wrk[slot].rotate;
#if defined(__vita__) && (defined(__ARM_NEON__) || defined(__ARM_NEON))
    // Slots only select a cache entry. The model may be shared or its
    // storage recycled, so always write the basis and the current position.
    FurnitureBasis &entry = furniture_basis[slot];
    if (entry.valid && memcmp(entry.angles, angles, sizeof(entry.angles)) == 0)
    {
        vst1q_u8_x3((uint8_t *)matrix, vld1q_u8_x3((const uint8_t *)entry.vectors));
        return;
    }
#endif
    sceVu0RotMatrixX(matrix, runit_mtx, PI);
    float grot = angles[1] + PI;
    if (PI < grot)
    {
        grot = grot - PI2;
    }

    sceVu0RotMatrixZ(matrix, matrix, angles[2]);
    sceVu0RotMatrixX(matrix, matrix, angles[0]);
    sceVu0RotMatrixY(matrix, matrix, grot);
#if defined(__vita__) && (defined(__ARM_NEON__) || defined(__ARM_NEON))
    memcpy(entry.angles, angles, sizeof(entry.angles));
    vst1q_u8_x3((uint8_t *)entry.vectors, vld1q_u8_x3((const uint8_t *)matrix));
    entry.valid = true;
#endif
}

void DrawFurniture(int disp_room)
{
    int i;
    int j;
    int disp_chodo;
    int now_room;
    SgCOORDUNIT *cp;
    u_int *tmpModelp;
    static int old_frame_counter[sizeof(furn_wrk) / sizeof(furn_wrk[0])];
    u_char acs_flg;
    int draw_source_token;

    if (disp3d_furn == 0)
    {
        return;
    }

    const int hidden_visual = Gra3dHiddenVisualTick();

#if defined(__vita__) && (defined(__ARM_NEON__) || defined(__ARM_NEON))
    // gra3dInitFirst sets the common matrix before any models are drawn.
    static sceVu0FMATRIX unit;
    if (memcmp(unit, runit_mtx, sizeof(unit)) != 0)
    {
        memcpy(unit, runit_mtx, sizeof(unit));
        memset(furniture_basis, 0, sizeof(furniture_basis));
    }
#endif

    now_room = room_wrk.disp_no[0];

    for (j = 0; j < 60; j++)
    {
        disp_chodo = furn_wrk[j].furn_no;

        if (furn_wrk[j].furn_no == 0xffff)
        {
            break;
        }

        if (disp_chodo >= 1000)
        {
            tmpModelp = door_addr_tbl[disp_chodo - 1000];

            if (now_room == 21 && (disp_chodo == 1051 || disp_chodo == 1052))
            {
                continue;
            }
        }
        else
        {
            tmpModelp = furn_addr_tbl[disp_chodo];

            if (room_wrk.disp_no[1] == 0xff && furn_wrk[j].room_id != now_room)
            {
                continue;
            }
        }

        if (tmpModelp != NULL && (disp_room == -1 || disp_room == furn_wrk[j].room_id))
        {
            HeaderSection *hs;

            draw_source_token = MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_FURNITURE, disp_chodo, furn_wrk[j].id);
            hs = (HeaderSection *)tmpModelp;
            cp = GetCoordP(hs);

            // Door work items share this list but have no furniture record.
            acs_flg = disp_chodo >= 1000 ? 0 : furn_dat[furn_wrk[j].id].acs_flg;

            if (((int64_t)cp->matrix % 16) == 0) // pointer alignment check
            {
                if (__builtin_abs((int64_t)cp - (int64_t)tmpModelp) <= 512)
                {
                    SetFurnitureBasis(cp->matrix, j);
                    Vu0CopyVector(cp->matrix[3], furn_wrk[j].pos);
                    cp->matrix[3][3] = 1.0f;

                    if (!hidden_visual)
                    {
                        if ((hs->kind & 1) == 0)
                        {
                            SetSpeFurnLight(furn_wrk + j);
                        }
                        else
                        {
                            SetMyLightRoom(&furn_wrk[j].mylight, GetCurrentCameraZDir());
                        }
                    }

                    if ((acs_flg & 0xf0) == 0)
                    {
                        /* No accessory state machine feeds off these bones:
                         * the coordinate propagation only serves the sort. */
                        if (!hidden_visual)
                        {
                            CalcFurnitureCoordinate(cp, hs->blocks - 1);
                            SgSortUnitKind(tmpModelp, -1);
                        }
                    }
                    else
                    {
                        if ((acs_flg & 0x40) != 0)
                        {
                            char flg;

                            flg = 0;

                            for (i = 0; i < 20; i++)
                            {
                                if (rope_ctrl[i].furn_id == furn_wrk[j].id)
                                {
                                    break;
                                }

                                if (i == 19)
                                {
                                    u_int k;

                                    for (k = 0; k < 60; k++) {}
                                    for (k = 0; k < 60; k++) {}

                                    flg = 1;
                                }
                            }

                            if (!flg)
                            {
                                if (disp_frame_counter != old_frame_counter[j])
                                {
                                    HeaderSection *ghs;

                                    ghs = (HeaderSection *)pgirlbase;

                                    if (ghs != NULL)
                                    {
                                        acsMoveRope(&rope_ctrl[i],
                                                    GetCoordP(ghs),
                                                    m000_collision, cp->matrix);
                                    }     
                                }

                                acsCalcCoordinate(cp, hs->blocks - 1, &furn_wrk[j], &rope_ctrl[i]);

                                {
                                    static sceVu0FVECTOR ofs = {3.45f, 0.0f, 0.0f, 1.0f};
                                    sceVu0ApplyMatrix(rope_ctrl[i].top, cp[rope_ctrl[i].p_num - 1].lwmtx, ofs);
                                }

                                if (rope_ctrl[i].move_mode != 0x4 && !hidden_visual)
                                {
                                    SgSortUnit(tmpModelp, -1);
                                }
                            }
                        }
                        else if (acs_flg & 0xa0)
                        {
                            if (acs_flg & 0x20 && disp_frame_counter != old_frame_counter[j])
                            {
                                for (i = 0; i < 10; i++)
                                {
                                    if (cmove_ctrl[i].furn_id == furn_wrk[j].id)
                                    {
                                        acsChodoMove(&cmove_ctrl[i], tmpModelp);
                                        break;
                                    }
                                }
                            }

                            CalcFurnitureCoordinate(cp, hs->blocks - 1);

                            if ((acs_flg & 0x80) != 0)
                            {
                                if (disp_frame_counter != old_frame_counter[j])
                                {
                                    for (i = 0; i < 20; i++)
                                    {
                                        if (mim_chodo[i].furn_id == furn_wrk[j].id)
                                        {
                                            mimDispChodo(&mim_chodo[i], tmpModelp);
                                            break;
                                        }
                                    }
                                }
                                else if (!hidden_visual)
                                {
                                    SgSortUnitKind(tmpModelp, -1);
                                }
                            }
                            else if (!hidden_visual)
                            {
                                SgSortUnitKind(tmpModelp, -1);
                            }
                        }
                    }

                    old_frame_counter[j] = disp_frame_counter;
                    if (now_room == furn_wrk[j].room_id && write_coord > 0 && GetModelKind(tmpModelp) != 0)
                    {
                        AppendSearchModel(tmpModelp, furn_wrk[j].room_id);
                    }
                }
            }
            MikuPan_DrawSourcePop(draw_source_token);
        }
    }
}

void DrawFurnitureForced(int disp_room)
{
    int old_disp3d_furn = disp3d_furn;

    disp3d_furn = 1;
    DrawFurniture(disp_room);
    disp3d_furn = old_disp3d_furn;
}

#include "data/girlbox.h" // static sceVu0FVECTOR girlbox[]; // 8
#include "data/enebox.h"  // static sceVu0FVECTOR enebox[]; // 8
sceVu0FMATRIX runit_mtx = {0};
LIGHT_PACK girls_light = {0};
LIGHT_PACK enemy_light = {0};
u_int *ssearch_models[15] = {NULL};
u_int *ssearch_models2[15] = {NULL};
sceVu0FVECTOR room_ambient_light = {0.0f, 0.0f, 0.0f, 0.0f};
SgLIGHT room_pararell_light[12] = {0};
SgLIGHT room_point_light[16] = {0};
SgLIGHT room_spot_light[16] = {0};

void SetWScissorBox(int disp_room)
{
    if (disp_room == 8)
    {
        SgSetWScissorBox(0, -1390.0f, 0, 0, 0, 0);
    }
    else
    {
        SgSetWScissorBox(0, 0, 0, 0, 0, 0);
    }
}

void ReSetWScissorBox()
{
    SgSetWScissorBox(0, 0, 0, 0, 0, 0);
}

void InitFogSelection()
{
    bak_cam_door_or = 0;
    locked_fog_room_no = -1;
    fog_lock = 0;
}

void FogSelection(int disp_room)
{
    u_char plyr_wrk_mode_or;
    u_char now_cam_door_or;

    plyr_wrk_mode_or = plyr_wrk.mode == 6 || plyr_wrk.mode == 1 || MikuPan_FirstPersonUseFinderFog();
    now_cam_door_or = plyr_wrk.pr_info.cam_type == 3;

    if (!bak_cam_door_or && now_cam_door_or)
    {
        const unsigned destination = GetRoomIdBeyondDoor2();
        fog_lock = destination < 64;
        if (fog_lock)
            locked_fog_room_no = destination;
    }

    if (fog_lock != 0 && !now_cam_door_or && !plyr_wrk_mode_or)
    {
        fog_lock = 0;
    }

    if (fog_lock != 0)
    {
        disp_room = locked_fog_room_no;
    }

    if (plyr_wrk.cond == 4)
    {
        disp_room = 48;
    }

    bak_cam_door_or = now_cam_door_or;
    if ((unsigned)disp_room >= 64)
        return; // Keep the last applied fog until a room is available.

    if (plyr_wrk.mode == 1 || MikuPan_FirstPersonUseFinderFog())
    {
        SgSetFog(
            fog_param_finder[disp_room][0], fog_param_finder[disp_room][1],
            fog_param_finder[disp_room][2], fog_param_finder[disp_room][3],
            fog_rgb_finder[disp_room][0], fog_rgb_finder[disp_room][1], fog_rgb_finder[disp_room][2]);
    }
    else
    {
        SgSetFog(
            fog_param[disp_room][0], fog_param[disp_room][1],
            fog_param[disp_room][2], fog_param[disp_room][3],
            fog_rgb[disp_room][0], fog_rgb[disp_room][1], fog_rgb[disp_room][2]);
    }
}

static int Gra3dRoomBackgroundLightCount(SgLIGHT *light, int max_lights)
{
    int count = light[0].num;

    if (count < 0)
    {
        return 0;
    }

    return count > max_lights ? max_lights : count;
}

static void Gra3dCopyReadLightsToRoomWork(int room_work_no)
{
    LIGHT_PACK *light_pack = &room_wrk.mylight[room_work_no];
    int count;
    int i;

    *light_pack = LIGHT_PACK{0};
    Vu0CopyVector(light_pack->ambient, room_ambient_light);

    count = Gra3dRoomBackgroundLightCount(room_pararell_light, 3);
    light_pack->parallel_num = count;

    for (i = 0; i < count; i++)
    {
        Vu0CopyVector(light_pack->parallel[i].direction, room_pararell_light[i].direction);
        Vu0CopyVector(light_pack->parallel[i].diffuse, room_pararell_light[i].diffuse);
    }

    count = Gra3dRoomBackgroundLightCount(room_point_light, 3);
    light_pack->point_num = count;

    for (i = 0; i < count; i++)
    {
        Vu0CopyVector(light_pack->point[i].pos, room_point_light[i].pos);
        Vu0CopyVector(light_pack->point[i].diffuse, room_point_light[i].diffuse);
        light_pack->point[i].power = room_point_light[i].power;
    }

    count = Gra3dRoomBackgroundLightCount(room_spot_light, 3);
    light_pack->spot_num = count;

    for (i = 0; i < count; i++)
    {
        Vu0CopyVector(light_pack->spot[i].pos, room_spot_light[i].pos);
        Vu0CopyVector(light_pack->spot[i].direction, room_spot_light[i].direction);
        Vu0CopyVector(light_pack->spot[i].diffuse, room_spot_light[i].diffuse);
        light_pack->spot[i].intens = room_spot_light[i].intens;
        light_pack->spot[i].power = room_spot_light[i].power;
    }
}

static void Gra3dReadRoomLightsToWork(int room_work_no, int disp_room)
{
    SgReadLights(
        room_addr_tbl[disp_room].near_sgd,
        room_addr_tbl[disp_room].lit_data,
        room_ambient_light,
        room_pararell_light,
        3,
        room_point_light,
        16,
        room_spot_light,
        16);

    Gra3dCopyReadLightsToRoomWork(room_work_no);
    MikuPan_TitleSceneAmendRoomLightPack(&room_wrk.mylight[room_work_no]);
}

static void Gra3dSetRoomBackgroundFog(int disp_room)
{
    SgSetFog(
        fog_param[disp_room][0], fog_param[disp_room][1],
        fog_param[disp_room][2], fog_param[disp_room][3],
        fog_rgb[disp_room][0], fog_rgb[disp_room][1], fog_rgb[disp_room][2]);
}

static void Gra3dSetRoomBackgroundEffectOffset(const sceVu0FVECTOR room_world_pos)
{
    SetEffectRoomOffset(
        room_wrk.pos[0][0] - room_world_pos[0],
        room_wrk.pos[0][1] - room_world_pos[1],
        room_wrk.pos[0][2] - room_world_pos[2]);
}

static void Gra3dDrawRoomBackground(SgCAMERA *render_camera, int flags, const sceVu0FVECTOR room_world_pos)
{
    int disp_room;
    int old_disp3d_room;
    int old_disp3d_room_shadow;
    int old_disp3d_furn;
    int old_disp3d_mirror;
    int old_disp3d_2ddraw;
    SgCAMERA *old_ref_camera;
    SgCAMERA old_game_camera;
    u_char old_player_room_no;
    u_int old_ene_sta[4];
    int old_haze_pond_sw;
    int force_haze_pond;
    int i;
    int draw_source_token;

    if (render_camera == NULL)
    {
        return;
    }

    disp_room = room_wrk.disp_no[0];

    if (
        disp_room == 0xff ||
        room_addr_tbl[disp_room].near_sgd == NULL ||
        room_addr_tbl[disp_room].lit_data == NULL
    )
    {
        return;
    }

    draw_source_token = MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_ROOM_BACKGROUND, disp_room, flags);

    old_disp3d_room = disp3d_room;
    old_disp3d_room_shadow = disp3d_room_shadow;
    old_disp3d_furn = disp3d_furn;
    old_disp3d_mirror = disp3d_mirror;
    old_disp3d_2ddraw = disp3d_2ddraw;
    old_ref_camera = nowcamera;
    old_game_camera = camera;
    old_player_room_no = plyr_wrk.pr_info.room_no;
    old_haze_pond_sw = 0;
    force_haze_pond = 0;

    disp_frame_counter++;
    disp3d_room = 1;
    disp3d_room_shadow = (flags & GRA3D_ROOM_BG_SHADOWS) != 0;
    disp3d_furn = 1;
    disp3d_mirror = (flags & GRA3D_ROOM_BG_MIRRORS) != 0;
    disp3d_2ddraw = (flags & GRA3D_ROOM_BG_EFFECTS) != 0;

    camera = *render_camera;
    plyr_wrk.pr_info.room_no = (u_char)disp_room;

    if ((flags & GRA3D_ROOM_BG_EFFECTS) != 0)
    {
        old_haze_pond_sw = GetHaze_Pond_SW();
        force_haze_pond = disp_room == R022_NAKASU;
        Gra3dSetRoomBackgroundEffectOffset(room_world_pos);

        if (force_haze_pond != 0)
        {
            SetHaze_Pond_SW(1);
        }

        for (i = 0; i < 4; i++)
        {
            old_ene_sta[i] = ene_wrk[i].sta;
            ene_wrk[i].sta &= ~0x1;
        }
    }

    SgSetRefCamera(render_camera);
    ClearTextureCache();

    if ((flags & GRA3D_ROOM_BG_TEXTURE_TRANS) != 0)
    {
        SgTEXTransEnable();
    }
    else
    {
        SgTEXTransDisenable();
    }

    SetEnvironment();
    Gra3dSetRoomBackgroundFog(disp_room);
    Gra3dReadRoomLightsToWork(0, disp_room);
    FurnCtrlMain();

    if ((flags & GRA3D_ROOM_BG_EFFECTS) != 0)
    {
        FActWrkMain();
        NakasuHazeSet();
    }

    CalcRoomCoord(room_addr_tbl[disp_room].near_sgd, room_wrk.pos[0]);

    if (room_addr_tbl[disp_room].ss_sgd != NULL)
    {
        CalcRoomCoord(room_addr_tbl[disp_room].ss_sgd, room_wrk.pos[0]);
    }

    Gra3dDrawMirrorRooms(render_camera, SceneSortRoomBackgroundUnit);

    search_num2 = 0;
    search_num = 0;

    DrawRoom(-1);
    DrawFurniture(-1);
    CheckDMATrans();

    if ((flags & GRA3D_ROOM_BG_SHADOWS) != 0)
    {
        SetEnvironment();
        DrawRoomShadow();
        CheckDMATrans();
    }

    if ((flags & GRA3D_ROOM_BG_EFFECTS) != 0)
    {
        SetEnvironment();
        FallenObjectsDraw();
        gra2dDraw(GRA2D_CALL_IG2);
    }

    disp3d_room = old_disp3d_room;
    disp3d_room_shadow = old_disp3d_room_shadow;
    disp3d_furn = old_disp3d_furn;
    disp3d_mirror = old_disp3d_mirror;
    disp3d_2ddraw = old_disp3d_2ddraw;
    camera = old_game_camera;
    plyr_wrk.pr_info.room_no = old_player_room_no;

    if ((flags & GRA3D_ROOM_BG_EFFECTS) != 0)
    {
        if (force_haze_pond != 0)
        {
            SetHaze_Pond_SW(old_haze_pond_sw);
        }

        ClearEffectRoomOffset();

        for (i = 0; i < 4; i++)
        {
            ene_wrk[i].sta = old_ene_sta[i];
        }
    }

    if (old_ref_camera != NULL)
    {
        SgSetRefCamera(old_ref_camera);
    }
    else
    {
        nowcamera = NULL;
    }

    MikuPan_DrawSourcePop(draw_source_token);
}

void gra3dDrawRoomBackground(SgCAMERA *render_camera, int flags)
{
    Gra3dDrawRoomBackground(render_camera, flags, room_wrk.pos[0]);
}

void gra3dDrawRoomBackgroundLocal(SgCAMERA *render_camera, int flags, const sceVu0FVECTOR room_world_pos)
{
    Gra3dDrawRoomBackground(render_camera, flags, room_world_pos);
}


static void Gra3dEnemySetRootMatrix(int j, SgCOORDUNIT *cp, float scale)
{
    float grot;
    sceVu0FVECTOR vec;
    sceVu0FMATRIX m;

    if (ene_child_ctrl[j].flg != 0)
    {
        int k = ene_child_ctrl[j].bone_id;
        HeaderSection *hs2 = (HeaderSection *)pgirlbase;
        SgCOORDUNIT *cp2 = GetCoordP(hs2);

        sceVu0UnitMatrix(m);

        m[0][0] = 25.0f / scale;
        m[1][1] = 25.0f / scale;
        m[2][2] = 25.0f / scale;

        sceVu0UnitMatrix(cp->matrix);
        sceVu0Normalize(cp->matrix[0], cp2[k].lwmtx[0]);
        sceVu0Normalize(cp->matrix[1], cp2[k].lwmtx[1]);
        sceVu0Normalize(cp->matrix[2], cp2[k].lwmtx[2]);
        sceVu0MulMatrix(cp->matrix, cp->matrix, m);
        sceVu0CopyVector(cp->matrix[3], cp2[k].lwmtx[3]);

        LocalRotMatrixZ(cp->matrix, cp->matrix, -PI_HALF);
        LocalRotMatrixY(cp->matrix, cp->matrix, ene_child_ctrl[j].ry);
        sceVu0Normalize(vec, cp->matrix[2]);
        sceVu0ScaleVector(vec, vec, ene_child_ctrl[j].r);
        sceVu0TransMatrix(cp->matrix, cp->matrix, vec);
    }
    else
    {
        sceVu0UnitMatrix(cp->matrix);

        cp->matrix[0][0] = 25.0f / scale;
        cp->matrix[1][1] = 25.0f / scale;
        cp->matrix[2][2] = 25.0f / scale;

        sceVu0RotMatrixX(cp->matrix, cp->matrix, PI);

        grot = ene_wrk[j].move_box.rot[1];
        if (PI < grot)
        {
            grot -= PI2;
        }

        sceVu0RotMatrixY(cp->matrix, cp->matrix, grot);

        Vu0CopyVector(cp->matrix[3], ene_wrk[j].move_box.pos);
        cp->matrix[3][3] = 1.0f;
    }
}

static void Gra3dEnemyBuildBox(sceVu0FVECTOR *ebox, float scale)
{
    int i;

    for (i = 0; i < 8; i++)
    {
        sceVu0ScaleVector(ebox[i], enebox[i], scale * 40.0f);
        ebox[i][3] = 1.0f;
    }
}

/* GetMdlNeckPos() keeps its input vector in a function-static object. The
 * worker must not write that shared object, so keep the same constant table
 * and arithmetic in a local vector here. Every original call assigns x before
 * use, hence the static object carries no state from one call to the next. */
static void Gra3dGetMdlNeckPosLocal(sceVu0FVECTOR pos, ANI_CTRL *ani_ctrl, u_short mdl_no)
{
    u_short id = manmdl_dat[mdl_no].neck_id;
    sceVu0FVECTOR p = {0.0f, 0.0f, 0.0f, 1.0f};
    HeaderSection *hs = (HeaderSection *)ani_ctrl->base_p;

    switch (mdl_no)
    {
    case 58: p[0] = 2.25f; break;
    case 10: p[0] = 7.5f;  break;
    case 27: p[0] = 6.5f;  break;
    case 20: p[0] = 9.5f;  break;
    case 18: p[0] = 4.0f;  break;
    case 11: p[0] = 8.0f;  break;
    case 12: p[0] = 8.0f;  break;
    case 24: p[0] = 8.0f;  break;
    case 23: p[0] = 6.0f;  break;
    case 14: p[0] = 5.5f;  break;
    case 16: p[0] = 8.5f;  break;
    case 33: p[0] = 8.0f;  break;
    case 22: p[0] = 3.0f;  break;
    default: p[0] = 5.0f;  break;
    }

    p[0] /= manmdl_dat[mdl_no].scale;
    sceVu0ApplyMatrix(pos, GetCoordP(hs)[id].lwmtx, p);
}

static void Gra3dEnemyCalcMpos(ANI_CTRL *ani_ctrl, u_int mdl_no, MPOS *mpos)
{
    Gra3dGetMdlNeckPosLocal(mpos->p0, ani_ctrl, (u_short)mdl_no);
    GetMdlWaistPos(mpos->p1, ani_ctrl, (u_short)mdl_no);
    GetMdlShldPos(mpos->p2, ani_ctrl, 0);
    GetMdlShldPos(mpos->p3, ani_ctrl, 1);
    GetMdlLegPos(mpos->p4, ani_ctrl, (u_short)mdl_no);
}

#ifdef __vita__
/* Enemy preparation is split into a tiny Core-0 animation-command phase and
 * a deterministic worker phase. motSetCoord() stays on Core 0 because its ANI
 * command path can enqueue sound/effect/door/quake state. The worker phase
 * touches only enemy-owned ANI_CTRL/model/cloth packets plus this job. */
struct Gra3dEnemyPrepItem
{
    ANI_CTRL *ani_ctrl;
    u_int *model;
    u_int mdl_no;
    u_char active;
    u_char has_model;
    u_char draw_enabled;
    u_char need_morph;
    u_char morph_done;
    u_char coord_done;
    u_char visible;
    u_char cloth_done;
    MPOS mpos;
};

struct Gra3dEnemyPrepJob
{
    int frame;
    Gra3dEnemyPrepItem item[4];
    sceVu0FMATRIX world_clip_view;
    sceVu0FMATRIX world_screen;
    sceVu0FVECTOR clip_window;
    sceVu0FVECTOR fog;
    int clip_check;
};

static Gra3dEnemyPrepJob g_enemy_prep_job;
static int g_enemy_prep_pending;
static int g_enemy_prep_ready_frame = -1;
static int g_enemy_motion_core_frame[4] = {-1, -1, -1, -1};
static u_char g_enemy_motion_end[4];
static int g_enemy_old_frame_counter[4] = {-1, -1, -1, -1};

static inline void Gra3dApplyVectorLocal(sceVu0FVECTOR out, sceVu0FMATRIX m, sceVu0FVECTOR in)
{
    sceVu0FVECTOR r;

    r[0] = (m[0][0] * in[0]) + (m[1][0] * in[1]) + (m[2][0] * in[2])
         + (m[3][0] * 1.0f);
    r[1] = (m[0][1] * in[0]) + (m[1][1] * in[1]) + (m[2][1] * in[2])
         + (m[3][1] * 1.0f);
    r[2] = (m[0][2] * in[0]) + (m[1][2] * in[1]) + (m[2][2] * in[2])
         + (m[3][2] * 1.0f);
    r[3] = (m[0][3] * in[0]) + (m[1][3] * in[1]) + (m[2][3] * in[2])
         + (m[3][3] * 1.0f);

    out[0] = r[0];
    out[1] = r[1];
    out[2] = r[2];
    out[3] = r[3];
}

static int Gra3dBoundClipLocal(sceVu0FMATRIX clip,
                               sceVu0FVECTOR in,
                               sceVu0FVECTOR projected, int divide)
{
    int ret = 0;
    sceVu0FVECTOR v0;

    glm_mat4_mulv(clip, in, v0);

    if (v0[0] > +fabsf(v0[3]))
        ret |= 1 << 0;
    if (v0[0] < -fabsf(v0[3]))
        ret |= 1 << 1;
    if (v0[1] > +fabsf(v0[3]))
        ret |= 1 << 2;
    if (v0[1] < -fabsf(v0[3]))
        ret |= 1 << 3;
    if (v0[2] > +fabsf(v0[3]))
        ret |= 1 << 4;
    if (v0[2] < -fabsf(v0[3]))
        ret |= 1 << 5;

    if (divide)
    {
        const float r = 1.0f / v0[3];
        v0[0] = v0[0] * r;
        v0[1] = v0[1] * r;
        v0[2] = v0[2] * r;
    }

    projected[0] = v0[0];
    projected[1] = v0[1];
    projected[2] = v0[2];
    projected[3] = v0[3];
    return ret;
}

/* CheckModelBoundingBox() without its PS2 scratchpad/work_matrix writes.
 * Camera, clip-window and fog inputs are Core-0 snapshots; every output
 * is worker-local. The arithmetic order mirrors BoundClipQ(), BoundClip() and
 * Vu0ApplyVectorInline(). */
static int Gra3dCheckModelBoundingBoxLocal(const Gra3dEnemyPrepJob *job,
                                           sceVu0FMATRIX lwmtx,
                                           sceVu0FVECTOR *bbox)
{
    int i;
    int clip1 = 0x3f;
    sceVu0FMATRIX clip;
    sceVu0FMATRIX screen;
    sceVu0FVECTOR tmpvec[8];

    glm_mat4_mul((float (*)[4])job->world_clip_view, lwmtx, clip);

    for (i = 0; i < 8; i++)
    {
        clip1 &= Gra3dBoundClipLocal(clip, bbox[i], tmpvec[i], job->clip_check);
    }

    if (clip1 != 0)
    {
        return 0;
    }

    if (job->clip_check != 0)
    {
        int xmax_flg = 1;
        int xmin_flg = 1;
        int ymin_flg = 1;
        int ymax_flg = 1;

        for (i = 0; i < 8; i++)
        {
            if (job->clip_window[0] < tmpvec[i][0])
            {
                xmin_flg = 0;
            }

            if (tmpvec[i][0] < job->clip_window[1])
            {
                xmax_flg = 0;
            }

            if (job->clip_window[2] < tmpvec[i][1])
            {
                ymin_flg = 0;
            }

            if (tmpvec[i][1] < job->clip_window[3])
            {
                ymax_flg = 0;
            }
        }

        if (xmin_flg | xmax_flg | ymin_flg | ymax_flg)
        {
            return 0;
        }
    }

    glm_mat4_mul((float (*)[4])job->world_screen, lwmtx, screen);

    for (i = 0; i < 8; i++)
    {
        Gra3dApplyVectorLocal(tmpvec[i], screen, bbox[i]);
    }

    for (i = 0; i < 8; i++)
    {
        if (40.0f - job->fog[2] < job->fog[3] / tmpvec[i][3])
        {
            return 1;
        }
    }

    return 0;
}


static void Gra3dEnemyPrepWeightedSkin(ANI_CTRL *ani_ctrl, u_int *model,
                                       SgCOORDUNIT *cp, int frame)
{
    if (model != NULL)
    {
        MikuPan_SgPrepAsyncEnemyWeightedSkin(model, cp, frame);
    }

    if (ani_ctrl == NULL || ani_ctrl->mpk_p == NULL)
    {
        return;
    }

    // Keep an exact prefix. Oversized packs rewalk only when the prefix
    // did not already find an alias. No allocation on the skin worker.
    u_int *resolved[32];
    const u_int obj_num = ani_ctrl->mpk_p[0];
#ifdef __vita__
    MpkCursor cursor(ani_ctrl->mpk_p);
#endif
    for (u_int i = 1; i < obj_num; ++i)
    {
#ifdef __vita__
        u_int *sub_obj = (MikuPan_VitaFinderSkipMask & MIKUPAN_SKIP_MPK_CURSOR)
            ? (u_int *)GetFileInPak(ani_ctrl->mpk_p, i) : static_cast<u_int *>(cursor.next());
#else
        u_int *sub_obj = (u_int *)GetFileInPak(ani_ctrl->mpk_p, i);
#endif
        if (i<32) resolved[i] = sub_obj;
        if (!sub_obj || sub_obj == model)
            continue;
#if MIKUPAN_VITA_HARDWARE
        // The worker borrows the base coordinate array. A larger proxy
        // cannot prove that its entire snapshot fits in that array.
        if (!model || ((HeaderSection *)sub_obj)->blocks > ((HeaderSection *)model)->blocks)
            continue;
#endif

        bool duplicate = false;
        for (u_int k = 1; k < i && k < 32 && !duplicate; ++k)
            duplicate = sub_obj == resolved[k];
        if (!duplicate && i>32) {
#ifdef __vita__
            MpkCursor prior(ani_ctrl->mpk_p);
            for (u_int k=1;k<i && !duplicate;++k) {
                void *p=prior.next();
                duplicate=k>=32 && sub_obj==p;
            }
#else
            for (u_int k=32;k<i && !duplicate;++k)
                duplicate=sub_obj==GetFileInPak(ani_ctrl->mpk_p,k);
#endif
        }
        if (!duplicate)
            MikuPan_SgPrepAsyncEnemyWeightedSkin(sub_obj, cp, frame);
    }
}

static void Gra3dEnemyPrepWorker(void *ctx)
{
    Gra3dEnemyPrepJob *job = (Gra3dEnemyPrepJob *)ctx;
    int j;

    for (j = 0; j < 4; j++)
    {
        Gra3dEnemyPrepItem *item = &job->item[j];
        ANI_CTRL *ani_ctrl = item->ani_ctrl;

        if (!item->active)
        {
            continue;
        }

        if (item->need_morph)
        {
            mimSetVertex(ani_ctrl);
            item->morph_done = 1;
        }

        if (!item->has_model)
        {
            continue;
        }

        HeaderSection *hs = (HeaderSection *)item->model;
        SgCOORDUNIT *cp = GetCoordP(hs);
        MANMDL_DAT *mdat = &manmdl_dat[item->mdl_no];
        sceVu0FVECTOR ebox[8];

        Gra3dEnemySetRootMatrix(j, cp, mdat->scale);
        CalcCharacterCoordinate(cp, hs->blocks - 1);
        Gra3dEnemyCalcMpos(ani_ctrl, item->mdl_no, &item->mpos);
        item->coord_done = 1;

        Gra3dEnemyBuildBox(ebox, mdat->scale);
        item->visible = Gra3dCheckModelBoundingBoxLocal(
            job, cp[manmdl_dat[item->mdl_no].waist_id].lwmtx, ebox) != 0;

        if (item->visible && item->draw_enabled)
        {
            acsClothCtrl(ani_ctrl, ani_ctrl->mpk_p, item->mdl_no, 0);
            item->cloth_done = 1;
            Gra3dEnemyPrepWeightedSkin(ani_ctrl, item->model, cp, job->frame);
        }
    }
}

static void Gra3dEnemyPrepFinish(void)
{
#ifdef MIKUPAN_VITA_LOT4_DIAG
    Lot4::Scope section4(Lot4::EnemyPrep);
#endif
    if (!g_enemy_prep_pending)
    {
        return;
    }

    MikuPanSkinPool::Wait();
    g_enemy_prep_pending = 0;
    g_enemy_prep_ready_frame = g_enemy_prep_job.frame;
}

static int Gra3dEnemyPrepReady(int j)
{
    return g_enemy_prep_ready_frame == disp_frame_counter &&
           g_enemy_prep_job.item[j].active &&
           g_enemy_prep_job.item[j].coord_done;
}

static void Gra3dEnemyPublishMpos(int j)
{
    const MPOS *mpos = &g_enemy_prep_job.item[j].mpos;

    memcpy(ene_wrk[j].mpos.p0, mpos->p0, sizeof(sceVu0FVECTOR));
    memcpy(ene_wrk[j].mpos.p1, mpos->p1, sizeof(sceVu0FVECTOR));
    memcpy(ene_wrk[j].mpos.p2, mpos->p2, sizeof(sceVu0FVECTOR));
    memcpy(ene_wrk[j].mpos.p3, mpos->p3, sizeof(sceVu0FVECTOR));
    memcpy(ene_wrk[j].mpos.p4, mpos->p4, sizeof(sceVu0FVECTOR));
}

static void Gra3dEnemyPrepSubmit(void)
{
#ifdef MIKUPAN_VITA_LOT4_DIAG
    Lot4::Scope section4(Lot4::EnemyPrep);
#endif
    int j;
    int count = 0;
    ANI_CTRL *motion_ctrl[4] = {0};
    u_int motion_mdl[4] = {0};

    if (Gra3dHiddenVisualTick() ||
        (ingame_wrk.stts & (INGAME_STTS_UPDATE_PAUSE | INGAME_STTS_GAMEPLAY_LOCK)) != 0 ||
        MikuPan_IsBoundingBoxRendering() ||
        !MikuPanSkinPool::Start())
    {
        return;
    }

    for (j = 0; j < 4; j++)
    {
        if (ene_display[j] == 0 || ene_wrk[j].dat == NULL)
        {
            continue;
        }

        motion_ctrl[j] = motGetAniMdl(j);
        if (motion_ctrl[j] == NULL)
        {
            continue;
        }

        motion_mdl[j] = ene_wrk[j].dat->mdl_no;
        count++;
    }

    /* mimCalcVertex() writes into the model packet itself. When two active
     * enemies share one base model, moving all preparation before all draws
     * would reorder those writes relative to the first enemy's render. Keep
     * that rare case entirely on the original in-order path. */
    for (int a = 0; a < 4; a++)
    {
        if (motion_ctrl[a] == NULL || motion_ctrl[a]->base_p == NULL)
        {
            continue;
        }

        const auto *actor = motion_ctrl[a];
        const auto *base = (const HeaderSection *)actor->base_p;
        if (actor->base_p == pgirlbase ||
            (pgirlbase && base->coordp == ((HeaderSection *)pgirlbase)->coordp) ||
            (actor->mpk_p && actor->mpk_p == ani_mdl[0].mpk_p))
        {
            return;
        }

        for (int b = a + 1; b < 4; b++)
        {
            const auto *other = motion_ctrl[b];
            if (other && (other->base_p == actor->base_p ||
                          (other->base_p && ((HeaderSection *)other->base_p)->coordp == base->coordp) ||
                          (actor->mpk_p && other->mpk_p == actor->mpk_p)))
            {
                return;
            }
        }
    }

    if (count == 0)
    {
        return;
    }

    /* Submit() can only reject a busy worker after ctx has been written.
     * The previous frame is normally already joined, so this is a no-cost
     * fast-path check rather than a serialization point. */
    MikuPanSkinPool::Wait();

    memset(&g_enemy_prep_job, 0, sizeof(g_enemy_prep_job));
    g_enemy_prep_job.frame = disp_frame_counter;
    MikuPan_SgResetAsyncEnemyWeightedSkin();

    {
        MikuPan_VitaSectionScope vita_sect_ene_mot(MIKUPAN_VITA_SECT_ENE_MOT);

        for (j = 0; j < 4; j++)
        {
            ANI_CTRL *ani_ctrl = motion_ctrl[j];
            u_int mdl_no = motion_mdl[j];

            if (ani_ctrl == NULL)
            {
                continue;
            }

            if (disp_frame_counter != g_enemy_old_frame_counter[j])
            {
                ani_ctrl->mot.reso = ene_wrk[j].ani_reso;

                g_enemy_motion_end[j] = motSetCoord(ani_ctrl, j) != 0;
                g_enemy_motion_core_frame[j] = disp_frame_counter;
                g_enemy_prep_job.item[j].need_morph = 1;
            }

            g_enemy_prep_job.item[j].ani_ctrl = ani_ctrl;
            g_enemy_prep_job.item[j].model = (u_int *)ani_ctrl->base_p;
            g_enemy_prep_job.item[j].mdl_no = mdl_no;
            g_enemy_prep_job.item[j].active = 1;
            g_enemy_prep_job.item[j].has_model = ani_ctrl->base_p != NULL;
            g_enemy_prep_job.item[j].draw_enabled =
                disp3d_enemy != 0 &&
                (j == EWRK_AUTO || !MikuPan_VitaFinderDiagSkip(MIKUPAN_FINDER_SKIP_GHOST));
        }
    }

    memcpy(g_enemy_prep_job.world_clip_view, MikuPan_GetWorldClipView(),
           sizeof(g_enemy_prep_job.world_clip_view));
    memcpy(g_enemy_prep_job.world_screen, SgWSMtx,
           sizeof(g_enemy_prep_job.world_screen));
    memcpy(g_enemy_prep_job.clip_window, clip_value,
           sizeof(g_enemy_prep_job.clip_window));
    memcpy(g_enemy_prep_job.fog, fog_value,
           sizeof(g_enemy_prep_job.fog));
    g_enemy_prep_job.clip_check = clip_value_check;

    if (MikuPanSkinPool::Submit(Gra3dEnemyPrepWorker, &g_enemy_prep_job))
    {
        g_enemy_prep_pending = 1;
    }
}
#endif

void gra3dDraw()
{
    int i;
    int j;
    int disp_room;
    int draw_source_token;
    static float arad = 0.0f;
    static float adeg = 0.1f;

    disp_frame_counter++;

    MakeDebugValue();
    SgSetRefCamera(&camera);
#ifdef MIKUPAN_USE_GXM_BACKEND
    // Current pad sample after EiMain, current SgWSMtx before any mesh.
    if (!mikupan_hidden_game_tick) MikuPan_PredictFinderBeforeDraw();
#endif

    if (disp3d_all == 0)
    {
        return;
    }

    draw_source_token = MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_MAIN_SCENE, room_wrk.disp_no[0], 0);

    if (dbg_wrk.disp_3d_textrans != 0)
    {
        SgTEXTransEnable();
    }
    else
    {
        SgTEXTransDisenable();
    }

    SetEnvironment();
    CalcGirlCoord();

#ifdef __vita__
    GrainBeginFrame();
    if (!Gra3dHiddenVisualTick() && disp3d_girl != 0 && pgirlbase != NULL &&
        !MikuPan_IsTofuModeEnabled())
    {
        const int hide_player = ((plyr_wrk.sta & 0x10) != 0) ||
                                MikuPan_FirstPersonShouldHidePlayerModel();
        const int room0 = room_wrk.disp_no[0];
        const int room1 = room_wrk.disp_no[1];
        const int has_mirror =
            disp3d_mirror != 0 &&
            ((room0 != 0xff && room_addr_tbl[room0].near_sgd != NULL &&
              (((HeaderSection *)room_addr_tbl[room0].near_sgd)->kind & 2)) ||
             (room1 != 0xff && room_addr_tbl[room1].near_sgd != NULL &&
              (((HeaderSection *)room_addr_tbl[room1].near_sgd)->kind & 2)));
        if (!hide_player || has_mirror)
        {
            MikuPan_SgBeginAsyncWeightedSkin(pgirlbase);
        }
    }
#endif

    disp_room = room_wrk.disp_no[0];

    if (disp_room != 0xff && room_addr_tbl[disp_room].near_sgd != NULL)
    {
        FogSelection(disp_room);
        SgReadLights(
            room_addr_tbl[disp_room].near_sgd,
            room_addr_tbl[disp_room].lit_data,
            room_ambient_light,
            room_pararell_light,
            3,
            room_point_light,
            16,
            room_spot_light,
            16
            );

        MikuPan_VitaSectionScope vita_sect_mesh_3d(MIKUPAN_VITA_SECT_MESH_3D);
        MikuPan_VitaSectionScope vita_sect_room_3d(MIKUPAN_VITA_SECT_ROOM_3D);
        Gra3dDrawMirrorRooms(&camera, SceneSortUnit);
    }

    search_num2 = 0;
    search_num = 0;

    /* Coarse vita_sections scopes: a handful of clock reads per frame instead
     * of one pair per mesh draw (MikuPan_RenderMeshType* only times itself
     * when no MESH_3D scope is open). */
    {
        MikuPan_VitaSectionScope vita_sect_mesh_3d(MIKUPAN_VITA_SECT_MESH_3D);
        MikuPan_VitaSectionScope vita_sect_room_3d(MIKUPAN_VITA_SECT_ROOM_3D);
        DrawRoom(-1);
#ifdef __vita__
        MikuPan_SgFinishAsyncWeightedSkin();
        if (!mikupan_hidden_game_tick) GrainTrySubmit();
#endif
        DrawFurniture(-1);
    }
    CheckDMATrans();

    if (disp3d_2ddraw != 0)
    {
        int effect_source_token = MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_EFFECT_2D, GRA2D_CALL_IG0, 0);
        gra2dDraw(GRA2D_CALL_IG0);
        MikuPan_DrawSourcePop(effect_source_token);
    }

    PlyrAcsAlphaCtrl();
    SetEnvironment();
#ifdef __vita__
    GrainFinish();
    Gra3dEnemyPrepSubmit();
#endif
    {
        MikuPan_VitaSectionScope vita_sect_mesh_3d(MIKUPAN_VITA_SECT_MESH_3D);
        {
            MikuPan_VitaSectionScope vita_sect_chara_3d(MIKUPAN_VITA_SECT_CHARA_3D);
            DrawGirl(0);
        }
#ifdef __vita__
        Gra3dEnemyPrepFinish();
#endif
        {
            MikuPan_VitaSectionScope vita_sect_shadow_3d(MIKUPAN_VITA_SECT_SHADOW_3D);
            DrawRoomShadow();
        }
    }
    CheckDMATrans();

    if (disp3d_2ddraw != 0)
    {
        int effect_source_token = MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_EFFECT_2D, GRA2D_CALL_IG1, 0);
        gra2dDraw(GRA2D_CALL_IG1);
        MikuPan_DrawSourcePop(effect_source_token);
    }

    SetEnvironment();

    {
        MikuPan_VitaSectionScope vita_sect_mesh_3d(MIKUPAN_VITA_SECT_MESH_3D);
        MikuPan_VitaSectionScope vita_sect_chara_3d(MIKUPAN_VITA_SECT_CHARA_3D);

        for (i = 0; i < 4; i++)
        {
            DrawEnemy(i);
        }

        for (j = 0; j < 3; j++)
        {
            DrawFlyMove(j);
        }
    }

    CheckDMATrans();
    if (!Gra3dHiddenVisualTick())
    {
        MikuPan_RenderFlashlightDust();
        MikuPan_RenderMapEventHitboxes();
        MikuPan_RenderCameraDebug();
    }
#ifdef __vita__
    MikuPan_SgFinishAsyncWeightedSkin();
#endif
    MikuPan_DrawSourcePop(draw_source_token);
}

int CheckModelBoundingBox(sceVu0FMATRIX lwmtx, sceVu0FVECTOR *bbox)
{
    int i;
    int clip1;
    int xmax_flg;
    int xmin_flg;
    int ymin_flg;
    int ymax_flg;
    sceVu0FVECTOR *tmpvec;
    sceVu0FVECTOR *ed;
    sceVu0FMATRIX tmpmat;
    float fog_max;

    //tmpvec = (sceVu0FVECTOR *)0x70000620;
    //ed = (sceVu0FVECTOR *)0x700006a0; // `ed[i]` can be replaced with `tmpvec[8+i]`

    tmpvec = (sceVu0FVECTOR *)&ps2_virtual_scratchpad[0x620];
    ed = (sceVu0FVECTOR *)&ps2_virtual_scratchpad[0x6a0]; // `ed[i]` can be replaced with `tmpvec[8+i]`

    _SetMulMatrix(*(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), lwmtx);
    //_SetMulMatrix(SgCMVtx, lwmtx);

#ifdef __vita__
    // Keep culled bounds visible to the debugger. The game still computes
    // the skeleton and the VU clip matrices regardless of visibility.
    const bool draw_bounds = MikuPan_IsBoundingBoxRendering();
    if (draw_bounds)
#endif
    {
        MikuPan_SetModelTransformMatrix(lwmtx);
        DrawBoundingBox(bbox);
    }

    if (clip_value_check != 0)
    {
#if defined(__vita__) && (defined(__ARM_NEON__) || defined(__ARM_NEON))
        if (ClipBoxValueNeon(ed, bbox, tmpvec))
        {
            return 0;
        }
#else
        clip1 = 0x3f;

        for (i = 0; i < 8; i++)
        {
            clip1 &= BoundClipQ(ed[i], tmpvec[i], bbox[i]);
        }

        if (clip1 != 0)
        {
            return 0;
        }
#endif

        ymax_flg = 1;
        ymin_flg = 1;
        xmax_flg = 1;
        xmin_flg = 1;

        for (i = 0; i < 8; i++)
        {
            if (clip_value[0] < tmpvec[i][0])
            {
                xmin_flg = 0;
            }

            if (tmpvec[i][0] < clip_value[1])
            {
                xmax_flg = 0;
            }

            if (clip_value[2] < tmpvec[i][1])
            {
                ymin_flg = 0;
            }

            if (tmpvec[i][1] < clip_value[3])
            {
                ymax_flg = 0;
            }
        }

        if (xmin_flg | xmax_flg | ymin_flg | ymax_flg)
        {
            return 0;
        }
    }
    else
    {
        clip1 = 0x3f;

        for (i = 0; i < 8; i++)
        {
            clip1 &= BoundClip(ed[i], bbox[i]);
        }

        if (clip1 != 0)
        {
            return 0;
        }
    }

    _SetMulMatrix(SgWSMtx, lwmtx);

    Vu0ApplyVectorInline(tmpvec[0], bbox[0]);
    Vu0ApplyVectorInline(tmpvec[1], bbox[1]);
    Vu0ApplyVectorInline(tmpvec[2], bbox[2]);
    Vu0ApplyVectorInline(tmpvec[3], bbox[3]);
    Vu0ApplyVectorInline(tmpvec[4], bbox[4]);
    Vu0ApplyVectorInline(tmpvec[5], bbox[5]);
    Vu0ApplyVectorInline(tmpvec[6], bbox[6]);
    Vu0ApplyVectorInline(tmpvec[7], bbox[7]);

    fog_max = 40.0f;

    for (i = 0; i < 8; i++)
    {
        if (fog_max - fog_value[2] < fog_value[3] / tmpvec[i][3])
        {
#ifdef __vita__
            if (!draw_bounds)
                MikuPan_SetModelTransformMatrix(lwmtx);
#endif
            return 1;
        }
    }

    return 0;
}

void CalcGirlCoord()
{
    HeaderSection *hs;
    SgCOORDUNIT *cp;
    float grot;
    static float tmprot = 0.0f;
    ShadowHandle shandle;
    SgCOORDUNIT oldcoord;

    hs = (HeaderSection *)pgirlbase;
    cp = GetCoordP(hs);

    if ((ingame_wrk.stts & INGAME_STTS_UPDATE_PAUSE || ingame_wrk.stts & INGAME_STTS_GAMEPLAY_LOCK)
        == 0)
    {
        movGetMoveval(ani_mdl, motGetNowFrame(&ani_mdl[0].mot) / 2);

        if (ani_mdl[0].anm.playnum == 67)
        {
            motSetCoordCamera(ani_mdl);
        }
        else if (motSetCoord(ani_mdl, 0xff) != 0)
        {
            plyr_wrk.sta |= 0x20;
            plyr_wrk.mvsta &= ~0x200000;
        }

        mimPlyrMepatiCtrl();
        mimSetVertex(ani_mdl);
    }

    sceVu0UnitMatrix(cp->matrix);

    cp->matrix[0][0] = cp->matrix[1][1] = cp->matrix[2][2] = 25.0f / manmdl_dat[plyr_mdl_no].scale;

    grot = plyr_wrk.move_box.rot[1];
    if (PI < plyr_wrk.move_box.rot[1])
    {
        grot = plyr_wrk.move_box.rot[1] - PI2;
    }

    sceVu0RotMatrixX(cp->matrix, cp->matrix, PI);
    sceVu0RotMatrixY(cp->matrix, cp->matrix, grot);
    Vu0CopyVector(cp->matrix[3], plyr_wrk.move_box.pos);

    cp->matrix[3][3] = 1.0f;

#ifdef __vita__
    /* motPlayerActCtrl() writes bones 1/13 only while neither pause nor the
     * gameplay lock bit is set. With writes, a partial input pass feeds it and
     * the full pass below rebuilds every bone; without writes the single full
     * pass here is already the final pose and the second pass is a bit-exact
     * recompute that can be dropped. */
    if ((ingame_wrk.stts & (INGAME_STTS_UPDATE_PAUSE | INGAME_STTS_GAMEPLAY_LOCK)) == 0)
    {
        CalcPlayerActInputCoordinate(cp, hs->blocks - 1);
    }
    else
    {
        CalcCharacterCoordinate(cp, hs->blocks - 1);
    }
#else
    CalcCoordinate(cp, hs->blocks - 1);
#endif

    if (motPlayerActCtrl(cp) != 0)
    {
        plyr_wrk.sta |= 0x20;
    }

#ifdef __vita__
    if ((ingame_wrk.stts & (INGAME_STTS_UPDATE_PAUSE | INGAME_STTS_GAMEPLAY_LOCK)) == 0)
#endif
    {
        CalcCharacterCoordinate(cp, hs->blocks - 1);
    }

    GetMdlWaistPos(plyr_wrk.bwp, ani_mdl, plyr_mdl_no);
    GetPlyrAcsLightPos(plyr_wrk.spot_pos, ani_mdl);
}

u_int search_num = 0;
u_int search_num2 = 0;

static void WriteTofuVertex(float *dst, const sceVu0FVECTOR pos, const float *color)
{
    dst[0] = color[0];
    dst[1] = color[1];
    dst[2] = color[2];
    dst[3] = color[3];
    dst[4] = pos[0];
    dst[5] = pos[1];
    dst[6] = pos[2];
    dst[7] = 1.0f;
}

static void AddTofuTriangle(float *buffer,
                            int *vertex_count,
                            const sceVu0FVECTOR *projected,
                            int i0,
                            int i1,
                            int i2,
                            const float *color)
{
    WriteTofuVertex(buffer + ((*vertex_count)++ * 8), projected[i0], color);
    WriteTofuVertex(buffer + ((*vertex_count)++ * 8), projected[i1], color);
    WriteTofuVertex(buffer + ((*vertex_count)++ * 8), projected[i2], color);
}

static void AddTofuQuad(float *buffer,
                        int *vertex_count,
                        const sceVu0FVECTOR *projected,
                        int i0,
                        int i1,
                        int i2,
                        int i3,
                        const float *color)
{
    AddTofuTriangle(buffer, vertex_count, projected, i0, i1, i2, color);
    AddTofuTriangle(buffer, vertex_count, projected, i2, i1, i3, color);
}

static float ClampTofuColor(float value)
{
    if (value < 0.0f)
    {
        return 0.0f;
    }

    if (value > 1.0f)
    {
        return 1.0f;
    }

    return value;
}

static void BuildTofuColor(float *dst, const float *base, float scale)
{
    dst[0] = ClampTofuColor(base[0] * scale);
    dst[1] = ClampTofuColor(base[1] * scale);
    dst[2] = ClampTofuColor(base[2] * scale);
    dst[3] = 1.0f;
}

static void SetTofuLocalVertex(sceVu0FVECTOR dst, float x, float y, float z)
{
    dst[0] = x;
    dst[1] = y;
    dst[2] = z;
    dst[3] = 1.0f;
}

static int AddTofuMouthSegment(sceVu0FVECTOR *vertices,
                               int *vertex_count,
                               float x0,
                               float y0,
                               float x1,
                               float y1)
{
    const float z = -8.7f;
    const float half_width = 0.45f;
    float dx = x1 - x0;
    float dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    float nx;
    float ny;
    int base = *vertex_count;

    if (len <= 0.0001f)
    {
        nx = 0.0f;
        ny = half_width;
    }
    else
    {
        nx = (-dy / len) * half_width;
        ny = ( dx / len) * half_width;
    }

    SetTofuLocalVertex(vertices[base + 0], x0 + nx, y0 + ny, z);
    SetTofuLocalVertex(vertices[base + 1], x0 - nx, y0 - ny, z);
    SetTofuLocalVertex(vertices[base + 2], x1 + nx, y1 + ny, z);
    SetTofuLocalVertex(vertices[base + 3], x1 - nx, y1 - ny, z);

    *vertex_count += 4;
    return base;
}

static int AddTofuMouthVertices(sceVu0FVECTOR *vertices,
                                int *vertex_count,
                                int *mouth_indices)
{
    if (plyr_wrk.hp >= 400)
    {
        mouth_indices[0] = AddTofuMouthSegment(vertices, vertex_count,
                                               -4.2f, 36.7f, -1.4f, 35.4f);
        mouth_indices[1] = AddTofuMouthSegment(vertices, vertex_count,
                                               -1.4f, 35.4f,  1.4f, 35.4f);
        mouth_indices[2] = AddTofuMouthSegment(vertices, vertex_count,
                                                1.4f, 35.4f,  4.2f, 36.7f);
        return 3;
    }

    if (plyr_wrk.hp >= 150)
    {
        mouth_indices[0] = AddTofuMouthSegment(vertices, vertex_count,
                                               -4.0f, 36.0f, 4.0f, 36.0f);
        return 1;
    }

    mouth_indices[0] = AddTofuMouthSegment(vertices, vertex_count,
                                           -4.2f, 35.4f, -1.4f, 36.7f);
    mouth_indices[1] = AddTofuMouthSegment(vertices, vertex_count,
                                           -1.4f, 36.7f,  1.4f, 36.7f);
    mouth_indices[2] = AddTofuMouthSegment(vertices, vertex_count,
                                            1.4f, 36.7f,  4.2f, 35.4f);
    return 3;
}

static void DrawPlayerTofu(SgCOORDUNIT *cp)
{
    static const sceVu0FVECTOR tofu_vertices[] =
    {
        {-11.5f,  0.0f, -8.5f, 1.0f},
        { 11.5f,  0.0f, -8.5f, 1.0f},
        {-11.5f, 62.0f, -8.5f, 1.0f},
        { 11.5f, 62.0f, -8.5f, 1.0f},
        {-11.5f,  0.0f,  8.5f, 1.0f},
        { 11.5f,  0.0f,  8.5f, 1.0f},
        {-11.5f, 62.0f,  8.5f, 1.0f},
        { 11.5f, 62.0f,  8.5f, 1.0f},

        {-4.7f,  44.5f, -8.7f, 1.0f},
        {-2.7f,  44.5f, -8.7f, 1.0f},
        {-4.7f,  48.0f, -8.7f, 1.0f},
        {-2.7f,  48.0f, -8.7f, 1.0f},
        { 2.7f,  44.5f, -8.7f, 1.0f},
        { 4.7f,  44.5f, -8.7f, 1.0f},
        { 2.7f,  48.0f, -8.7f, 1.0f},
        { 4.7f,  48.0f, -8.7f, 1.0f},
    };
    static const float face_color[]  = {0.04f, 0.035f, 0.03f, 1.0f};

    const float *base_color;
    float front_color[4] = {0};
    float back_color[4] = {0};
    float side_color[4] = {0};
    float top_color[4] = {0};
    sceVu0FVECTOR local_vertices[32];
    sceVu0FMATRIX local_clip;
    sceVu0FVECTOR projected[32];
    float buffer[80 * 8];
    int local_count = (int)(sizeof(tofu_vertices) / sizeof(tofu_vertices[0]));
    int mouth_indices[3];
    int mouth_count;
    int out = 0;
    int i;

    memcpy(local_vertices, tofu_vertices, sizeof(tofu_vertices));
    mouth_count = AddTofuMouthVertices(local_vertices, &local_count, mouth_indices);

    base_color = MikuPan_GetTofuColor();
    BuildTofuColor(front_color, base_color, 1.0f);
    BuildTofuColor(back_color,  base_color, 0.84f);
    BuildTofuColor(side_color,  base_color, 0.91f);
    BuildTofuColor(top_color,   base_color, 1.12f);

    sceVu0MulMatrix(local_clip, *(sceVu0FMATRIX *)MikuPan_GetWorldClipView(), cp->matrix);
    sceVu0RotTransPersNF(projected, local_clip, local_vertices, local_count, 0);

    for (i = 0; i < local_count; i++)
    {
        if (projected[i][3] <= 0.0f)
        {
            return;
        }

        projected[i][3] = 1.0f;
    }

    AddTofuQuad(buffer, &out, projected, 0, 1, 2, 3, front_color);
    AddTofuQuad(buffer, &out, projected, 5, 4, 7, 6, back_color);
    AddTofuQuad(buffer, &out, projected, 4, 0, 6, 2, side_color);
    AddTofuQuad(buffer, &out, projected, 1, 5, 3, 7, side_color);
    AddTofuQuad(buffer, &out, projected, 2, 3, 6, 7, top_color);
    AddTofuQuad(buffer, &out, projected, 4, 5, 0, 1, back_color);

    AddTofuQuad(buffer, &out, projected, 8, 9, 10, 11, face_color);
    AddTofuQuad(buffer, &out, projected, 12, 13, 14, 15, face_color);

    for (i = 0; i < mouth_count; i++)
    {
        int index = mouth_indices[i];
        AddTofuQuad(buffer, &out, projected,
                    index + 0, index + 1, index + 2, index + 3,
                    face_color);
    }

    MikuPan_RenderSolidUntexturedTriangles3D(buffer, out, MIKUPAN_DEPTH_LEQUAL);
}

void DrawGirl(int in_mirror)
{
#ifdef MIKUPAN_VITA_LOT4_DIAG
    Lot4::Scope section4(in_mirror ? Lot4::MirrorGirl : Lot4::MainGirl);
#endif
    HeaderSection *hs;
    SgCOORDUNIT *cp;
    float grot;
    ShadowHandle shandle;
    sceVu0FVECTOR goffset;
    u_int i;
    sceVu0FMATRIX transmtx;
    sceVu0FVECTOR tgirlbox[8];
    u_int *dssearch_models[30];
    u_int dsearch_num;
    sceVu0FMATRIX tmpmat;
    sceVu0FVECTOR tmpvec;
    sceVu0FVECTOR tmpvec2;
    int hide_player_model;
    int perf_drawgirl_rendered = 0;
    int perf_drawgirl_tofu = 0;
    int draw_source_token;
    int shadow_source_token;

    dsearch_num = 0;
    draw_source_token = MikuPan_DrawSourcePush(in_mirror != 0 ? MIKUPAN_DRAW_SOURCE_DRAWGIRL_MIRROR : MIKUPAN_DRAW_SOURCE_DRAWGIRL_NORMAL, 0, 0);
    hide_player_model =
        ((plyr_wrk.sta & 0x10) != 0) ||
        MikuPan_FirstPersonShouldHidePlayerModel();

    hs = (HeaderSection *)pgirlbase;
    cp = GetCoordP(hs);

    const bool hidden_visual = Gra3dHiddenVisualTick();
    if (!hidden_visual)
    {
        Vu0SubVector(goffset, plyr_wrk.bwp, plyr_wrk.move_box.pos);
        sceVu0UnitMatrix(transmtx);

        transmtx[3][0] = goffset[0];
        transmtx[3][1] = 0.0f;
        transmtx[3][2] = goffset[2];

        _SetMulMatrix(transmtx, cp->matrix);

        Vu0ApplyVectorInline(tgirlbox[0], girlbox[0]);
        Vu0ApplyVectorInline(tgirlbox[1], girlbox[1]);
        Vu0ApplyVectorInline(tgirlbox[2], girlbox[2]);
        Vu0ApplyVectorInline(tgirlbox[3], girlbox[3]);
        Vu0ApplyVectorInline(tgirlbox[4], girlbox[4]);
        Vu0ApplyVectorInline(tgirlbox[5], girlbox[5]);
        Vu0ApplyVectorInline(tgirlbox[6], girlbox[6]);
        Vu0ApplyVectorInline(tgirlbox[7], girlbox[7]);

        sceVu0UnitMatrix(transmtx);
    }

    if ((!hide_player_model || in_mirror != 0)
        && !hidden_visual
        && CheckModelBoundingBox(transmtx, tgirlbox) != 0)
    {
        SetMyLightObj(&girls_light, &plyr_wrk.mylight, GetCurrentCameraZDir(), plyr_wrk.bwp);

        if (disp3d_girl == 0)
        {
            MikuPan_PerfRecordDrawGirl(in_mirror, 0, hide_player_model, 0);
            MikuPan_DrawSourcePop(draw_source_token);
            return;
        }

        ManTexflush();
        {
            MikuPan_VitaSectionScope vita_sect_girl_body(MIKUPAN_VITA_SECT_GIRL_BODY);

            if (MikuPan_IsTofuModeEnabled())
            {
                perf_drawgirl_tofu = 1;
                DrawPlayerTofu(cp);
            }
            else
            {
                SgSortUnitKind(hs, -1);
                DrawGirlSubObj(ani_mdl[0].mpk_p, 0x7f);
            }
        }
        perf_drawgirl_rendered = 1;

        {
            MikuPan_VitaSectionScope vita_sect_girl_acs(MIKUPAN_VITA_SECT_GIRL_ACS);

            if (in_mirror != 0
                || (plyr_wrk.mode != 1 && !MikuPan_FirstPersonActive()))
            {
                DispPlyrAcs(pgirlbase, pgirlacs[0], &plyracs_ctrl[0], 6);
            }

            DispPlyrAcs(pgirlbase, pgirlacs[1], &plyracs_ctrl[1], 5);
        }
    }

    MikuPan_PerfRecordDrawGirl(in_mirror, perf_drawgirl_rendered, hide_player_model, perf_drawgirl_tofu);

    if (disp3d_girl == 0 || disp3d_girl_shadow == 0 || !pgirlshadow || hide_player_model || in_mirror != 0
        || (plyr_wrk.sta & 0x1 && map_wrk.mirror_flg != 0x0))
    {
        MikuPan_DrawSourcePop(draw_source_token);
        return;
    }

    /* Closes when DrawGirl() returns. */
    MikuPan_VitaSectionScope vita_sect_girl_shd(MIKUPAN_VITA_SECT_GIRL_SHD);

    if (room_wrk.disp_no[0] == 0x18 || (room_wrk.disp_no[0] == 0x3 && plyr_wrk.move_box.pos[1] <= -1200.0f))
    {
        SetShadowAssignGroup(1);
    }
    else
    {
        SetShadowAssignGroup(-1);
    }

    for (i = 0; i < search_num; i++)
    {
        dssearch_models[i] = ssearch_models[i];
        dsearch_num++;
    }

    for (i = 0; i < search_num2; i++)
    {
        dssearch_models[i + search_num] = ssearch_models2[i];
        dsearch_num++;
    }

    shandle.shadow_model = pgirlshadow;
    shandle.smodel_num = -1;
    shandle.search_model = (void **)dssearch_models;
    shandle.bbox = girlbox;
    shandle.search_num = dsearch_num;
    shandle.source_model = NULL;

    if (plyr_wrk.shadow_direction[3] == 1.0f)
    {
        Vu0CopyVector(shandle.direction, plyr_wrk.shadow_direction);
    }
    else
    {
        grot = plyr_wrk.move_box.rot[1];
        if (PI < plyr_wrk.move_box.rot[1])
        {
            grot = plyr_wrk.move_box.rot[1] - PI2;
        }

        sceVu0UnitMatrix(tmpmat);
        sceVu0RotMatrixY(tmpmat, tmpmat, grot);

        tmpvec[0] = 0.0f;
        tmpvec[1] = -2.0f;
        tmpvec[2] = 1.0f;
        tmpvec[3] = 1.0f;

        sceVu0ApplyMatrix(tmpvec, tmpmat, tmpvec);
        if (room_wrk.mylight[0].spot_num > 0)
        {
            sceVu0ScaleVector(tmpvec2, room_wrk.mylight[0].spot[0].direction, -1.0f);

            _NormalizeVector(tmpvec2, tmpvec2);

            sceVu0ScaleVector(tmpvec, tmpvec, 0.8f);
            sceVu0ScaleVector(tmpvec2, tmpvec2, 0.2f);
            sceVu0AddVector(tmpvec, tmpvec, tmpvec2);
        }

        _NormalizeVector(tmpvec, tmpvec); // wrong number of args, intially had 3x tmpvec
        tmpvec[1] = -1.0f;

        Vu0CopyVector(shandle.direction, tmpvec);
    }

    shandle.color[0] = 0x80;
    shandle.color[1] = 0x80;
    shandle.color[2] = 0x80;
    shandle.color[3] = 0x40;
    shandle.camera = nowcamera;

    shadow_source_token = MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_PLAYER_SHADOW, 0, 0);
    // Both ticks update the pose for the next visible tick's pre-pass.
    ShadowRememberPlayerCaster(pgirlshadow, girlbox, shandle.direction, shandle.color);
    if (!hidden_visual)
    {
        DrawShadowPlayer(&shandle, SetEnvironment);
    }
    MikuPan_DrawSourcePop(shadow_source_token);

    nowcamera = shandle.camera;

    SetEnvironment();
    SetShadowAssignGroup(-1);
    MikuPan_DrawSourcePop(draw_source_token);
}

int DrawEnemy(int no)
{
#ifdef MIKUPAN_VITA_LOT4_DIAG
    Lot4::Scope section4(Lot4::EnemyDraw);
#endif
    int i;
    int j;
    u_int *tmpModelp;
    SgCOORDUNIT *cp;
    float scale;
    u_int mdl_no;
    sceVu0FVECTOR ebox[8];
    MANMDL_DAT *mdat;
    ANI_CTRL *ani_ctrl;
    sceVu0FVECTOR offset;
    HeaderSection *hs;
    int draw_source_token;
    int visible;
#ifdef __vita__
    int prep_ready;
    int prep_morph_done;
    int core_motion_done;
#else
    static int g_enemy_old_frame_counter[4] = {-1, -1, -1, -1};
#endif

    j = no;

    if (ene_display[j] == 0 || ene_wrk[j].dat == NULL)
    {
        return 0;
    }

    mdl_no = ene_wrk[j].dat->mdl_no;

    ani_ctrl = motGetAniMdl(j);
    if (ani_ctrl == NULL)
    {
        return 0;
    }

    tmpModelp = ani_ctrl->base_p;

#ifdef __vita__
    const auto &prepared = g_enemy_prep_job.item[j];
    const bool same_actor = prepared.ani_ctrl == ani_ctrl && prepared.model == tmpModelp &&
                            prepared.mdl_no == mdl_no;
    prep_ready = same_actor && Gra3dEnemyPrepReady(j);
    prep_morph_done = same_actor && g_enemy_prep_ready_frame == disp_frame_counter &&
                      g_enemy_prep_job.item[j].active &&
                      g_enemy_prep_job.item[j].morph_done;
    core_motion_done = same_actor && g_enemy_motion_core_frame[j] == disp_frame_counter;
#endif

    if (
        disp_frame_counter != g_enemy_old_frame_counter[j] &&
        (ingame_wrk.stts & INGAME_STTS_UPDATE_PAUSE) == 0 &&
        (ingame_wrk.stts & INGAME_STTS_GAMEPLAY_LOCK) == 0
    )
    {
        MikuPan_VitaSectionScope vita_sect_ene_mot(MIKUPAN_VITA_SECT_ENE_MOT);

        ani_ctrl->mot.reso = ene_wrk[j].ani_reso;

        if (ani_ctrl->tanm_p != 0)
        {
            motEneTexAnm(ani_ctrl, mdl_no);
        }

#ifdef __vita__
        if (!core_motion_done)
        {
#endif
            if (motSetCoord(ani_ctrl, j) != 0)
            {
                ene_wrk[j].sta |= 0x40000000;
            }
#ifdef __vita__
        }
        else if (g_enemy_motion_end[j])
        {
            ene_wrk[j].sta |= 0x40000000;
        }

        if (!prep_morph_done)
#endif
        {
            mimSetVertex(ani_ctrl);
        }
    }

    if (tmpModelp == 0)
    {
        return 0;
    }

    draw_source_token = MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_ENEMY, no, mdl_no);

    mdat = &manmdl_dat[mdl_no];

    hs = (HeaderSection *)tmpModelp;
    cp = GetCoordP(hs);
    scale = mdat->scale;

#ifdef __vita__
    if (!prep_ready)
#endif
    {
        Gra3dEnemySetRootMatrix(j, cp, scale);
        Gra3dEnemyBuildBox(ebox, mdat->scale);
    }

    {
        MikuPan_VitaSectionScope vita_sect_ene_mot(MIKUPAN_VITA_SECT_ENE_MOT);

#ifdef __vita__
        if (prep_ready)
        {
            /* Publish at the original point in DrawEnemy: effect and IG1 code
             * must not observe next-frame positions earlier than before. */
            Gra3dEnemyPublishMpos(j);
        }
        else
#endif
        {
            CalcCharacterCoordinate(cp, hs->blocks - 1);

            GetMdlNeckPos(ene_wrk[j].mpos.p0, ani_ctrl, mdl_no);
            GetMdlWaistPos(ene_wrk[j].mpos.p1, ani_ctrl, mdl_no);
            GetMdlShldPos(ene_wrk[j].mpos.p2,ani_ctrl, 0);
            GetMdlShldPos(ene_wrk[j].mpos.p3,ani_ctrl, 1);
            GetMdlLegPos(ene_wrk[j].mpos.p4,ani_ctrl,mdl_no);
        }
    }

    if (mdl_no == 0x25)
    {
        GetToushuKatanaPos(sword_line[0], sword_line[1], ani_ctrl);
        SetSwordLine();
    }

    offset[0] = 0;
    offset[1] = 0;
    offset[2] = 0;
    offset[3] = 0;

#ifdef __vita__
    visible = prep_ready ? g_enemy_prep_job.item[j].visible :
                           CheckModelBoundingBox(cp[manmdl_dat[mdl_no].waist_id].lwmtx, ebox);
#else
    visible = CheckModelBoundingBox(cp[manmdl_dat[mdl_no].waist_id].lwmtx, ebox);
#endif

    if (visible)
    {
        MikuPan_VitaSectionScope vita_sect_ene_drw(MIKUPAN_VITA_SECT_ENE_DRW);

        const int hidden_visual = Gra3dHiddenVisualTick();

        if (!hidden_visual)
        {
            SetMyLightObj(&enemy_light, &ene_wrk[j].mylight, GetCurrentCameraZDir(), ene_wrk[j].mpos.p0);
        }

        if (disp3d_enemy != 0
#ifdef __vita__
            && (no == EWRK_AUTO || !MikuPan_VitaFinderDiagSkip(MIKUPAN_FINDER_SKIP_GHOST))
#endif
        )
        {
            ManmdlSetAlpha(tmpModelp, ene_wrk[j].tr_rate);

            if (!hidden_visual)
            {
                ManTexflush();
                SgSortUnitKind(tmpModelp,-1);
            }

#ifdef __vita__
            if (!prep_ready || !g_enemy_prep_job.item[j].cloth_done)
#endif
            {
                acsClothCtrl(ani_ctrl,ani_ctrl->mpk_p,mdl_no, 0);
            }

            if (!hidden_visual)
            {
                if (motCheckTrRateMdl(mdl_no) != 0)
                {
                    DrawEneSubObj(ani_ctrl->mpk_p, ene_wrk[j].tr_rate, ene_wrk[j].tr_rate2);
                }
                else
                {
                    DrawEneSubObj(ani_ctrl->mpk_p, ene_wrk[j].tr_rate, ene_wrk[j].tr_rate);
                }
            }
        }
    }

    g_enemy_old_frame_counter[j] = disp_frame_counter;

    MikuPan_DrawSourcePop(draw_source_token);
    return 1;
}

int DrawFlyMove(int work_no)
{
    SgCOORDUNIT *cp;
    u_int *tmpModelp;
    u_int no;
    float grot;
    HeaderSection *hs;
    int draw_source_token;


#ifdef __vita__
    if (MikuPan_VitaFinderDiagSkip(MIKUPAN_FINDER_SKIP_GHOST))
        return 0;
#endif
    if (fly_display[work_no] == 0)
    {
        return 0;
    }

    no = fly_wrk[work_no].dat->mdl_no;
    tmpModelp = (u_int *)pmanmodel[no];

    if (tmpModelp == NULL)
    {
        return 0;
    }

    draw_source_token = MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_FLY_MOVE, work_no, no);

    hs = (HeaderSection *)tmpModelp;
    cp = GetCoordP(hs);

    sceVu0UnitMatrix(cp->matrix);
    sceVu0RotMatrixX(cp->matrix, runit_mtx, PI);

    grot = fly_wrk[work_no].move_box.rot[1];
    if (PI < grot)
    {
        grot = grot - PI2;
    }

    sceVu0RotMatrixY(cp->matrix, cp->matrix, grot);
    LocalRotMatrixY(cp->matrix, cp->matrix, PI);
    Vu0CopyVector(cp->matrix[3], fly_wrk[work_no].move_box.pos);

    cp->matrix[3][3] = 1.0f;

    if (Gra3dHiddenVisualTick())
    {
        MikuPan_DrawSourcePop(draw_source_token);
        return 1;
    }

    CalcCoordinate(cp, hs->blocks - 1);
    ManmdlSetAlpha(tmpModelp, ene_wrk[fly_wrk[work_no].ene].tr_rate);
    SetMyLightObj(&enemy_light, &ene_wrk[fly_wrk[work_no].ene].mylight, GetCurrentCameraZDir(), ene_wrk[fly_wrk[work_no].ene].mpos.p0);
    SgSortUnitKind(tmpModelp, -1);

    MikuPan_DrawSourcePop(draw_source_token);
    return 1;
}

MIKUPAN_NAMESPACE_END
