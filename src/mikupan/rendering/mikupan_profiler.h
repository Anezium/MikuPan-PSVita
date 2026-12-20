#include "mikupan/mikupan_region.h"
#ifndef MIKUPAN_PROFILER_H
#define MIKUPAN_PROFILER_H

#include "SDL3/SDL_stdinc.h"  /* Uint64 */
#include "SDL3/SDL_timer.h"   /* SDL_GetPerformanceCounter — used by MIKUPAN_PERF_SCOPE */
#include "mikupan_gl_compat.h"


MIKUPAN_NAMESPACE_BEGIN

#ifdef __cplusplus
MIKUPAN_EXTERN_C {
#endif

    /// CPU section IDs (must match MikuPan_PerfSection in mikupan_profiler.h)
#define MP_PERF_MESH_RENDER 0
#define MP_PERF_SPRITE_RENDER 1
#define MP_PERF_BATCH_FLUSH 2
#define MP_PERF_DRAWUI 3
#define MP_PERF_RENDERUI 4
#define MP_PERF_DRAW_SUBMIT 5
#define MP_PERF_BUFFER_UPLOAD 6
#define MP_PERF_STATE_CHANGE 7

    /// Sub-sections decomposing MP_PERF_STATE_CHANGE (sum ≈ STATE_CHANGE).
#define MP_PERF_SC_SHADER 8
#define MP_PERF_SC_TEXTURE 9
#define MP_PERF_SC_RS3D 10
#define MP_PERF_SC_VAO 11

    /// Per-mesh-type sub-sections decomposing MP_PERF_MESH_RENDER.
#define MP_PERF_MESH_0x2 12
#define MP_PERF_MESH_0xA 13
#define MP_PERF_MESH_0x10 14
#define MP_PERF_MESH_0x12 15
#define MP_PERF_MESH_0x32 16
#define MP_PERF_MESH_0x82 17

    /// Sub-sections decomposing MP_PERF_SC_TEXTURE — where MikuPan_SetTexture
/// spends its time.
#define MP_PERF_TEX_RESOLVE 18
#define MP_PERF_TEX_BIND 19

    /// "Other / unknown" breakdown — uninstrumented PS2/SG scene-graph emulation.
#define MP_PERF_SKIN_PREP 20
#define MP_PERF_COORD_CALC 21
#define MP_PERF_LIGHT_SETUP 22

/// CPU section IDs for the per-section perf graph. Stable integers — the UI
/// panel feeds matching values into MikuPan_PerfGetSectionMs(). Append new
/// IDs at the end so existing IDs keep their values.
typedef enum
{
    PERF_SECT_MESH_RENDER = 0,    ///< total time in MikuPan_RenderMeshType* calls (outer)
    PERF_SECT_SPRITE_RENDER,      ///< total time in 2D sprite/UI draws
    PERF_SECT_BATCH_FLUSH,        ///< MikuPan_FlushMeshBatch / FlushTexturedSpriteBatch
    PERF_SECT_DRAWUI,             ///< MikuPan_DrawUi (game UI text + ImGui submission)
    PERF_SECT_RENDERUI,           ///< MikuPan_RenderUi (ImGui actual render)
    PERF_SECT_DRAW_SUBMIT,        ///< wall-clock spent inside glDrawElements/glDrawArrays
    PERF_SECT_BUFFER_UPLOAD,      ///< wall-clock in stream-upload helper (map+memcpy+unmap)
    PERF_SECT_STATE_CHANGE,       ///< wall-clock in shader/texture/render-state setters (outer)
    PERF_SECT_SC_SHADER,          ///< sub: glUseProgram / MikuPan_SetCurrentShaderProgram
    PERF_SECT_SC_TEXTURE,         ///< sub: MikuPan_SetTexture (slot lookup + bind)
    PERF_SECT_SC_RS3D,            ///< sub: MikuPan_SetRenderState3D (depth/cull/blend)
    PERF_SECT_SC_VAO,             ///< sub: MikuPan_BindVAO (glBindVertexArray)
    /// Per-mesh-type sub-sections of MESH_RENDER. Their sum is approximately
    /// MESH_RENDER minus the dispatch/early-return overhead.
    PERF_SECT_MESH_0x2,           ///< sub: MikuPan_RenderMeshType0x2 with mesh_type 0x2
    PERF_SECT_MESH_0xA,           ///< sub: MikuPan_RenderMeshType0x2 with mesh_type 0xA
    PERF_SECT_MESH_0x10,          ///< sub: MikuPan_RenderMeshType0x32 with mesh_type 0x10
    PERF_SECT_MESH_0x12,          ///< sub: MikuPan_RenderMeshType0x32 with mesh_type 0x12
    PERF_SECT_MESH_0x32,          ///< sub: MikuPan_RenderMeshType0x32 with mesh_type 0x32
    PERF_SECT_MESH_0x82,          ///< sub: MikuPan_RenderMeshType0x82
    /// Sub-sections of SC_TEXTURE — answer "where exactly does the texture
    /// state change spend its time?". Their sum is approximately SC_TEXTURE
    /// minus the dispatch overhead between the inner timers.
    PERF_SECT_TEX_RESOLVE,        ///< sub: MikuPan_TexSlots_Resolve (slot lookup; decodes a texture on first use)
    PERF_SECT_TEX_BIND,           ///< sub: MikuPan_BindTexture2DCached (glBindTexture under the cache)
    /// "Other / unknown" breakdown — uninstrumented PS2/SG scene-graph emulation
    /// that runs between frame-start and the timed render calls. These are
    /// mutually-exclusive leaf timers, subtracted from "Other" in the UI.
    PERF_SECT_SKIN_PREP,          ///< SetVUVNData/Post: GPU-skin gather + palette / CPU skin
    PERF_SECT_COORD_CALC,         ///< CalcCoordinate → SetLWS (per-bone world matrices)
    PERF_SECT_LIGHT_SETUP,        ///< SetLightData (per-coord light transform)
    PERF_SECT_COUNT
} MikuPan_PerfSection;

/* ── Section timing ─────────────────────────────────────────────────── */

#ifdef __vita__
// Keep the desktop scopes free even in builds without link-time optimization.
// Vita's coarse sections and optional draw timers are independent.
static inline Uint64 MikuPan_PerfBegin(void) { return 0; }
static inline void MikuPan_PerfEnd(MikuPan_PerfSection sect, Uint64 t0)
{
    (void)sect;
    (void)t0;
}
#else
Uint64 MikuPan_PerfBegin(void);
void   MikuPan_PerfEnd(MikuPan_PerfSection sect, Uint64 t0);
#endif

/// Scope helper state. C++ users wrap this in MikuPan_PerfScopeGuard below;
/// C/GNU users can still use __attribute__((cleanup)).
typedef struct { Uint64 t0; int section; } MikuPan_PerfScope;
void MikuPan_PerfScopeEnd(MikuPan_PerfScope *s);

#ifdef __cplusplus
}

