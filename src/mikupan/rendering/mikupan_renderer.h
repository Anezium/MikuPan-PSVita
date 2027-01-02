#include "mikupan/mikupan_region.h"
#ifndef MIKUPAN_SDL_RENDERER_H
#define MIKUPAN_SDL_RENDERER_H
#include "SDL3/SDL_init.h"
#include "ee/eestruct.h"
#include "graphics/graph2d/sprt.h"
#include "graphics/graph3d/light_types.h"
#include "graphics/graph3d/sg_dat.h"
#include "mikupan/mikupan_basictypes.h"
#include "mikupan/mikupan_types.h"
#include "mikupan/rendering/mikupan_gpu.h"


MIKUPAN_NAMESPACE_BEGIN

typedef struct {
    sceVu0FVECTOR p;
    sceVu0FVECTOR i;
    float roll;
    float fov;
    float nearz;
    float farz;
    float ax;
    float ay;
    float cx;
    float cy;
    float zmin;
    float zmax;
    float pad[2];
    sceVu0FMATRIX vs;
    sceVu0FMATRIX vc;
    sceVu0FMATRIX vcv;
    sceVu0FMATRIX wv;
    sceVu0FMATRIX ws;
    sceVu0FMATRIX wc;
    sceVu0FMATRIX wcv;
    sceVu0FVECTOR zd;
    sceVu0FVECTOR yd;
} MikuPan_Camera;

typedef struct
{
    int vertex_count;
    int depth_mode;
    MikuPan_GPUBlendMode blend_mode;
    float uv_min[2];
    float uv_max[2];
    float ndc_min[2];
    float ndc_max[2];
} MikuPan_ScreenCopyDebugInfo;

/* Why a screen-copy draw needs a copy of the scene. PS Vita counts the copies
 * actually taken per reason (perf "cpr="), and the AURA and FINDER draws may
 * reuse the screen-copy phase snapshot (MikuPan_ScreenCopyPhaseBegin). */
typedef enum MikuPan_ScreenCopyReason
{
    MIKUPAN_SCREEN_COPY_REASON_OTHER = 0,
    MIKUPAN_SCREEN_COPY_REASON_AURA,         /* ghost aura heat haze (distortion types 10/11) */
    MIKUPAN_SCREEN_COPY_REASON_PARTS_DEFORM, /* MakePartsDeformPacket grids */
    MIKUPAN_SCREEN_COPY_REASON_FINDER,       /* Camera Obscura viewport blur mask */
    MIKUPAN_SCREEN_COPY_REASON_DEFORM,       /* fullscreen deforms (effect_scr.cpp) */
    MIKUPAN_SCREEN_COPY_REASON_COUNT
} MikuPan_ScreenCopyReason;

typedef struct
{
    int texture_valid;
    unsigned int texture_id;
    int texture_width;
    int texture_height;
    int texture_update_count;
    int negative_source_texture_valid;
    unsigned int negative_source_texture_id;
    int negative_source_texture_width;
    int negative_source_texture_height;
    int negative_source_texture_update_count;

    int queued;
    int queue_count;
    int queue_x;
    int queue_y;
    int queue_w;
    int queue_h;
    int queue_alpha;

    int last_draw_valid;
    int draw_count;
    int draw_x;
    int draw_y;
    int draw_w;
    int draw_h;
    int draw_alpha;

    int effect_overlay_active;
    int effect_overlay_count;
    int effect_overlay_drawn_in_game;
    int effect_overlay_in_game_count;
    int negative_overlay_active;
    int negative_overlay_count;
    int negative_overlay_drawn_in_game;
    int negative_overlay_in_game_count;
    int negative_x;
    int negative_y;
    int negative_w;
    int negative_h;
    float negative_strength;
    int force_opaque_preview_enabled;
    int force_negative_preview_enabled;
    float force_negative_preview_strength;
    int target_rect_enabled;
    int target_rect_drawn;
    int negative_debug_layer_enabled;
    int negative_debug_layer_drawn;
    int negative_debug_layer_count;

    int screen_negative_overlay_active;
    int screen_negative_overlay_count;
    float screen_negative_r;
    float screen_negative_g;
    float screen_negative_b;
    float screen_negative_strength;
} MikuPan_PhotoDebugInfo;

/* Shadow per-mesh-type debug buckets. Order is the display order in the Shadow
 * Debug window. MikuPan_ShadowBucketOf() in mikupan_shadow.c maps a raw mesh
 * type (mtype & 0xff) to one of these. */
