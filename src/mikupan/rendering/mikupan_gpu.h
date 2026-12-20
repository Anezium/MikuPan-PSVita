#include "mikupan/mikupan_region.h"
#ifndef MIKUPAN_GPU_H
#define MIKUPAN_GPU_H

#ifndef MIKUPAN_NO_SDL_GPU
#include "SDL3/SDL_gpu.h"
#endif
#include "SDL3/SDL_video.h"
#include "mikupan/mikupan_basictypes.h"
#include "mikupan/mikupan_types.h"
#include "mikupan_shader.h"


MIKUPAN_NAMESPACE_BEGIN

#ifdef __cplusplus
MIKUPAN_EXTERN_C {
#endif

/// Every shader bytecode format shipped in resources/shaders/ (one
/// subdirectory per format, built by cmake/shadercross.cmake). The device is
/// created with this mask so SDL can pick any backend that consumes one of
/// them; mikupan_shader.c loads the file matching the active device.
#ifndef MIKUPAN_NO_SDL_GPU
#define MIKUPAN_GPU_SHADER_FORMATS                                            \
    (SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL                   \
     | SDL_GPU_SHADERFORMAT_MSL)
#else
#define MIKUPAN_GPU_SHADER_FORMATS 0
#endif

typedef enum MikuPan_GPUTarget
{
    MIKUPAN_GPU_TARGET_SCENE = 0,
    MIKUPAN_GPU_TARGET_WINDOW,
    MIKUPAN_GPU_TARGET_SHADOW,
    MIKUPAN_GPU_TARGET_SCREEN_COPY,
    MIKUPAN_GPU_TARGET_MIRROR
} MikuPan_GPUTarget;

typedef enum MikuPan_GPUBufferKind
{
    MIKUPAN_GPU_BUFFER_VERTEX = 0,
    MIKUPAN_GPU_BUFFER_INDEX,
    MIKUPAN_GPU_BUFFER_UNIFORM_CPU,
    /// Read-only graphics storage buffer, bound to the vertex stage. Used by the
    /// GPU mesh-skinning path to hold the per-frame bone-matrix palette.
    MIKUPAN_GPU_BUFFER_STORAGE
} MikuPan_GPUBufferKind;

typedef enum MikuPan_GPUBlendMode
{
    MIKUPAN_GPU_BLEND_NORMAL = 0,
    MIKUPAN_GPU_BLEND_ADDITIVE,
    MIKUPAN_GPU_BLEND_SUBTRACTIVE,
    MIKUPAN_GPU_BLEND_SRC_MINUS_DST_ALPHA,
    MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD,
    /* The upper byte carries GS FIX until GPUSetBlendMode decodes it. */
    MIKUPAN_GPU_BLEND_FIXED_ALPHA,
    /* Ensure >= 32-bit width on short-enum ABIs (e.g. arm-vita-eabi) so
     * packed GS FIX bits 8..15 are never truncated. */
    MIKUPAN_GPU_BLEND_FORCE_U32 = 0x7fffffff,
} MikuPan_GPUBlendMode;

typedef enum MikuPan_GSAlphaMode
{
    /* (Cs - Cd) * As + Cd = normal source-over */
    MIKUPAN_GS_ALPHA_NORMAL = 0x44,

    /* (Cd - Cs) * As + Cd = destination contrast / finder dither */
    MIKUPAN_GS_ALPHA_DST_MINUS_SRC = 0x41,

    /* (0 - Cs) * As + Cd = subtractive */
    MIKUPAN_GS_ALPHA_SUBTRACTIVE = 0x42,

    /* (Cs - 0) * As + Cd = additive */
    MIKUPAN_GS_ALPHA_ADDITIVE = 0x48,

    /* (Cd - 0) * As + Cd = destination boost */
    MIKUPAN_GS_ALPHA_DST_BOOST = 0x49,

    /* (Cs - Cd) * As + 0 = contrast subtraction */
    MIKUPAN_GS_ALPHA_SRC_MINUS_DST_ALPHA = 0x84,

} MikuPan_GSAlphaMode;

MikuPan_GPUBlendMode MikuPan_GPUBlendModeFromGSAlpha(u_long gs_alpha);

typedef struct MikuPan_GPUUniformBlock
{
    float model[16];
    float view[16];
    float projection[16];
    float mvp[16];
    float modelView[16];
    float viewProj[16];
    float uShadowMatrix[16];
    float uWorldClipView[16];

    float normalMatrix[12];
    float viewNormalMatrix[12];

    float uColor[4];
    float uFog[4];
    float uFogColor[4];
    float uShadowSize[4];
    float uTextureSize[4];
    float uOutputSize[4];
    float uPhotoNegativeContentRect[4];
    float uPhotoNegativeRect[4];
    float uFramebufferUvOffset[4];
    float uFramebufferUvScale[4];
    float uFramebufferContentUvMax[4];
    float uRenderSize[4];

    float uParams0[4];
    float uCrt0[4];
    float uCrt1[4];
    float uCrt2[4];
    float uCrt3[4];
    float uParams1[4];
    // x=strength, y=burn/darkness, z=saturation, w=previous-frame ghost
    float uPs2Feedback[4];
    // rgb=Himuro EF_NEGA colour, a=fade strength
    float uScreenNegative[4];

    int uFlags0[4];
    int uFlags1[4];
    int uFlags2[4];
    // w=HDR output enabled
    int uPadFlags[4];

    // x=paper white in output colorspace, y=usable HDR headroom
    float uHdrOutput[4];

    // x=gray the sampled model texel (black & white mode, baked textures)
    int uFlags3[4];
} MikuPan_GPUUniformBlock;

/// Create the SDL_GPU device and claim the window. gpu_driver requests an
/// SDL_GPU backend by name ("vulkan", "direct3d12", ...); NULL or "" lets SDL
/// pick. Falls back to automatic selection when the named driver fails.
/// gpu_debug creates the device in debug mode (D3D12 debug layer / Vulkan
/// validation): a huge per-command CPU cost, so it should stay off outside of
/// debugging sessions.
int  MikuPan_GPUInit(SDL_Window *window, int vsync, int hdr_enabled,
                     const char *gpu_driver, int gpu_debug);
void MikuPan_GPUShutdown(void);
void MikuPan_GPUWaitIdle(void);
void MikuPan_GPUSetVsync(int vsync);
void MikuPan_GPUSetSwapchainOptions(int vsync, int hdr_enabled);
int MikuPan_GPUIsHdrSwapchainEnabled(void);
int MikuPan_GPUIsHdrDisplayEnabled(void);
int MikuPan_GPUSupportsHdrOutput(void);
float MikuPan_GPUGetHdrSdrWhiteLevel(void);
float MikuPan_GPUGetHdrHeadroom(void);

const char *MikuPan_GPUGetDriverName(void);

#ifndef MIKUPAN_NO_SDL_GPU
SDL_GPUDevice *MikuPan_GPUGetDevice(void);
SDL_GPUCommandBuffer *MikuPan_GPUGetCommandBuffer(void);
SDL_GPURenderPass *MikuPan_GPUGetRenderPass(void);
SDL_GPUTextureFormat MikuPan_GPUGetSwapchainFormat(void);
#endif

void MikuPan_GPUBeginFrame(void);
void MikuPan_GPUEndFrame(void);
void MikuPan_GPUSetSkipDraw(int skip);
void MikuPan_GPUSetPresentInterval(int interval);
void MikuPan_GPURecordGameTicks(int ticks, uint64_t tick1);
#ifdef __vita__
int MikuPan_GPUFullSpeedInBackoff(int enabled, int room);
int MikuPan_GPUAdaptiveTick(int eligible, int room);
#endif
void MikuPan_GPUFlushRenderPass(void);
void MikuPan_GPUBeginRenderPass(void);
void MikuPan_GPUResolveSceneForSampling(void);
void MikuPan_GPUResolveSceneForPresent(void);

void MikuPan_GPUCreateInternalBuffer(int width, int height, int msaa);
void MikuPan_GPUDestroyInternalBuffer(void);
unsigned int MikuPan_GPUGetSceneTextureId(void);
unsigned int MikuPan_GPUGetSceneWidth(void);
unsigned int MikuPan_GPUGetSceneHeight(void);
int MikuPan_GPUGetSceneMSAA(void);
/* Size the scene target would be allocated at with the current
 * settings. Differs from MikuPan_GPUGetSceneWidth/Height until the
 * change is applied, which the renderer does at a frame boundary. */
unsigned int MikuPan_GPUGetRequestedSceneWidth(void);
unsigned int MikuPan_GPUGetRequestedSceneHeight(void);

unsigned int MikuPan_GPUCreateBuffer(unsigned int size,
                                     MikuPan_GPUBufferKind kind);
unsigned int MikuPan_GPUCreateUniformCPUBuffer(unsigned int size);
void MikuPan_GPUReleaseBuffer(unsigned int id);
unsigned int MikuPan_GPUGetLiveBufferCount(void);
unsigned int MikuPan_GPUGetFreeBufferSlotCount(void);
unsigned int MikuPan_GPUGetMaxBufferCount(void);
void MikuPan_GPUUploadBuffer(unsigned int id, unsigned int size,
                             const void *data);
#ifdef __vita__
// Call immediately before the two consecutive uploads for one indexed draw.
int MikuPan_GPUPrepareIndexedStream(unsigned int vertex_bytes, unsigned int index_bytes);
#endif
#ifdef MIKUPAN_VITA_MESH_REFRESH
// Each checked upload targets a private mesh VAO. If persistent allocation
// fails after GPU idle, all blocks of that rejected draw may be reclaimed.
int MikuPan_GPUUploadMeshBuffer(unsigned int id, unsigned int size, const void *data,
                                unsigned int mesh_vao);
#endif
void MikuPan_GPUUpdateUniformCPUBuffer(unsigned int id, unsigned int size,
                                       const void *data);

unsigned int MikuPan_GPUCreateTextureFromSurface(SDL_Surface* surface);

unsigned int MikuPan_GPUCreateTextureRGBA8(int width, int height,
                                           const void *pixels,
                                           int pitch,
                                           int repeat,
                                           int mipmaps);
#ifdef MIKUPAN_USE_GXM_BACKEND
/// Whether one speculative upload fits without reclaiming GPU memory.
int MikuPan_VitaGpuCanPreloadTexture(int width, int height);
/// Mark a GXM texture as live on the current frame for LRU cache eviction.
void MikuPan_VitaGpuTouchTexture(unsigned int id);
/// Query GXM texture residency metadata. Returns 1 when `id` is live.
int MikuPan_VitaGpuGetTextureUsage(unsigned int id, uint32_t *out_last_frame,
                                   size_t *out_bytes, int *out_is_cdram);
/// Current monotonic GXM frame counter.
uint32_t MikuPan_VitaGpuGetFrameIndex(void);
/// Return success independently of an optional deferred readback token.
int MikuPan_VitaGpuSubmitPhoto(unsigned int source, unsigned int id,
                               const float *vertices, unsigned int *token);
int MikuPan_VitaGpuReadPhoto(unsigned int token, int width, int height,
                             unsigned char *out, int wait);
int MikuPan_VitaGpuMatchesSpriteUpload(int pipeline, const float *vertices, unsigned int bytes);
/* --- Planar YUV420p movie textures ----------------------------------------
 * The .pss FMV path uploads Y/U/V as three U8_R textures and converts to RGB
 * in movie_yuv_f.gxp. That removes the whole sws_scale pass and drops the
 * per-frame upload from W*H*4 to W*H*1.5 bytes. The plane ring holds
 * kMovieYuvRingSlots (5) frames of planes, the same window the deferred-free
 * queue waits out, so a slot is only rewritten after the GPU is done with it.
 */
/// Build the plane ring for a WxH movie. Returns 1 when movie_yuv_f is loaded
/// and every plane is a strided R8 surface; 0 means the caller must keep the
/// RGBA sws_scale path. Recreates the ring when the size changes.
int MikuPan_VitaGpuMovieYuvCreateRing(int width, int height);
void MikuPan_VitaGpuMovieYuvDestroyRing(void);
/// Upload one frame's planes into the next ring slot; out_ids receives
/// {Y, U, V}. Returns 1 on success, 0 when the ring is missing or a plane is
/// unusable (wrong pitch, null data).
int MikuPan_VitaGpuMovieYuvUploadFrame(const void *y, int y_stride,
                                       const void *u, int u_stride,
                                       const void *v, int v_stride,
                                       unsigned int out_ids[3]);
/// Select the colour constants the shader uses: MPEG limited or JPEG full
/// range, BT.601 or BT.709 coefficients.
void MikuPan_VitaGpuMovieYuvSetColorimetry(int full_range, int bt709);
void MikuPan_VitaGpuDrawPhotoPreview(unsigned int texture, unsigned int black,
                                    const float *vertices);
int MikuPan_VitaGpuPhotoFade(unsigned int src, int x, int y, int w, int h,
                             unsigned int dst, int width, int height, unsigned char *work);
/// Tightly packed 4- or 8-bit rows with a full palette. The image
/// fills the upper left corner. Pixels outside it are RGBA zero.
unsigned int MikuPan_GPUCreateTextureIndexed(int width, int height, const uint8_t* indices,
                                              const uint32_t* palette, int colors,
                                              int image_width, int image_height);
#endif
unsigned int MikuPan_GPUCreateTextureR8Target(int width, int height);
unsigned int MikuPan_GPUCreateRenderTextureRGBA8(int width, int height);
unsigned int MikuPan_GPUCreateDepthTexture(int width, int height);
void MikuPan_GPUReleaseTexture(unsigned int id);
/// Raw SDL_GPUTexture handle for a texture id, or NULL. Used as an ImGui
/// ImTextureID (the SDL_GPU3 backend expects an SDL_GPUTexture*, not the id).
#ifndef MIKUPAN_NO_SDL_GPU
SDL_GPUTexture *MikuPan_GPUGetTextureHandle(unsigned int id);
#else
void *MikuPan_GPUGetTextureHandle(unsigned int id);
#endif
void MikuPan_GPUSetSamplerNearestOverride(int enabled);
void MikuPan_GPUUploadTextureRGBA8(unsigned int id, int width, int height,
                                   const void *pixels, int pitch);
int MikuPan_GPUReadTextureRGBA8(unsigned int texture_id, int width, int height,
                                unsigned char *out_rgba);
/// Scale a region of one texture onto the top-left dst_w x dst_h of another
/// (a render texture), nearest filter, every channel copied as is. Recorded
/// into the frame's command buffer. Returns 0 if either texture is unknown or
/// the region does not fit.
int MikuPan_GPUBlitTextureRegion(unsigned int src_texture_id, int src_x,
                                 int src_y, int src_w, int src_h,
                                 unsigned int dst_texture_id, int dst_w,
                                 int dst_h);
int MikuPan_GPUReadTextureR8(unsigned int texture_id, int size,
                             unsigned char *out_r8);

/* Render-depth point visibility test.
 *   1 = visible
 *   0 = occluded or clipped
 *  -1 = unavailable
 */
int MikuPan_GPUDepthQueryPointVisibleWorld(const float world_pos[4]);
int MikuPan_GPUDepthQueryPointVisibleWorldScreen(const float world_pos[4],
                                                 float screen_x,
                                                 float screen_y);
// Pending asynchronous results are distinct from tested occlusion (0).
#define MIKUPAN_GPU_DEPTH_QUERY_PENDING (-2)
int MikuPan_GPUDepthQueryPointVisibleWorldScreenQueued(int kind,
                                                       int object_id,
                                                       int point_index,
                                                       const float world_pos[4],
                                                       float screen_x,
                                                       float screen_y);
bool MikuPan_GPUCopyTexture(unsigned int src_texture_id,
                           unsigned int dst_texture_id,
                           int width,
                           int height);

unsigned int MikuPan_GPURegisterVertexArray(int pipeline_type,
                                            unsigned int num_buffers,
                                            const unsigned int *buffers,
                                            unsigned int ibo);
void MikuPan_GPUUpdateVertexArrayBuffers(unsigned int vao,
                                         unsigned int num_buffers,
                                         const unsigned int *buffers,
                                         unsigned int ibo);
void MikuPan_GPUBindVertexArray(unsigned int vao);
unsigned int MikuPan_GPUGetBoundVertexArray(void);
/// Free a VAO id registered with MikuPan_GPURegisterVertexArray so the slot can
/// be reused. Call when a mesh-cache entry that owns the VAO is destroyed.
void MikuPan_GPUReleaseVertexArray(unsigned int vao);

void MikuPan_GPUSetCurrentShader(int shader_index);
int  MikuPan_GPUGetCurrentShader(void);
void MikuPan_GPUInvalidatePipelines(void);

void MikuPan_GPUSetRenderState3D(void);
void MikuPan_GPUSetRenderState3DMirror(void);
void MikuPan_GPUSetRenderState2D(void);
void MikuPan_GPUSetRenderState2DDepth(void);
void MikuPan_GPUSetRenderStateSprite3D(void);
void MikuPan_GPUSetRenderStateShadow(void);
void MikuPan_GPUSetRenderStateShadowReceiver(void);
void MikuPan_GPUSetDepthWrite(int enabled);
void MikuPan_GPUSetDepthFunc(unsigned int gl_func);
void MikuPan_GPUSetBlendMode(int enabled, MikuPan_GPUBlendMode mode);
void MikuPan_GPUSetCullBack(void);
void MikuPan_GPUSetCullFront(void);
void MikuPan_GPUSetCullNone(void);
void MikuPan_GPUSetColorWriteMask(int r, int g, int b, int a);
void MikuPan_GPUSetFillLine(int enabled);

void MikuPan_GPUSetViewport(int x, int y, int w, int h);
void MikuPan_GPUSetScissor(int x, int y, int w, int h);
void MikuPan_GPUDisableScissor(void);
void MikuPan_GPUClearDepth(void);

void MikuPan_GPUSetTarget(MikuPan_GPUTarget target, int clear);
void MikuPan_GPUSetShadowTarget(unsigned int texture_id, int size,
                                int clear);
void MikuPan_GPUSetScreenCopyTarget(unsigned int texture_id, int width,
                                    int height, int clear);
void MikuPan_GPUSetMirrorTarget(unsigned int color_id, unsigned int depth_id,
                                int clear);

void MikuPan_GPUBindTextureSlot(int slot, unsigned int texture_id);
unsigned int MikuPan_GPUGetBoundTexture0(void);

/// Bind a storage buffer (created with MIKUPAN_GPU_BUFFER_STORAGE) to vertex
/// storage slot 0 for the next draw(s) in the active pass. Pass 0 to unbind.
/// Used by the GPU skinning path to supply the bone-matrix palette.
void MikuPan_GPUSetVertexStorageBuffer(unsigned int buffer_id);

/// Supply the bone-matrix palette for the next skinned draw to a backend with
/// no vertex storage buffer. `palette` points at `bones` sceVu0FMATRIX rows
/// (64 B each, lcp[].lwmtx layout: rows 0..2 rotate, row 3 translates and row
/// 3's w carries the PS2 normal scale) and stays valid until the next skinning
/// call. Backends with a storage buffer ignore it.
void MikuPan_GPUSetSkinPalette(const void *palette, int bones, unsigned long long hash);

void MikuPan_GPUDrawArrays(unsigned int gl_mode, int first, int count);
void MikuPan_GPUDrawElements(unsigned int gl_mode, int count,
                             unsigned int gl_index_type,
                             const void *indices);

MikuPan_GPUUniformBlock *MikuPan_GPUUniforms(void);
MikuPan_LightData *MikuPan_GPULightData(void);
MikuPan_MaterialData *MikuPan_GPUMaterialData(void);
void MikuPan_GPUSetMatrix4(const char *name, const float *mat);
void MikuPan_GPUSetMatrix3(const char *name, const float *mat);
#ifdef __vita__
/// Camera and model matrices set on every model change, by id instead of by
/// name (MikuPan_GPUSetMatrix4/3 compare strings). The 3x3 ids take a packed
/// column-major mat3, like MikuPan_GPUSetMatrix3. Vita backends only.
typedef enum MikuPan_GPUMatrixId
{
    MIKUPAN_GPU_MATRIX_MODEL = 0,
    MIKUPAN_GPU_MATRIX_VIEW,
    MIKUPAN_GPU_MATRIX_PROJECTION,
    MIKUPAN_GPU_MATRIX_MODEL_VIEW,
    MIKUPAN_GPU_MATRIX_MVP,
    MIKUPAN_GPU_MATRIX_VIEW_PROJ,
    MIKUPAN_GPU_MATRIX_NORMAL3,
    MIKUPAN_GPU_MATRIX_VIEW_NORMAL3
} MikuPan_GPUMatrixId;
void MikuPan_GPUSetMatrixById(MikuPan_GPUMatrixId id, const float *mat);
#endif
void MikuPan_GPUSetVec4(const char *name, const float *vec);
void MikuPan_GPUSetInt(const char *name, int value);
/// Per-draw flag of the textured mesh shader: gray the sampled texel. Only
/// marks the fragment uniforms dirty when the value changes.
void MikuPan_GPUSetBlackWhiteTexel(int enabled);
/* The sprite shader takes its output from sRGB to the HDR swapchain's linear
 * scale (paper white from the last postprocess pass).  Only for UI drawn
 * straight onto the window after that pass. */
void MikuPan_GPUSetUiHdrOutput(int enabled);
void MikuPan_GPUSetFloat(const char *name, float value);
void MikuPan_GPUSetVec2(const char *name, float x, float y);

#ifdef __cplusplus
}
#endif


MIKUPAN_NAMESPACE_END
#endif // MIKUPAN_GPU_H