/* On Vita the per-section profiler is a no-op (see MikuPan_PerfBegin/End and
 * MIKUPAN_PERF_SCOPE below), so the guard must not read the counter either:
 * it is a completely zero-cost type there. */
#ifdef __vita__
struct MikuPan_PerfScopeGuard
{
    explicit MikuPan_PerfScopeGuard(int) {}

    ~MikuPan_PerfScopeGuard() {}

    MikuPan_PerfScopeGuard(const MikuPan_PerfScopeGuard&) = delete;
    MikuPan_PerfScopeGuard& operator=(const MikuPan_PerfScopeGuard&) = delete;
};
#else
struct MikuPan_PerfScopeGuard
{
    MikuPan_PerfScope scope;

    explicit MikuPan_PerfScopeGuard(int section)
        : scope{SDL_GetPerformanceCounter(), section}
    {
    }

    ~MikuPan_PerfScopeGuard()
    {
        MikuPan_PerfScopeEnd(&scope);
    }

    MikuPan_PerfScopeGuard(const MikuPan_PerfScopeGuard&) = delete;
    MikuPan_PerfScopeGuard& operator=(const MikuPan_PerfScopeGuard&) = delete;
};
#endif

MIKUPAN_EXTERN_C {
#endif

/// `__LINE__`-suffixed variable name lets the same function declare multiple
/// MIKUPAN_PERF_SCOPE blocks (e.g. an outer aggregate plus a per-dispatch
/// inner section) without redeclaration errors.
#define MIKUPAN_PERF_SCOPE_PASTE_(a, b) a##b
#define MIKUPAN_PERF_SCOPE_PASTE(a, b)  MIKUPAN_PERF_SCOPE_PASTE_(a, b)

#if defined(__vita__)
#define MIKUPAN_PERF_SCOPE(sect) ((void)(sect))
#elif defined(__cplusplus)
#define MIKUPAN_PERF_SCOPE(sect)                                               \
    MikuPan_PerfScopeGuard MIKUPAN_PERF_SCOPE_PASTE(_perf_scope_, __LINE__)(sect)
#elif defined(__GNUC__) || defined(__clang__)
#define MIKUPAN_PERF_SCOPE(sect) \
    MikuPan_PerfScope MIKUPAN_PERF_SCOPE_PASTE(_perf_scope_, __LINE__) \
        __attribute__((cleanup(MikuPan_PerfScopeEnd))) = \
        { SDL_GetPerformanceCounter(), (sect) }
#else
#define MIKUPAN_PERF_SCOPE(sect) \
    MikuPan_PerfScope MIKUPAN_PERF_SCOPE_PASTE(_perf_scope_, __LINE__) = \
        { SDL_GetPerformanceCounter(), (sect) }; \
    (void)MIKUPAN_PERF_SCOPE_PASTE(_perf_scope_, __LINE__)
#endif

/* ── Timed glDraw wrappers ──────────────────────────────────────────── */

/// Each wrapper contributes its CPU-side wall-clock to PERF_SECT_DRAW_SUBMIT
/// so the perf graph can show whether the bottleneck is real driver overhead
/// per-draw vs surrounding code.
void MikuPan_TimedDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices);
void MikuPan_TimedDrawArrays(GLenum mode, GLint first, GLsizei count);