typedef enum
{
    MIKUPAN_SHADOW_BUCKET_0 = 0, /* 0x00 */
    MIKUPAN_SHADOW_BUCKET_2,     /* 0x02 */
    MIKUPAN_SHADOW_BUCKET_A,     /* 0x0A skinned */
    MIKUPAN_SHADOW_BUCKET_10,    /* 0x10 */
    MIKUPAN_SHADOW_BUCKET_12,    /* 0x12 */
    MIKUPAN_SHADOW_BUCKET_32,    /* 0x32 */
    MIKUPAN_SHADOW_BUCKET_42,    /* 0x42 multi */
    MIKUPAN_SHADOW_BUCKET_80,    /* 0x80 */
    MIKUPAN_SHADOW_BUCKET_82,    /* 0x82 */
    MIKUPAN_SHADOW_BUCKET_OTHER, /* anything else */
    MIKUPAN_SHADOW_BUCKET_COUNT
} MikuPan_ShadowTypeBucket;

typedef struct
{
    int enabled;
    int fbo_initialized;
    int fbo_complete;
    unsigned int fbo_status;
    int matrix_valid;
    unsigned int texture_id;
    int texture_size;

    int caster_passes;
    int receiver_passes;
    int caster_draws;
    int caster_indices;
    int receiver_draws;
    int receiver_indices;

    /* Per-mesh-type breakdown, indexed by MikuPan_ShadowTypeBucket. *_seen is
     * every mesh the pass traversed; *_drawn is those that reached a GL draw.
     * seen > drawn for a bucket means that mesh type isn't implemented yet. */
    int caster_seen[MIKUPAN_SHADOW_BUCKET_COUNT];
    int caster_drawn[MIKUPAN_SHADOW_BUCKET_COUNT];
    int receiver_seen[MIKUPAN_SHADOW_BUCKET_COUNT];
    int receiver_drawn[MIKUPAN_SHADOW_BUCKET_COUNT];

    int probe_valid;
    int probe_nonzero_pixels;
    int probe_max_value;
    float probe_coverage;
    float probe_average;
} MikuPan_ShadowDebugInfo;

#define MIKUPAN_DEPTH_LEQUAL 0
#define MIKUPAN_DEPTH_ALWAYS 1
#define MIKUPAN_DEPTH_GEQUAL 2

SDL_AppResult MikuPan_Init();
void MikuPan_SetupOpenGLContext();
void MikuPan_ApplyGameCursor(void);
void MikuPan_SetGameCursorVisible(int visible);
int MikuPan_IsGameCursorVisible(void);
void MikuPan_Clear();
void MikuPan_BeginRenderedTick(void);
#ifdef MIKUPAN_USE_GXM_BACKEND
void MikuPan_PredictFinderBeforeDraw(void);
#endif
void MikuPan_RendererDiscardSkippedTick(void);
#ifdef __vita__
/// True while SDL_AppIterate runs the hidden tick of the 30 FPS mode
/// (main.cpp): work whose only consumer is the GPU may be skipped.
extern bool mikupan_hidden_game_tick;
#if defined(__arm__) && defined(__ARM_NEON)
// ARMv7 Advanced SIMD always rounds to nearest, flushes subnormals and
// uses default NaNs. Match the current thread's scalar mode before using
// it for vertex transforms that also run on the skin worker.
static inline bool MikuPan_VertexNeonMatchesScalar()
{
    unsigned fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    return (fpscr & 0x03c00000u) == 0x03000000u;
}
#endif
#endif
/// The render resolution MikuPan_Clear() sized this frame's internal buffer
/// for. MikuPan_GetRenderResolutionWidth()/Height() resolve the window size
/// through SDL on every call (a few microseconds each on Vita), and the 2D
/// paths need it per sprite and glyph, about 1,400 times per menu frame.
/// Falls back to the live query before the first frame.
void MikuPan_GetFrameRenderResolution(float *width, float *height);
void MikuPan_CreateInternalBuffer(int w, int h, int msaa);
void MikuPan_DestroyInternalBuffer();
void MikuPan_UpdateWindowSize(int width, int height);
int MikuPan_GetWindowWidth();
int MikuPan_GetWindowHeight();
void MikuPan_GetFullScreenHalfExtent(float *half_w, float *half_h);
int MikuPan_GetRenderMode();
void MikuPan_RenderSetDebugValues();
void MikuPan_Render2DMessage(DISP_SPRT* sprite, float scale = 1.0f);
void MikuPan_Flush2DMessageQueue(void);
void MikuPan_BeginLate2DOverlayQueue(void);
void MikuPan_EndLate2DOverlayQueue(void);
void MikuPan_FlushLate2DOverlayQueue(void);
void MikuPan_RenderLine(float x1, float y1, float x2, float y2, u_char r, u_char g, u_char b, u_char a);
void MikuPan_RenderLineLoop3D(const sceVu0FVECTOR* vertices, int count, u_char r, u_char g, u_char b, u_char a);
void MikuPan_RenderWorldUntexturedTriangles3D(const sceVu0FVECTOR* vertices, int count, u_char r, u_char g, u_char b, u_char a, int depth_mode, MikuPan_GPUBlendMode blend_mode);
void MikuPan_RenderBoundingBox(sceVu0FVECTOR* vertices);
void MikuPan_RenderCameraDebug(void);
void MikuPan_RenderSprite(MikuPan_Rect src, MikuPan_Rect dst, u_char r, u_char g, u_char b, u_char a, MikuPan_TextureInfo* texture_info);
#ifdef MIKUPAN_USE_GXM_BACKEND
/// YUV420p movie quad: `y_info` carries the luma plane (its width/height drive
/// the half-texel inset), `u_texture`/`v_texture` the two half-size chroma
/// planes. Same rect, aspect mapping, fade colour and 2D state as
/// MikuPan_RenderSprite; the conversion runs in MOVIE_YUV_SHADER.
void MikuPan_RenderMovieSprite(MikuPan_Rect src, MikuPan_Rect dst,
                               u_char r, u_char g, u_char b, u_char a,
                               MikuPan_TextureInfo* y_info,
                               unsigned int u_texture, unsigned int v_texture);