/* ── Vita coarse section timer ──────────────────────────────────────── */

/// Coarse per-frame CPU section accounting for Vita hardware runs. Only a
/// handful of begin/end pairs are stamped per frame (never per draw), using
/// the cheap sceKernelGetProcessTimeLow() vdso counter. Microseconds are
/// accumulated per bucket until MikuPan_VitaSectionStatsConsume() averages
/// and resets them. Non-Vita builds compile every entry point to a no-op.
#define MIKUPAN_VITA_SECT_GAME      0
#define MIKUPAN_VITA_SECT_MENU_2D   1
#define MIKUPAN_VITA_SECT_MESH_3D   2
#define MIKUPAN_VITA_SECT_TEXSLOTS  3
#define MIKUPAN_VITA_SECT_ENDFRAME  4
/// Sub-buckets of MESH_3D, opened together with it by gra3dDraw(): room and
/// furniture (mirror rooms included), characters (player, enemies, fly
/// ghosts) and the room shadow pass. Reported after "other"; they are already
/// part of mesh3d and are not subtracted again.
#define MIKUPAN_VITA_SECT_ROOM_3D   5
#define MIKUPAN_VITA_SECT_CHARA_3D  6
#define MIKUPAN_VITA_SECT_SHADOW_3D 7
/// Sub-buckets of "other", opened with MikuPan_VitaOtherSectionScope. Each
/// one excludes the menu2d, mesh3d and texslots time spent inside it, so the
/// five of them never overlap each other or those buckets, and "rest" (other
/// minus the five) is what no scope covers yet (MapCtrlMain, CameraMain,
/// the non-mesh parts of gra3dDraw, the minimap, pause, ...).
#define MIKUPAN_VITA_SECT_FX_IG01    8  ///< gra2dDraw(IG0/IG1): EffectControl inside gra3dDraw
#define MIKUPAN_VITA_SECT_FX_IG2     9  ///< gra2dDraw(IG2)
#define MIKUPAN_VITA_SECT_LOGIC      10 ///< InGameMain() game logic between IG2 and IG3
#define MIKUPAN_VITA_SECT_FX_IG3     11 ///< EffectControl(IG31) + EffectControl(IG32)
#define MIKUPAN_VITA_SECT_FINDER_HUD 12 ///< InformationDispMain()
/// Inclusive informational timers. They overlap the buckets above (ene, plyr
/// and pht sit inside logic; spr2d sits inside whichever bucket draws the
/// sprite) and are never subtracted from anything.
#define MIKUPAN_VITA_SECT_SPR2D      13 ///< MikuPan_RenderSprite2DInternal
#define MIKUPAN_VITA_SECT_ENE        14 ///< EneCtrlMain()
#define MIKUPAN_VITA_SECT_PLYR       15 ///< PlyrCtrlMain()
#define MIKUPAN_VITA_SECT_PHOTO      16 ///< PhotoCtrl() and PhotoMakeSave/PhotoMakeSave2
/// Inclusive informational splits of chara3d, never subtracted either.
#define MIKUPAN_VITA_SECT_GIRL_BODY  17 ///< DrawGirl(): body sort/skin/draw and sub-objects
#define MIKUPAN_VITA_SECT_GIRL_ACS   18 ///< DrawGirl(): DispPlyrAcs() accessories
#define MIKUPAN_VITA_SECT_GIRL_SHD   19 ///< DrawGirl(): player shadow setup and DrawShadow()
#define MIKUPAN_VITA_SECT_ENE_MOT    20 ///< DrawEnemy(): motion, morph and coordinate update
#define MIKUPAN_VITA_SECT_ENE_DRW    21 ///< DrawEnemy(): visible enemy sort/skin/draw and cloth
/// Frame totals of per-mesh work, wherever it runs (g_body, e_drw, rooms):
/// informational, never subtracted. Timed with MikuPan_VitaSectionTimer.
#define MIKUPAN_VITA_SECT_SV_CALC    22 ///< CalcVertexBuffer(): weighted CPU skinning
#define MIKUPAN_VITA_SECT_SV_COPY    23 ///< SetVUVNDataPost(): vertex gather / CPU skin loops
#define MIKUPAN_VITA_SECT_SV_VBO     24 ///< MikuPan_MeshCache_StreamVbo(): dedupe hash + upload
#define MIKUPAN_VITA_SECT_EF_ZSORT   25 ///< EffectZSort() inside fx_ig2
#if defined(__vita__) && defined(MIKUPAN_VITA_QA)
// Inclusive diagnostics only. Keep the existing "rest" calculation intact.
#define MIKUPAN_VITA_SECT_SHADOW_PRE 26
#define MIKUPAN_VITA_SECT_FRAME_INIT 27 ///< GAME begin through PerfResetFrame
#define MIKUPAN_VITA_SECT_COUNT      28
void MikuPan_VitaRecordShadowClip(float area, int fail_open, int offscreen);
#else
#define MIKUPAN_VITA_SECT_COUNT      26
#endif

#ifdef __vita__
void MikuPan_VitaSectionBegin(int section);
void MikuPan_VitaSectionEnd(int section);
void MikuPan_VitaSectionAccumulate(int section, unsigned int start_us);
unsigned int MikuPan_VitaSectionNowUs(void);
/// Scope entry/exit: like NowUs()/Accumulate(), plus a per-section open
/// count, so TEXSLOTS time spent inside the MENU_2D scope is not subtracted
/// twice when "other" is computed.
unsigned int MikuPan_VitaSectionEnter(int section);
void MikuPan_VitaSectionLeave(int section, unsigned int start_us);
/// 1 while a scope (or a Begin/End pair) of `section` is open.
int MikuPan_VitaSectionIsOpen(int section);
/// Running total of the time already attributed to menu2d, mesh3d and the
/// texslots time outside both (the buckets "other" is computed without).
unsigned int MikuPan_VitaSectionAttributedUs(void);
/// Closes a MikuPan_VitaOtherSectionScope: adds the wall time since start_us
/// minus the attributed time added since attributed_us.
void MikuPan_VitaSectionLeaveExclusive(int section, unsigned int start_us,
                                       unsigned int attributed_us);
/// Begin/End form of MikuPan_VitaOtherSectionScope for a region that is not
/// a C++ block. One open region per section at a time.
void MikuPan_VitaSectionBeginExclusive(int section);
void MikuPan_VitaSectionEndExclusive(int section);
#else
#define MikuPan_VitaSectionBegin(section)          ((void)(section))
#define MikuPan_VitaSectionEnd(section)            ((void)(section))
#define MikuPan_VitaSectionAccumulate(a, b)        ((void)(a), (void)(b))
#define MikuPan_VitaSectionBeginExclusive(section) ((void)(section))
#define MikuPan_VitaSectionEndExclusive(section)   ((void)(section))
#endif

/// Formats per-section averages in milliseconds into `out` and resets the
/// accumulators, e.g. "vita_sections frames=300 game=74.1 menu2d=3.2
/// mesh3d=0.0 texslots=1.1 endframe=2.0 other=67.8 room3d=0.0 chara3d=0.0
/// shadow3d=0.0 fx_ig01=0.4 fx_ig2=1.0 logic=2.1 fx_ig3=3.0 finder_hud=1.5
/// rest=0.8 ene=0.9 plyr=0.3 pht=0.2 spr2d=1.1 ... g_body=4.1 g_acs=0.9
/// g_shd=0.1 e_mot=0.8 e_drw=3.2". `frames` > 0 is used as the
/// averaging window; otherwise the internally counted frame total is used.
/// texslots can overlap menu2d (the menu re-walks its sprite packs) and
/// mesh3d; "other" is game minus menu2d, mesh3d and the texslots time outside
/// both. room3d, chara3d and shadow3d split mesh3d. fx_ig01 .. finder_hud
/// split "other", rest is the uncovered remainder, and ene, plyr, pht and
/// spr2d are inclusive informational timers. game_run is the main thread's
/// observed kernel runClocks delta. It can stay unchanged during a running
/// time slice, so game minus game_run cannot measure stalls. game_pre counts
/// preemptions per frame, and cpu= gives affinity mask / current CPU. g_body,
/// g_acs and g_shd split DrawGirl(), e_mot and e_drw split DrawEnemy(); all
/// five sit inside chara3d. sv_calc, sv_copy and sv_vbo are frame totals of
/// CalcVertexBuffer, SetVUVNDataPost and MikuPan_MeshCache_StreamVbo over
/// every mesh, and ef_zs is EffectZSort inside fx_ig2. New fields are
/// appended so older parsers keep theirs.
// The Vita entry point uses a C symbol. Desktop links both regional
// engines, so keep each implementation in its C++ namespace there.
#if defined(__cplusplus) && defined(__vita__)
extern "C"
#endif
void MikuPan_VitaSectionStatsConsume(char *out, size_t out_sz, int frames);