#endif
int MikuPan_CapturePauseScreen(u_int addr);
int MikuPan_RenderPauseScreen(u_int addr, u_char r, u_char g, u_char b, u_char a);
int MikuPan_GetPauseScreenCaptureTexture(u_int addr, unsigned int *texture_id, int *width, int *height);
void MikuPan_ClearPauseScreenCapture(u_int addr);
void MikuPan_UpdatePhotoPreviewTextureRGBA(int width, int height,
                                           const unsigned char *rgba);
int MikuPan_HasPhotoPreviewTexture(int width, int height);
#ifdef MIKUPAN_USE_GXM_BACKEND
const MikuPan_TextureInfo *MikuPan_CapturePhotoFade(unsigned char *work);
#endif
int MikuPan_UpdatePhotoBasePreviewTextureRGBA(int width, int height,
                                              const unsigned char *rgba);
void MikuPan_UpdatePhotoNegativeSourceTextureRGBA(int width, int height,
                                                  const unsigned char *rgba);
void MikuPan_SetPhotoNegativeSourceTextureReference(unsigned int texture_id,
                                                    int width, int height);
void MikuPan_ClearPhotoNegativeSourceTextureReference(void);
void MikuPan_QueuePhotoPreviewTexture(int x, int y, int w, int h,
                                      u_char alpha);
void MikuPan_SetPhotoPreviewOverlayActiveForFrame(int x, int y, int w, int h,
                                                  u_char alpha);
void MikuPan_SetPhotoBasePreviewOverlayActiveForFrame(int x, int y, int w, int h,
                                                      u_char alpha);
void MikuPan_SetPhotoNegativeOverlayActiveForFrame(int x, int y, int w, int h,
                                                   float strength);
void MikuPan_SetScreenNegativeOverlayActiveForFrame(float r, float g, float b,
                                                    float strength);
void MikuPan_ApplyScreenNegative(void);
void MikuPan_ClearScreenNegativeOverlay(void);
void MikuPan_ClearPhotoPreviewOverlay(void);
void MikuPan_ClearPhotoBasePreviewOverlay(void);
void MikuPan_ClearPhotoNegativeOverlay(void);
/// Draws the last photo review frame over the scene, for its fade-out.
/// Returns 0, drawing nothing, if its images are not available.
int MikuPan_RenderPhotoReviewFade(int x, int y, int w, int h, u_char alpha);
void MikuPan_RenderPhotoPreviewTexture(int x, int y, int w, int h,
                                       u_char alpha);
int MikuPan_RenderPhotoPreviewOverlayForFrame(void);
int MikuPan_RenderPhotoNegativePreviewOverlayForFrame(void);
void MikuPan_RenderQueuedPhotoPreviewTexture(void);
const MikuPan_PhotoDebugInfo *MikuPan_GetPhotoDebugInfo(void);
void MikuPan_SetPhotoDebugForceOpaquePreviewEnabled(int enabled);
int MikuPan_IsPhotoDebugForceOpaquePreviewEnabled(void);
void MikuPan_SetPhotoDebugForceNegativePreviewEnabled(int enabled);
int MikuPan_IsPhotoDebugForceNegativePreviewEnabled(void);
void MikuPan_SetPhotoDebugForceNegativePreviewStrength(float strength);
float MikuPan_GetPhotoDebugForceNegativePreviewStrength(void);
void MikuPan_SetPhotoDebugTargetRectEnabled(int enabled);
int MikuPan_IsPhotoDebugTargetRectEnabled(void);
void MikuPan_SetPhotoDebugNegativeLayerEnabled(int enabled);
int MikuPan_IsPhotoDebugNegativeLayerEnabled(void);
void MikuPan_RenderSprite2D(sceGsTex0 *tex, float* buffer);
void MikuPan_RenderSprite2DDepth(sceGsTex0 *tex, float* buffer);
void MikuPan_RenderSprite2DDepthState(sceGsTex0 *tex, float *buffer,
                                      int depth_test, int depth_write,
                                      unsigned int depth_func);