#ifdef __cplusplus
/// C++ scope helper for sections entered from C++ files. Keeps its start
/// tick locally so nested sections of the same kind account correctly.
class MikuPan_VitaSectionScope
{
public:
    explicit MikuPan_VitaSectionScope(int section)
#ifdef __vita__
        : section_(section), start_us_(MikuPan_VitaSectionEnter(section))
#endif
    {
#ifndef __vita__
        (void)section;
#endif
    }

    ~MikuPan_VitaSectionScope()
    {
#ifdef __vita__
        MikuPan_VitaSectionLeave(section_, start_us_);
#endif
    }

    MikuPan_VitaSectionScope(const MikuPan_VitaSectionScope&) = delete;
    MikuPan_VitaSectionScope& operator=(const MikuPan_VitaSectionScope&) = delete;

private:
#ifdef __vita__
    int section_;
    unsigned int start_us_;
#endif
};

/// Plain accumulating scope: two clock reads, no open-scope bookkeeping, so it
/// can sit in per-mesh functions. The section only sums wall time; it is not
/// used to compute "other" or "rest".
class MikuPan_VitaSectionTimer
{
public:
    explicit MikuPan_VitaSectionTimer(int section)
#if defined(__vita__) && defined(MIKUPAN_VITA_PERF_PROFILE)
        : section_(section), start_us_(MikuPan_VitaSectionNowUs())
#endif
    {
        (void)section;
    }

    ~MikuPan_VitaSectionTimer()
    {
#if defined(__vita__) && defined(MIKUPAN_VITA_PERF_PROFILE)
        MikuPan_VitaSectionAccumulate(section_, start_us_);
#endif
    }

    MikuPan_VitaSectionTimer(const MikuPan_VitaSectionTimer&) = delete;
    MikuPan_VitaSectionTimer& operator=(const MikuPan_VitaSectionTimer&) = delete;

private:
#if defined(__vita__) && defined(MIKUPAN_VITA_PERF_PROFILE)
    int section_;
    unsigned int start_us_;
#endif
};

/// Scope for code that runs once per draw (MikuPan_RenderMeshType*): it only
/// reads the clock when no scope of the same section is open yet. Under a
/// coarse scope (gra3dDraw() opens MESH_3D around the scene) it costs one
/// call and no timer reads; elsewhere (cutscenes, the title room) it still
/// times each draw so those frames keep a mesh3d figure.
class MikuPan_VitaSectionLeafScope
{
public:
    explicit MikuPan_VitaSectionLeafScope(int section)
#ifdef __vita__
        : section_(MikuPan_VitaSectionIsOpen(section) ? -1 : section),
          start_us_(section_ >= 0 ? MikuPan_VitaSectionEnter(section) : 0u)
#endif
    {
#ifndef __vita__
        (void)section;
#endif
    }

    ~MikuPan_VitaSectionLeafScope()
    {
#ifdef __vita__
        if (section_ >= 0)
        {
            MikuPan_VitaSectionLeave(section_, start_us_);
        }
#endif
    }

    MikuPan_VitaSectionLeafScope(const MikuPan_VitaSectionLeafScope&) = delete;
    MikuPan_VitaSectionLeafScope& operator=(const MikuPan_VitaSectionLeafScope&) = delete;

private:
#ifdef __vita__
    int section_;
    unsigned int start_us_;
#endif
};

/// Scope for the sub-buckets of "other" (MIKUPAN_VITA_SECT_FX_IG01 ..
/// MIKUPAN_VITA_SECT_FINDER_HUD). Two clock reads per scope; the menu2d,
/// mesh3d and texslots time spent inside it is left out, so the bucket only
/// holds time that "other" also holds.
class MikuPan_VitaOtherSectionScope
{
public:
    explicit MikuPan_VitaOtherSectionScope(int section)
#ifdef __vita__
        : section_(section),
          attributed_us_(MikuPan_VitaSectionAttributedUs()),
          start_us_(MikuPan_VitaSectionNowUs())
#endif
    {
#ifndef __vita__
        (void)section;
#endif
    }

    ~MikuPan_VitaOtherSectionScope()
    {
#ifdef __vita__
        MikuPan_VitaSectionLeaveExclusive(section_, start_us_, attributed_us_);
#endif
    }

    MikuPan_VitaOtherSectionScope(const MikuPan_VitaOtherSectionScope&) = delete;
    MikuPan_VitaOtherSectionScope& operator=(const MikuPan_VitaOtherSectionScope&) = delete;

private:
#ifdef __vita__
    int section_;
    unsigned int attributed_us_;
    unsigned int start_us_;
#endif
};
#endif

/* Frame timing (CPU / SDL_GPU idle-wait split) */