void MikuPan_RenderSprite2DDepthStateFiltered(sceGsTex0 *tex, float *buffer,
                                             int depth_test, int depth_write,
                                             unsigned int depth_func,
                                             int nearest_sampler);
void MikuPan_RenderSpriteTextureId2DDepthStateFiltered(
    unsigned int texture_id, int texture_width, int texture_height,
    float *buffer, int depth_test, int depth_write, unsigned int depth_func,
    int nearest_sampler);
void MikuPan_RenderSprite2DGSAlpha(sceGsTex0 *tex, float *buffer,
                                   u_long gs_alpha);
/// Film grain: tex is the grain's TEX0, texture_id the RGBA8 image to draw.
void MikuPan_RenderScreenGrain(sceGsTex0 *tex, unsigned int texture_id,
                               float *buffer, int nearest_sampler,
                               u_long gs_alpha);
void MikuPan_RenderSprite2DFilteredGSAlpha(sceGsTex0 *tex, float *buffer,
                                           int nearest_sampler,
                                           u_long gs_alpha);
void MikuPan_RenderSprite2DDepthStateFilteredGSAlpha(
    sceGsTex0 *tex, float *buffer, int depth_test, int depth_write,
    unsigned int depth_func, int nearest_sampler, u_long gs_alpha);
void MikuPan_RenderUntexturedSprite(float* buffer);
void MikuPan_RenderUntexturedSpriteDepth(float* buffer);
void MikuPan_RenderUntexturedSpriteDepthState(float *buffer, int depth_test,
                                              int depth_write,
                                              unsigned int depth_func);
void MikuPan_RenderSprite3D(sceGsTex0 *tex, float* buffer);
void MikuPan_RenderSprite3DWithState(sceGsTex0* tex, float* buffer,
                                     MikuPan_GPUBlendMode blend_mode);
void MikuPan_RenderSprite3DWithStateGSAlpha(sceGsTex0* tex, float* buffer,
                                            u_long gs_alpha);
void MikuPan_RenderTexturedTriangles3D(sceGsTex0 *tex, float *buffer, int vertex_count,
                                      bool homogeneous_clip_space = false);
#ifdef __vita__
void MikuPan_RenderWaterGrid(sceGsTex0 *tex, float *buffer, int vertex_count,
                             const uint16_t *indices, int index_count, bool homogeneous_clip_space);
#endif
void MikuPan_RenderUntexturedTriangles3D(float *buffer, int vertex_count,
                                       int depth_mode,
                                       MikuPan_GPUBlendMode blend_mode);
#ifdef __vita__
void MikuPan_RenderOpaqueFinderMaskTriangles(float *buffer, int vertex_count);
/// Draws the "Show FPS" readout into the window. Call once per frame.
void MikuPan_DrawFpsOverlay(void);
#endif
void MikuPan_RenderSolidUntexturedTriangles3D(float *buffer, int vertex_count, int depth_mode);
void MikuPan_RenderTexturedTriangles3DWithState(sceGsTex0 *tex,
                                           float *buffer,
                                           int vertex_count,
                                           int depth_mode,
                                           MikuPan_GPUBlendMode blend_mode);

int MikuPan_RenderTextureIdClipTriangles3DRaw(
    unsigned int texture_id,
    int texture_width,
    int texture_height,
    float *buffer,
    int vertex_count,
    int depth_mode,
    MikuPan_GPUBlendMode blend_mode);

void MikuPan_RenderScreenCopyTriangles3D(sceGsTex0 *tex,
                                      float *buffer,
                                      int vertex_count,
                                      int depth_mode,
                                      MikuPan_GPUBlendMode blend_mode);
/* MikuPan_RenderScreenCopyTriangles3D for the ghost aura (reason AURA). */
void MikuPan_RenderGhostAuraScreenCopyTriangles3D(sceGsTex0 *tex,
                                                  float *buffer,
                                                  int vertex_count,
                                                  int depth_mode,
                                                  MikuPan_GPUBlendMode blend_mode);
void MikuPan_RenderScreenCopyTriangles3DResolve(sceGsTex0 *tex,
                                                float *buffer,
                                                int vertex_count,
                                                int depth_mode,
                                                MikuPan_GPUBlendMode blend_mode);
#ifdef __vita__
/// Five vertices per particle (centre, top, right, bottom, left).
void MikuPan_RenderGhostAuraFans(sceGsTex0 *tex, float *buffer, int vertex_count,
                                 int depth_mode, MikuPan_GPUBlendMode blend_mode);