/// Split CPU submission and post-submit SDL_GPU idle wait for the perf-debug
/// graph. The wait value is a back-pressure/presentation signal, not a
/// hardware GPU-duration query, and can include vsync pacing.
void  MikuPan_PerfBeginFrame(void);
void  MikuPan_PerfEndFrame(void);
void  MikuPan_PerfResetFrame(void);
void  MikuPan_PerfSetGpuWaitEnabled(int enabled);
int   MikuPan_PerfIsGpuWaitEnabled(void);
float MikuPan_GetLastFrameCpuMs(void);
float MikuPan_GetLastFrameGpuMs(void);

/* ── Counter increments ─────────────────────────────────────────────── */

void MikuPan_PerfStateChange(void);
void MikuPan_PerfDrawCall(void);
void MikuPan_PerfMeshCacheHit(void);
void MikuPan_PerfMeshCacheMissNew(void);
void MikuPan_PerfMeshCacheMissFull(void);


typedef enum
{
    MIKUPAN_PERF_UPLOAD_OTHER = 0,
    MIKUPAN_PERF_UPLOAD_MESH0X2_CPU_STREAM,
    MIKUPAN_PERF_UPLOAD_MESH0X2_GPU_BIND,
    MIKUPAN_PERF_UPLOAD_MESH0X2_UV,
    MIKUPAN_PERF_UPLOAD_MESH0X2_IBO,
    MIKUPAN_PERF_UPLOAD_SKIN_PALETTE,
    MIKUPAN_PERF_UPLOAD_COUNT
} MikuPan_PerfUploadContext;

typedef enum
{
    MIKUPAN_PERF_SKIN_COPY = 0,
    MIKUPAN_PERF_SKIN_WEIGHTED_COPY,
    MIKUPAN_PERF_SKIN_CPU_CALC,
    MIKUPAN_PERF_SKIN_GPU,
    MIKUPAN_PERF_SKIN_COUNT
} MikuPan_PerfSkinPath;

typedef enum
{
    MIKUPAN_PERF_SKIN_REJECT_UNSUPPORTED_VTYPE = 0,
    MIKUPAN_PERF_SKIN_REJECT_MESH_TYPE,
    MIKUPAN_PERF_SKIN_REJECT_GPU_DISABLED,
    MIKUPAN_PERF_SKIN_REJECT_SHADOW_PASS,
    MIKUPAN_PERF_SKIN_REJECT_RECEIVER_PASS,
    MIKUPAN_PERF_SKIN_REJECT_WEIGHTED_DISABLED,
    MIKUPAN_PERF_SKIN_REJECT_WEIGHTED_PREP_FAILED,
    MIKUPAN_PERF_SKIN_REJECT_WEIGHTED_INVALID_ARGS,
    MIKUPAN_PERF_SKIN_REJECT_WEIGHTED_NO_LIST,
    MIKUPAN_PERF_SKIN_REJECT_WEIGHTED_NO_VERTEX_SOURCE,
    MIKUPAN_PERF_SKIN_REJECT_WEIGHTED_NO_NORMAL_SOURCE,
    MIKUPAN_PERF_SKIN_REJECT_WEIGHTED_LIST_PTR_NULL,
    MIKUPAN_PERF_SKIN_REJECT_WEIGHTED_VERTEX_PTR_NULL,
    MIKUPAN_PERF_SKIN_REJECT_WEIGHTED_NORMAL_PTR_NULL,
    MIKUPAN_PERF_SKIN_REJECT_WEIGHTED_POS_INDEX_INVALID,
    MIKUPAN_PERF_SKIN_REJECT_WEIGHTED_NRM_INDEX_INVALID,
    MIKUPAN_PERF_SKIN_REJECT_WEIGHTED_POS_LIST_MISS,
    MIKUPAN_PERF_SKIN_REJECT_WEIGHTED_NRM_LIST_MISS,
    MIKUPAN_PERF_SKIN_REJECT_LEGACY_PREPASS,
    /* The mirror reflection folds the flip into the model matrix, which the
     * world-space bone palette never sees. */
    MIKUPAN_PERF_SKIN_REJECT_MIRROR_PASS,
    /* blocksm exceeds the backend program's bone palette (GXM MAX_BONES). */
    MIKUPAN_PERF_SKIN_REJECT_BONE_LIMIT,
    MIKUPAN_PERF_SKIN_REJECT_COUNT
} MikuPan_PerfSkinRejectReason;

#define MIKUPAN_PERF_SKIN_VTYPE_COUNT 256