void MikuPan_RenderScreenCopyDeformGrid(sceGsTex0 *tex, float *buffer, int cols, int rows);
#endif
void MikuPan_RenderScreenCopyTriangles3DFullDeform(sceGsTex0 *tex,
                                                   float *buffer,
                                                   int vertex_count,
                                                   int depth_mode,
                                                   MikuPan_GPUBlendMode blend_mode);
int MikuPan_RenderPauseScreenDeformTriangles(u_int addr, float *buffer,
                                             int vertex_count, int depth_mode,
                                             MikuPan_GPUBlendMode blend_mode);
/// The two ghost seal passes have distinct colours but share the same 17x17 topology.
void MikuPan_RenderEnemyOutGrid(int slot, sceGsTex0 *fallback, float vertices[17 * 17][12],
                                bool overlay = false);
int MikuPan_RenderEnemyOutScreenCaptureTriangles(int slot,
                                                 float *buffer,
                                                 int vertex_count,
                                                 int depth_mode,
                                                 MikuPan_GPUBlendMode blend_mode);
void MikuPan_RenderScreenCopyTriangles3DGSAlpha(sceGsTex0 *tex,
                                                float *buffer,
                                                int vertex_count,
                                                int depth_mode,
                                                u_long gs_alpha);
bool MikuPan_RenderScreenCopyTriangles3DDirectUvGSAlpha(sceGsTex0 *tex,
                                                        float *buffer,
                                                        int vertex_count,
                                                        int depth_mode,
                                                        u_long gs_alpha,
                                                        bool refresh_copy = true,
                                                        bool use_previous_blur_frame = false);
void MikuPan_RenderScreenCopyTriangles3DScreenPos(sceGsTex0 *tex,
                                                   float *buffer,
                                                   int vertex_count,
                                                   int depth_mode,
                                                   MikuPan_GPUBlendMode blend_mode);
void MikuPan_RenderScreenCopyTriangles3DScreenPosGSAlpha(sceGsTex0 *tex,
                                                         float *buffer,
                                                         int vertex_count,
                                                         int depth_mode,
                                                         u_long gs_alpha);
void MikuPan_RenderScreenCopyTriangles3DModulate(sceGsTex0 *tex,
                                                 float *buffer,
                                                 int vertex_count,
                                                 int depth_mode,
                                                 MikuPan_GPUBlendMode blend_mode,
                                                 bool use_feedback);
void MikuPan_RenderFinderViewportBlurTriangles3D(sceGsTex0 *tex,
                                                 float *buffer,
                                                 int vertex_count,
                                                 int depth_mode,
                                                 MikuPan_GPUBlendMode blend_mode);
void MikuPan_RenderScreenCopyTriangles3DSTQ(sceGsTex0 *tex, float *buffer, int vertex_count,
                                            int depth_mode, MikuPan_ScreenCopyReason reason, bool ghost = false);
/* Same draw as MikuPan_RenderScreenCopyTriangles3DSTQ over the triangle list
 * indices[0 .. index_count), which index buffer's vertex_count 12-float
 * vertices. buffer must hold only vertices the indices reference (the
 * screen-copy tests read every vertex in it). On Vita the vertices and
 * 16-bit indices are uploaded as they are; elsewhere the list is expanded. */
#ifdef __vita__
#define MIKUPAN_SCREEN_COPY_INDEXED_MAX_INDICES (32 * 24 * 2 * 3) /* full-screen grid */
#else
#define MIKUPAN_SCREEN_COPY_INDEXED_MAX_INDICES (16 * 16 * 2 * 3) /* parts only */
#endif
void MikuPan_RenderScreenCopyTriangles3DSTQIndexed(sceGsTex0 *tex, float *buffer,
                                                   int vertex_count,
                                                   const uint16_t *indices,
                                                   int index_count,
                                                   int depth_mode,
                                                   MikuPan_ScreenCopyReason reason, bool ghost = false);
/* Screen-copy phase: between Begin and End, a draw whose reason is AURA or
 * FINDER reuses the copy the previous AURA/FINDER draw of the phase used, as
 * long as nothing else has written the copy texture since. The effects then
 * sample one snapshot of the scene, the way the PS2 sampled one 0x1A40 copy,
 * instead of a fresh copy per draw. Every other reason always gets an exact
 * copy. gra2dSubG3 brackets EffectControl(IG31) .. InformationDispMain.
 * No-ops outside PS Vita. */
void MikuPan_ScreenCopyPhaseBegin(void);
void MikuPan_ScreenCopyPhaseEnd(void);
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
void MikuPan_SetFinalAuraDraw(bool enabled);
#endif
const MikuPan_TextureInfo *MikuPan_GetScreenCopyTextureInfo(void);
const MikuPan_ScreenCopyDebugInfo *MikuPan_GetScreenCopyDebugInfo(void);
void MikuPan_SetupFntTexture();
void MikuPan_SetHdFontTexturesEnabled(int enabled);
void MikuPan_SetWorldClipView();
float* MikuPan_GetWorldClipView();
float* MikuPan_GetWorldClip();
void MikuPan_OnSgSetInfiniteLights(const float *eye, const SgLIGHT *lights, int num);
void MikuPan_SetupAmbientLighting(const LIGHT_PACK* lp, float *eyevec);
void MikuPan_SetBakedLighting(int parallel_count,
                              const sceVu0FVECTOR parallel_ambient,
                              const float (*parallel_dcolor)[4],
                              const float (*parallel_scolor)[4],
                              int point_group_count,
                              const int point_lnum[3],
                              const float (*point_dcolor)[4],
                              const float (*point_scolor)[4],
                              const sceVu0FVECTOR point_btimes,
                              int spot_group_count,
                              const int spot_lnum[3],
                              const float (*spot_dcolor)[4],
                              const float (*spot_scolor)[4],
                              const sceVu0FVECTOR spot_btimes,
                              const sceVu0FVECTOR spot_intens,
                              const sceVu0FVECTOR spot_intens_b);
float MikuPan_GetCurrentMaterialAlpha(void);
int MikuPan_IsCurrentMaterialFullyTransparent(void);
void MikuPan_SetMaterial(const sceVu0FVECTOR* ambient,
                         const sceVu0FVECTOR* diffuse,
                         const sceVu0FVECTOR* specular,
                         const sceVu0FVECTOR* emission);
#ifdef BUILD_EU_VERSION
void MikuPan_PrepareJapaneseText();
#endif
void MikuPan_SetFontTexture(int fnt, bool japanese = false);
void MikuPan_DeleteTexture(MikuPan_TextureInfo* texture_info);
MikuPan_TextureInfo* MikuPan_CreateStandaloneGLTexture(sceGsTex0 *tex0);
void MikuPan_SetTexture(sceGsTex0 *tex0);
void MikuPan_SetupCamera(MikuPan_Camera *camera);
void MikuPan_SetupMirrorMtx(float* wv);
void MikuPan_EnableMirrorScissorFromGsBounds(int xmin, int ymin, int xmax, int ymax);
void MikuPan_EnableMirrorScissorFromNdcBounds(float minx, float miny, float maxx, float maxy);
void MikuPan_ClearMirrorScissorDepth(void);
void MikuPan_DisableMirrorScissor(void);
int MikuPan_ShouldUpdateMirrorTexture(int frame_counter);
int MikuPan_ShouldUpdateMirrorTextureEx(int frame_counter, const void *mirror_sgd,
                                        int room_id, int camera_cut, const float *cam_p,
                                        const float *cam_i, float cam_roll,
                                        int xmin, int ymin, int xmax, int ymax);
void MikuPan_MarkMirrorTextureUpdated(int frame_counter, const void *mirror_sgd,
                                     int room_id, const float *cam_p, const float *cam_i,
                                     float cam_roll, int xmin, int ymin, int xmax, int ymax);
#ifdef MIKUPAN_USE_GXM_BACKEND
void MikuPan_BlurMirrorEnter();
void MikuPan_BlurMirrorReturn(int result);
int MikuPan_GPUFinishOffscreenPass(MikuPan_GPUTarget target, unsigned int texture_id);
#endif
int MikuPan_BeginMirrorTextureUpdate(int xmin, int ymin, int xmax, int ymax);
void MikuPan_EndMirrorTextureUpdate(void);
int MikuPan_HasMirrorTexture(void);
void MikuPan_BindMirrorTextureToAuxSlot(void);
void MikuPan_UnbindMirrorTextureFromAuxSlot(void);
/// Brackets the reflected-geometry render in MirrorRender so the mesh
/// render-state setup knows to cull front faces (the reflection flips winding).
void MikuPan_SetMirrorReflectionPass(int active);
void MikuPan_Setup3D();

void MikuPan_Shutdown();
void MikuPan_EndFrame();
void MikuPan_SetModelTransformMatrix(sceVu0FVECTOR* m);
#ifdef __vita__
void MikuPan_SetRoomTransformBatch(bool active);
#endif
void MikuPan_DeferModelTransformMatrix(sceVu0FVECTOR* m);
#ifdef MIKUPAN_VITA_MESH_REFRESH
u_int *MikuPan_TryCharacterRun(u_int *vuvn, u_int *first, bool post);
#endif
void MikuPan_RenderPresetNode(SGDPROCUNITHEADER *pVUVN, SGDPROCUNITHEADER *pPUHead, int *remaining);
void MikuPan_RenderMeshType0x32(SGDPROCUNITHEADER *pVUVN, SGDPROCUNITHEADER *pPUHead);
void MikuPan_RenderMeshType0x82(unsigned int* pVUVN, unsigned int *pPUHead);
void MikuPan_RenderShadowSilhouettePrepared(unsigned int* pVUVN, unsigned int *pPUHead,
                                            const float *shadow_positions,
                                            sceVu0FVECTOR *local_to_world);