typedef struct
{
    unsigned int frame;
    float cpu_ms;
    float gpu_wait_ms;
    int draw_calls;
    int state_changes;
    int mesh_cache_hits;
    int mesh_cache_misses_new;
    int mesh_cache_misses_full;
    int tex_created;
    int tex_misses;
    int upload_context;
    int gpu_uploads;
    unsigned long long gpu_upload_bytes;
    int gpu_upload_grows;
    int gpu_upload_flushes;
    int render_pass_flushes;
    int upload_counts[MIKUPAN_PERF_UPLOAD_COUNT];
    unsigned long long upload_bytes[MIKUPAN_PERF_UPLOAD_COUNT];
    int mesh0x2_calls;
    int mesh0xA_calls;
    int mesh0x2_cpu;
    int mesh0x2_gpu;
    int mesh0x2_shadow;
    int mesh0x2_receiver;
    int mesh0x2_cache_on;
    int mesh0x2_cache_hit;
    int mesh0x2_static_miss;
    int mesh0x2_submeshes;
    int mesh0x2_vertices;
    int mesh0x2_indices;
    int mesh0x2_max_submeshes;
    int mesh0x2_max_vertices;
    int mesh0x2_max_indices;
    int mesh0x2_stream_skips;
    unsigned long long mesh0x2_stream_skip_bytes;
    int skin_vtype2;
    int skin_vtype3;
    int skin_other;
    int skin_allowed;
    int skin_blocked;
    int skin_paths[MIKUPAN_PERF_SKIN_COUNT];
    int skin_vertices[MIKUPAN_PERF_SKIN_COUNT];
    int skin_vtype_counts[MIKUPAN_PERF_SKIN_VTYPE_COUNT];
    int skin_vtype_vertices[MIKUPAN_PERF_SKIN_VTYPE_COUNT];
    int skin_vtype_path_counts[MIKUPAN_PERF_SKIN_COUNT][MIKUPAN_PERF_SKIN_VTYPE_COUNT];
    int skin_vtype_path_vertices[MIKUPAN_PERF_SKIN_COUNT][MIKUPAN_PERF_SKIN_VTYPE_COUNT];
    int skin_reject_counts[MIKUPAN_PERF_SKIN_REJECT_COUNT];
    int skin_reject_vertices[MIKUPAN_PERF_SKIN_REJECT_COUNT];
    int skin_reject_vtype_counts[MIKUPAN_PERF_SKIN_REJECT_COUNT][MIKUPAN_PERF_SKIN_VTYPE_COUNT];
    int skin_reject_vtype_vertices[MIKUPAN_PERF_SKIN_REJECT_COUNT][MIKUPAN_PERF_SKIN_VTYPE_COUNT];
    int drawgirl_normal;
    int drawgirl_mirror;
    int drawgirl_rendered;
    int drawgirl_hidden;
    int drawgirl_tofu;
    int drawgirl_subobj_calls;
    int drawgirl_subobj_total;
    int drawgirl_sort_items;
} MikuPan_PerfDiagSnapshot;

int  MikuPan_PerfDiagIsEnabled(void);
void MikuPan_PerfDiagSetEnabled(int enabled);
int  MikuPan_PerfDiagLogEnabled(void);
void MikuPan_PerfDiagSetLogEnabled(int enabled);
int  MikuPan_PerfDiagGetLogInterval(void);
void MikuPan_PerfDiagSetLogInterval(int interval);
void MikuPan_PerfDiagGetLastSnapshot(MikuPan_PerfDiagSnapshot *out);
const char *MikuPan_PerfDiagUploadContextName(int context);
const char *MikuPan_PerfDiagSkinRejectName(int reason);

int  MikuPan_PerfSetUploadContext(int context);
int  MikuPan_PerfGetUploadContext(void);
void MikuPan_PerfRecordGpuUpload(unsigned int buffer_id, unsigned int size, int grew, int flushed_render_pass);
void MikuPan_PerfRecordRenderPassFlush(void);
void MikuPan_PerfRecordMesh0x2Packet(int mesh_type, int is_skin, int cache_on, int cache_hit, int need_static_upload, int num_mesh, int vnum, int index_count, int shadow_pass, int receiver_pass);
void MikuPan_PerfRecordMesh0x2StreamSkip(long long size);
void MikuPan_PerfRecordSkinPath(int vtype, int path, int allow_gpu_skin, int vertices);
void MikuPan_PerfRecordSkinReject(int vtype, int reason, int vertices);
void MikuPan_PerfRecordDrawGirl(int in_mirror, int rendered, int hidden, int tofu);
void MikuPan_PerfRecordDrawGirlSubObj(int obj_num);
void MikuPan_PerfRecordDrawGirlSubObjItem(int index);

/* ── Last-frame queries (consumed by the perf-debug UI panel) ───────── */

float MikuPan_PerfGetSectionMs(int section);
int   MikuPan_PerfGetMeshCacheHits(void);
int   MikuPan_PerfGetMeshCacheMissesNew(void);
int   MikuPan_PerfGetMeshCacheMissesFull(void);

/* ── Current-frame snapshots (read mid-frame, e.g. for debug logging) ─ */