void MikuPan_RenderShadowSilhouette0x80(unsigned int* pVUVN, unsigned int *pPUHead);
void MikuPan_RenderMeshType0x2(SGDPROCUNITHEADER *pVUVN, SGDPROCUNITHEADER *pPUHead,
                              const float *vertices, bool rope_gaps = false);
void MikuPan_FlushTexturedSpriteBatch(void);

u_long GSAlphaToOpenGL(int A, int B, int C, int D, int fix);

/// Resolve+downsample the currently-bound DRAW framebuffer into an RGBA8 buffer
/// at PS2 native size, with a top-left origin so the GS-memory side can stuff
/// the bytes straight into PSMCT32. Returns 1 on success, 0 if the source FBO
/// has no usable colour attachment.
int MikuPan_ReadFramebufferRGBA8TopLeft(int width, int height, unsigned char *out_rgba);
/// Same format as MikuPan_ReadFramebufferRGBA8TopLeft, but reads the latest
/// resolved scene framebuffer. Use this for GS freeze-frame copies requested
/// before the current GL frame has been rendered.
int MikuPan_ReadResolvedFramebufferRGBA8TopLeft(int width, int height,
                                                unsigned char *out_rgba);
int MikuPan_ReadSceneFeedbackFramebufferRGBA8TopLeft(int width, int height,
                                                     unsigned char *out_rgba);
int MikuPan_ReadPhotoFramebufferRGBA8TopLeft(int width, int height,
                                             unsigned char *out_rgba);
int MikuPan_ReadPhotoCaptureRectRGBA8TopLeft(int ps2_x, int ps2_y,
                                             int ps2_w, int ps2_h,
                                             int width, int height,
                                             unsigned char *out_rgba);
// A nonzero token means the preview is ready for GPU sampling, but the
// caller must still resolve the CPU pixels with MikuPan_VitaGpuReadPhoto.
int MikuPan_ReadCurrentSceneCaptureRectRGBA8TopLeft(int ps2_x, int ps2_y,
                                                   int ps2_w, int ps2_h,
                                                   int width, int height,
                                                   unsigned char *out_rgba, unsigned int *token);
int MikuPan_CaptureEnemyOutScreen(int slot);
void MikuPan_ClearEnemyOutScreenCapture(int slot);
int MikuPan_GetEnemyOutScreenCaptureTexture(int slot, unsigned int *texture_id,
                                            int *width, int *height);
void MikuPan_SetPhotoCaptureScreenCopyEffectsSuppressed(int suppressed);
int MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed(void);
#ifdef __vita__
int MikuPan_CanReuseBlackPhotoBackground(void);
void MikuPan_BeginPhotoReviewBackground(void);
void MikuPan_EndPhotoReviewBackground(void);
#endif
int MikuPan_ScreenCopyConsoleLogEnabled(void);
int MikuPan_DisableScreenDeformEnabled(void);
int MikuPan_DisablePartsDeformEnabled(void);
void MikuPan_ClearSceneFeedbackFrameHistory(void);
void MikuPan_SuppressNextSceneFeedbackFrameCapture(void);
void MikuPan_CaptureSceneFeedbackFrame(void);
unsigned int MikuPan_RequestGhostFrame(void);
void MikuPan_CaptureGhostFrame(void);
unsigned int MikuPan_RequestPreviousBlurFrame(void);
void MikuPan_ResetBlurFrameHistory(void);
unsigned int MikuPan_GetSceneFeedbackTextureId(int age);
int MikuPan_IsSceneFeedbackTextureValid(int age);
void MikuPan_CapturePhotoFramebuffer(void);
unsigned int MikuPan_GetPhotoFramebufferTextureId(void);
int MikuPan_GetPhotoFramebufferWidth(void);
int MikuPan_GetPhotoFramebufferHeight(void);
int MikuPan_IsBlackWhiteModeActive(void);

/// ----- Shadow pass --------------------------------------------------------
/// PS2-style projector shadow. The original engine (graphics/graph3d/shadow.c)
/// renders each shadow caster's silhouette into a small GS texture from the
/// light's POV, then projects that texture onto receiver geometry as a
/// multiplicative decal. This is the GL equivalent: a 256×256 R8 alpha FBO,
/// an orthographic projection lifted from the PS2 shadow camera, and a
/// receiver-decal pass that reuses the original AssignShadow traversal.
///
/// Lifecycle each frame, called from shadow.c:DrawShadow:
///   1. `BeginShadowPass(world_clip_view)` — bind FBO, save matrices, push
///      the shadow VP onto the mesh shaders' viewProj/mvp uniforms so any
///      caster mesh you draw afterward lands in shadow space.
///   2. Render caster silhouettes through DrawShadowModel using the
///      regular mesh paths redirected to SHADOW_SILHOUETTE_SHADER.
///   3. `EndShadowPass()` — unbind FBO, restore the main camera matrices.
///   4. `BeginShadowReceiverPass()` / `EndShadowReceiverPass()` bracket the
///      AssignShadow receiver traversal and draw transparent black decals.
void MikuPan_BeginShadowPass(float *world_clip_view);
/// Set receiver decal strength from the original PS2 alpha value (0x80 = 1.0).
void MikuPan_SetShadowStrengthFromPs2Alpha(int alpha);
/// Build a GL-convention orthographic light view-projection (NDC [-1,1]) for the
/// shadow projector from world-space inputs. Returns a pointer to a static mat4.
float *MikuPan_ComputeShadowClipView(const float *center,
                                     const float *light_dir,
                                     const float *world_bbox8);
void MikuPan_EndShadowPass(void);
void MikuPan_ShadowReapplyCachedState(void);
void MikuPan_ReleaseShadowResources(void);
void MikuPan_BeginShadowReceiverPass(void);
void MikuPan_EndShadowReceiverPass(void);
/// Debug fallback silhouette renderer. The normal path draws the caster mesh
/// through DrawShadowModel; this remains useful for checking receiver sampling.
void MikuPan_DrawShadowSilhouetteEllipse(void);
unsigned int MikuPan_GetShadowTexture(void);
float       *MikuPan_GetShadowMatrix(void);
int          MikuPan_IsShadowEnabled(void);
int          MikuPan_IsShadowReceiverPassActive(void);
void         MikuPan_SetShadowEnabled(int enabled);
int          MikuPan_IsShadowInspectEnabled(void);
void         MikuPan_SetShadowInspectEnabled(int enabled);
void         MikuPan_GetShadowInspectAngles(float *yaw, float *pitch);
void         MikuPan_SetShadowInspectAngles(float yaw, float pitch);
int          MikuPan_IsShadowInspectWireframe(void);
void         MikuPan_SetShadowInspectWireframe(int enabled);
int          MikuPan_GetShadowResolution(void);
void         MikuPan_SetShadowResolution(int size);
int          MikuPan_IsShadowReceiverDebugViewEnabled(void);
void         MikuPan_SetShadowReceiverDebugViewEnabled(int enabled);
const MikuPan_ShadowDebugInfo *MikuPan_GetShadowDebugInfo(void);
void         MikuPan_ShadowDebugProbeTexture(void);
void         MikuPan_ShadowDebugRecordCasterMeshType(int mesh_type);
void         MikuPan_ShadowDebugRecordReceiverMeshType(int mesh_type);

/// ----- Opt-in Vita dynamic shadows ---------------------------------------
/// The port's PS2 projector shadow re-emits the room as receiver geometry and
/// starts a new scene for every caster, which on SGX543 means a full
/// colour+depth tile reload of the 960x544 scene per caster. These modes keep
/// the player's shadow only, with exactly one caster pass per frame that runs
/// before the scene opens, so the scene is never split.
///
///   0 OFF          - nothing (port default)
///   1 PLAYER_FAST  - Miku's shadow, 128x128 R8 (16 KiB)
///   2 PLAYER_SHARP - Miku's shadow, 256x256 R8 (64 KiB)
enum
{
    MIKUPAN_SHADOW_MODE_OFF = 0,
    MIKUPAN_SHADOW_MODE_PLAYER_FAST = 1,
    MIKUPAN_SHADOW_MODE_PLAYER_SHARP = 2,
};

/// Select a mode; also sets the enabled flag and the R8 silhouette size.
void MikuPan_SetShadowMode(int mode);
int  MikuPan_GetShadowMode(void);
/// Side length of the silhouette map a mode uses, 0 for an unknown mode.
int  MikuPan_ShadowModeResolution(int mode);
/// 1 when room (non-player) casters may run. Player-only modes return 0.
int  MikuPan_ShadowRoomCastersEnabled(void);
/// 1 when the player's caster pass runs before the scene opens.
int  MikuPan_ShadowCasterDeferred(void);
/// Marks the deferred silhouette map as freshly written (pre-pass).
void MikuPan_ShadowCasterMarkReady(void);
/// Consumes that mark: 1 once per frame, in DrawShadow.
int  MikuPan_ShadowCasterTake(void);
/// Rasterises the remembered player caster into the silhouette map. Called
/// from MikuPan_BeginRenderedTick(), before the scene pass opens, so it
/// costs one 16/64 KiB load+store instead of a 960x544 scene split.
/// Returns 1 when the map was written.
int  MikuPan_ShadowPlayerCasterPrePass(void);


MIKUPAN_NAMESPACE_END
#endif //MIKUPAN_SDL_RENDERER_H