int MikuPan_PerfGetStateChangesCurrent(void);
int MikuPan_PerfGetDrawCallsCurrent(void);
int MikuPan_PerfGetMeshCacheHitsCurrent(void);
int MikuPan_PerfGetMeshCacheMissesNewCurrent(void);
int MikuPan_PerfGetMeshCacheMissesFullCurrent(void);

typedef enum
{
    MIKUPAN_DRAW_SOURCE_UNKNOWN = 0,
    MIKUPAN_DRAW_SOURCE_MAIN_SCENE,
    MIKUPAN_DRAW_SOURCE_ROOM_BACKGROUND,
    MIKUPAN_DRAW_SOURCE_MIRROR_PASS,
    MIKUPAN_DRAW_SOURCE_ROOM_NEAR,
    MIKUPAN_DRAW_SOURCE_ROOM_SS,
    MIKUPAN_DRAW_SOURCE_FURNITURE,
    MIKUPAN_DRAW_SOURCE_DRAWGIRL_NORMAL,
    MIKUPAN_DRAW_SOURCE_DRAWGIRL_MIRROR,
    MIKUPAN_DRAW_SOURCE_PLAYER_SHADOW,
    MIKUPAN_DRAW_SOURCE_ROOM_SHADOW,
    MIKUPAN_DRAW_SOURCE_EFFECT_2D,
    MIKUPAN_DRAW_SOURCE_SPRITE,
    MIKUPAN_DRAW_SOURCE_POSTPROCESS,
    MIKUPAN_DRAW_SOURCE_UI,
    MIKUPAN_DRAW_SOURCE_RML,
    MIKUPAN_DRAW_SOURCE_DEBUG_DRAW,
    MIKUPAN_DRAW_SOURCE_TEXTURE_COPY,
    MIKUPAN_DRAW_SOURCE_ENEMY,
    MIKUPAN_DRAW_SOURCE_FLY_MOVE,
    MIKUPAN_DRAW_SOURCE_COUNT
} MikuPan_DrawSourceKind;

typedef struct
{
    int kind;
    int detail0;
    int detail1;
} MikuPan_DrawSourceState;

int MikuPan_DrawSourcePush(int kind, int detail0, int detail1);
void MikuPan_DrawSourcePop(int token);
void MikuPan_DrawSourceGetCurrent(MikuPan_DrawSourceState *out);
const char *MikuPan_DrawSourceName(int kind);

/* ── Per-draw-call capture (debug inspector) ───────────────────────── */
/// One captured glDraw* invocation. Populated from inside the timed-draw
/// wrappers when capture is enabled; consumed by the ImGui inspector.
typedef struct
{
    GLenum  mode;          ///< GL primitive (GL_TRIANGLES, GL_TRIANGLE_STRIP, …)
    int     count;         ///< vertex / index count
    int     first;         ///< glDrawArrays.first (0 for elements)
    int     is_elements;   ///< 1 = glDrawElements, 0 = glDrawArrays
    GLenum  index_type;    ///< GL_UNSIGNED_INT/SHORT for elements (0 for arrays)
    unsigned int program;  ///< raw GL program id at draw time
    int     shader_idx;    ///< index in shader_list[] for the program (-1 if unknown)
    unsigned int vao;      ///< bound VAO at draw time (cached)
    unsigned int texture0; ///< bound 2D texture on unit 0 (cached)
    int     source_kind;
    int     source_detail0;
    int     source_detail1;
    int     source_parent_kind;
    int     source_parent_detail0;
    int     source_parent_detail1;
    int     skipped;       ///< 1 if isolation suppressed this draw
    float   ms;            ///< CPU submit wall-clock (0 when skipped)
} MikuPan_DrawCapEntry;

/// Master switch — when off, the timed-draw wrappers run their fast path
/// and contribute nothing to the inspector. When on, every draw is logged
/// (capped at the ring's capacity) until the next BeginFrame clears it.
void MikuPan_DrawCapEnable(int enabled);
int  MikuPan_DrawCapEnabled(void);

/// Cleared at frame start (called from MikuPan_PerfBeginFrame).
void MikuPan_DrawCapBeginFrame(void);

/// `MikuPan_DrawCapCount` returns how many entries were captured in the
/// last completed frame; `EntryAt` returns NULL when idx is out of range.
int                                 MikuPan_DrawCapLastCount(void);
const MikuPan_DrawCapEntry *        MikuPan_DrawCapLastEntryAt(int idx);

/// Isolation: when set to a non-negative value, the timed-draw wrappers
/// skip every draw whose 0-based index in the current frame is NOT equal
/// to `idx`. Pass -1 to draw everything. Useful for "what does just this
/// one draw paint?" — the inspector wires a Solo button to it per row.
void MikuPan_DrawCapSetIsolate(int idx);
int  MikuPan_DrawCapGetIsolate(void);

#ifdef __cplusplus
}
#endif


MIKUPAN_NAMESPACE_END
#endif /* MIKUPAN_PROFILER_H */
