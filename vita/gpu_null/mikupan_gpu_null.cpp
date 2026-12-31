#include "mikupan/mikupan_region.h"
#include "mikupan/rendering/mikupan_gpu.h"
#include "mikupan/rendering/mikupan_shader.h"
#include "mikupan_gpu_null.h"

#include <SDL3/SDL_surface.h>
#include <SDL3/SDL_timer.h>
#include <stdio.h>
#include <string.h>

static MikuPan_NullGpuStats g_null_stats = {};
static uint64_t g_frame_begin_ticks = 0;

extern "C" const MikuPan_NullGpuStats *MikuPan_NullGpuGetStats(void)
{
    return &g_null_stats;
}

extern "C" void MikuPan_NullGpuResetStats(void)
{
    memset(&g_null_stats, 0, sizeof(g_null_stats));
}

extern "C" int MikuPan_NullGpuWriteCensusCsv(const char *path)
{
    if (!path)
        return 0;
    FILE *f = fopen(path, "wb");
    if (!f)
        return 0;
    fprintf(f, "metric,value\n");
    fprintf(f, "frames,%llu\n", (unsigned long long)g_null_stats.frames);
    fprintf(f, "draw_arrays_calls,%llu\n", (unsigned long long)g_null_stats.draw_arrays_calls);
    fprintf(f, "draw_elements_calls,%llu\n", (unsigned long long)g_null_stats.draw_elements_calls);
    fprintf(f, "total_vertices,%llu\n", (unsigned long long)g_null_stats.total_vertices);
    fprintf(f, "target_switches,%llu\n", (unsigned long long)g_null_stats.target_switches);
    fprintf(f, "buffer_creates,%llu\n", (unsigned long long)g_null_stats.buffer_creates);
    fprintf(f, "buffer_uploads,%llu\n", (unsigned long long)g_null_stats.buffer_uploads);
    fprintf(f, "buffer_upload_bytes,%llu\n", (unsigned long long)g_null_stats.buffer_upload_bytes);
    fprintf(f, "texture_creates,%llu\n", (unsigned long long)g_null_stats.texture_creates);
    fprintf(f, "texture_uploads,%llu\n", (unsigned long long)g_null_stats.texture_uploads);
    fprintf(f, "read_rgba8_calls,%llu\n", (unsigned long long)g_null_stats.read_rgba8_calls);
    fprintf(f, "read_r8_calls,%llu\n", (unsigned long long)g_null_stats.read_r8_calls);
    fprintf(f, "depth_query_calls,%llu\n", (unsigned long long)g_null_stats.depth_query_calls);
    fprintf(f, "blit_calls,%llu\n", (unsigned long long)g_null_stats.blit_calls);
    fprintf(f, "copy_tex_calls,%llu\n", (unsigned long long)g_null_stats.copy_tex_calls);
    fclose(f);
    return 1;
}

MIKUPAN_NAMESPACE_BEGIN

static MikuPan_GPUUniformBlock g_uniforms = {};
static MikuPan_LightData g_lights = {};
static MikuPan_MaterialData g_material = {};

static constexpr unsigned int kMaxBuffers = 4096;
static constexpr unsigned int kMaxTextures = 4096;
static constexpr unsigned int kMaxVaos = 2048;

static unsigned char g_buffer_used[kMaxBuffers] = {};
static unsigned char g_texture_used[kMaxTextures] = {};
static unsigned char g_vao_used[kMaxVaos] = {};
static unsigned int g_live_buffers = 0;

static unsigned int g_scene_tex_id = 1;
static unsigned int g_scene_w = 640;
static unsigned int g_scene_h = 448;
static int g_scene_msaa = 1;
static unsigned int g_bound_vao = 0;
static unsigned int g_bound_tex0 = 0;
static int g_current_shader = 0;
static int g_shader_override = -1;
static unsigned int g_shader_gen = 1;

u_int shader_list[MAX_SHADER_PROGRAMS] = {};

static unsigned int AllocSlot(unsigned char *table, unsigned int max_slots, unsigned int *live_counter)
{
    for (unsigned int i = 1; i < max_slots; ++i)
    {
        if (!table[i])
        {
            table[i] = 1;
            if (live_counter)
                ++(*live_counter);
            return i;
        }
    }
    return 0;
}

static void FreeSlot(unsigned char *table, unsigned int max_slots, unsigned int id, unsigned int *live_counter)
{
    if (id > 0 && id < max_slots && table[id])
    {
        table[id] = 0;
        if (live_counter && *live_counter > 0)
            --(*live_counter);
    }
}

MikuPan_GPUBlendMode MikuPan_GPUBlendModeFromGSAlpha(u_long gs_alpha)
{
    if ((gs_alpha & 0xffULL) == 0x64ULL && ((gs_alpha >> 32) & 0xffULL) <= 128ULL)
    {
        return (MikuPan_GPUBlendMode)(MIKUPAN_GPU_BLEND_FIXED_ALPHA |
                                      (((unsigned int)((gs_alpha >> 32) & 0xffULL)) << 8));
    }
    switch (gs_alpha & 0xffULL)
    {
        case MIKUPAN_GS_ALPHA_ADDITIVE:
        case MIKUPAN_GS_ALPHA_DST_BOOST:
            return MIKUPAN_GPU_BLEND_ADDITIVE;
        case MIKUPAN_GS_ALPHA_SUBTRACTIVE:
            return MIKUPAN_GPU_BLEND_SUBTRACTIVE;
        case MIKUPAN_GS_ALPHA_DST_MINUS_SRC:
            return MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD;
        case MIKUPAN_GS_ALPHA_NORMAL:
        default:
            return MIKUPAN_GPU_BLEND_NORMAL;
    }
}

int MikuPan_GPUInit(SDL_Window *window, int vsync, int hdr_enabled,
                    const char *gpu_driver, int gpu_debug)
{
    (void)window;
    (void)vsync;
    (void)hdr_enabled;
    (void)gpu_driver;
    (void)gpu_debug;
    memset(g_buffer_used, 0, sizeof(g_buffer_used));
    memset(g_texture_used, 0, sizeof(g_texture_used));
    memset(g_vao_used, 0, sizeof(g_vao_used));
    g_live_buffers = 0;
    g_scene_tex_id = AllocSlot(g_texture_used, kMaxTextures, NULL);
    return 1;
}

void MikuPan_GPUShutdown(void)
{
    memset(g_buffer_used, 0, sizeof(g_buffer_used));
    memset(g_texture_used, 0, sizeof(g_texture_used));
    memset(g_vao_used, 0, sizeof(g_vao_used));
    g_live_buffers = 0;
}

void MikuPan_GPUWaitIdle(void) {}
void MikuPan_GPUSetVsync(int vsync) { (void)vsync; }
void MikuPan_GPUSetSwapchainOptions(int vsync, int hdr_enabled) { (void)vsync; (void)hdr_enabled; }
int MikuPan_GPUIsHdrSwapchainEnabled(void) { return 0; }
int MikuPan_GPUIsHdrDisplayEnabled(void) { return 0; }
int MikuPan_GPUSupportsHdrOutput(void) { return 0; }
float MikuPan_GPUGetHdrSdrWhiteLevel(void) { return 1.0f; }
float MikuPan_GPUGetHdrHeadroom(void) { return 1.0f; }
const char *MikuPan_GPUGetDriverName(void) { return "vita-null"; }

void MikuPan_GPUBeginFrame(void)
{
    ++g_null_stats.frames;
    g_frame_begin_ticks = SDL_GetPerformanceCounter();
}

void MikuPan_GPUEndFrame(void)
{
    if (g_frame_begin_ticks != 0)
    {
        uint64_t now = SDL_GetPerformanceCounter();
        uint64_t freq = SDL_GetPerformanceFrequency();
        if (freq > 0 && now >= g_frame_begin_ticks)
            g_null_stats.last_frame_work_us = ((now - g_frame_begin_ticks) * 1000000ULL) / freq;
    }
}
void MikuPan_GPUFlushRenderPass(void) {}
#ifdef __vita__
int MikuPan_GPUPrepareIndexedStream(unsigned int, unsigned int) { return 1; }
#endif
void MikuPan_GPUSetSkipDraw(int skip) { (void)skip; }
void MikuPan_GPUSetPresentInterval(int interval) { (void)interval; }
void MikuPan_GPURecordGameTicks(int ticks, uint64_t tick1)
{
    g_null_stats.game_ticks += ticks;
    g_null_stats.skipped_ticks += ticks == 2;
    g_null_stats.tick1_counter += tick1;
}
#ifdef __vita__
int MikuPan_GPUAdaptiveTick(int, int) { return 0; }

int MikuPan_GPUFullSpeedInBackoff(int enabled, int room)
{
    (void)enabled;
    (void)room;
    return 0;
}
#endif

void MikuPan_GPUBeginRenderPass(void) {}
void MikuPan_GPUResolveSceneForSampling(void) {}
void MikuPan_GPUResolveSceneForPresent(void) {}

void MikuPan_GPUCreateInternalBuffer(int width, int height, int msaa)
{
    g_scene_w = width > 0 ? (unsigned int)width : 640U;
    g_scene_h = height > 0 ? (unsigned int)height : 448U;
    g_scene_msaa = msaa > 0 ? msaa : 1;
    if (g_scene_tex_id == 0)
        g_scene_tex_id = AllocSlot(g_texture_used, kMaxTextures, NULL);
}

void MikuPan_GPUDestroyInternalBuffer(void) {}
unsigned int MikuPan_GPUGetSceneTextureId(void) { return g_scene_tex_id; }
/* The null backend draws nothing, so the copy-free screen effect path in
 * mikupan_sprite.cpp only needs the symbol to exist. */
extern "C" int MikuPan_VitaGpuIsSceneTargetActive(void) { return 0; }
extern "C" unsigned int MikuPan_VitaGpuFreshBlackSceneSerial(void) { return 0; }
extern "C" unsigned int MikuPan_VitaGpuPrefilterFinderBlur(unsigned int) { return 0; }
extern "C" void MikuPan_VitaGpuDrawSolidTriangles(const float *, int count)
{
    MikuPan_GPUDrawArrays(0x0004 /* GL_TRIANGLES */, 0, count);
}
/* Screen-copy reuse never triggers here: it requires the scene target to be
 * active, which the stub above never reports. */
extern "C" unsigned int MikuPan_VitaGpuTextureWriteSerial(unsigned int texture_id)
{
    (void)texture_id;
    return 0;
}
extern "C" int MikuPan_VitaGpuCopyIsCurrent(unsigned int src, unsigned int dst)
{
    (void)src;
    (void)dst;
    return 0;
}
extern "C" void MikuPan_VitaGpuNoteScreenCopyReused(void) {}
extern "C" void MikuPan_VitaGpuNoteScreenCopyPhaseReused(void) {}
extern "C" void MikuPan_VitaGpuSetCopyReason(int reason) { (void)reason; }
extern "C" void MikuPan_VitaGpuSceneNdcBoxToUv(const float ndc[4], float out[4])
{
    out[0] = (ndc[0] + 1.0f) * 0.5f;
    out[1] = (1.0f - ndc[3]) * 0.5f;
    out[2] = (ndc[2] + 1.0f) * 0.5f;
    out[3] = (1.0f - ndc[1]) * 0.5f;
}
extern "C" void MikuPan_VitaGpuUploadTextureRGBA8Opaque(unsigned int id, int width, int height,
                                                        const void *pixels, int pitch)
{
    MikuPan_GPUUploadTextureRGBA8(id, width, height, pixels, pitch);
}
unsigned int MikuPan_GPUGetSceneWidth(void) { return g_scene_w; }
unsigned int MikuPan_GPUGetSceneHeight(void) { return g_scene_h; }
int MikuPan_GPUGetSceneMSAA(void) { return g_scene_msaa; }
/* The null backend has no 3D Resolution presets: it renders nothing, so
 * the requested size is always the one it already holds. */
unsigned int MikuPan_GPUGetRequestedSceneWidth(void) { return g_scene_w; }
unsigned int MikuPan_GPUGetRequestedSceneHeight(void) { return g_scene_h; }

unsigned int MikuPan_GPUCreateBuffer(unsigned int size, MikuPan_GPUBufferKind kind)
{
    (void)size;
    (void)kind;
    ++g_null_stats.buffer_creates;
    return AllocSlot(g_buffer_used, kMaxBuffers, &g_live_buffers);
}

unsigned int MikuPan_GPUCreateUniformCPUBuffer(unsigned int size)
{
    return MikuPan_GPUCreateBuffer(size, MIKUPAN_GPU_BUFFER_UNIFORM_CPU);
}

void MikuPan_GPUReleaseBuffer(unsigned int id)
{
    FreeSlot(g_buffer_used, kMaxBuffers, id, &g_live_buffers);
}

unsigned int MikuPan_GPUGetLiveBufferCount(void) { return g_live_buffers; }
unsigned int MikuPan_GPUGetFreeBufferSlotCount(void) { return (kMaxBuffers - 1) - g_live_buffers; }
unsigned int MikuPan_GPUGetMaxBufferCount(void) { return kMaxBuffers - 1; }

void MikuPan_GPUUploadBuffer(unsigned int id, unsigned int size, const void *data)
{
    (void)id;
    (void)data;
    ++g_null_stats.buffer_uploads;
    g_null_stats.buffer_upload_bytes += size;
}

void MikuPan_GPUUpdateUniformCPUBuffer(unsigned int id, unsigned int size, const void *data)
{
    MikuPan_GPUUploadBuffer(id, size, data);
}

unsigned int MikuPan_GPUCreateTextureFromSurface(SDL_Surface *surface)
{
    (void)surface;
    ++g_null_stats.texture_creates;
    return AllocSlot(g_texture_used, kMaxTextures, NULL);
}

unsigned int MikuPan_GPUCreateTextureRGBA8(int width, int height, const void *pixels,
                                           int pitch, int repeat, int mipmaps)
{
    (void)width; (void)height; (void)pixels; (void)pitch; (void)repeat; (void)mipmaps;
    ++g_null_stats.texture_creates;
    return AllocSlot(g_texture_used, kMaxTextures, NULL);
}

unsigned int MikuPan_GPUCreateTextureR8Target(int width, int height)
{
    (void)width; (void)height;
    ++g_null_stats.texture_creates;
    return AllocSlot(g_texture_used, kMaxTextures, NULL);
}

unsigned int MikuPan_GPUCreateRenderTextureRGBA8(int width, int height)
{
    (void)width; (void)height;
    ++g_null_stats.texture_creates;
    return AllocSlot(g_texture_used, kMaxTextures, NULL);
}

unsigned int MikuPan_GPUCreateDepthTexture(int width, int height)
{
    (void)width; (void)height;
    ++g_null_stats.texture_creates;
    return AllocSlot(g_texture_used, kMaxTextures, NULL);
}

void MikuPan_GPUReleaseTexture(unsigned int id)
{
    FreeSlot(g_texture_used, kMaxTextures, id, NULL);
}

void *MikuPan_GPUGetTextureHandle(unsigned int id)
{
    (void)id;
    return NULL;
}

void MikuPan_GPUSetSamplerNearestOverride(int enabled) { (void)enabled; }

void MikuPan_GPUUploadTextureRGBA8(unsigned int id, int width, int height,
                                   const void *pixels, int pitch)
{
    (void)id; (void)width; (void)height; (void)pixels; (void)pitch;
    ++g_null_stats.texture_uploads;
}

int MikuPan_GPUReadTextureRGBA8(unsigned int texture_id, int width, int height,
                                unsigned char *out_rgba)
{
    (void)texture_id;
    ++g_null_stats.read_rgba8_calls;
    if (out_rgba && width > 0 && height > 0)
        memset(out_rgba, 0, (size_t)width * (size_t)height * 4U);
    return 1;
}

int MikuPan_GPUBlitTextureRegion(unsigned int src_texture_id, int src_x,
                                 int src_y, int src_w, int src_h,
                                 unsigned int dst_texture_id, int dst_w,
                                 int dst_h)
{
    (void)src_texture_id; (void)src_x; (void)src_y; (void)src_w; (void)src_h;
    (void)dst_texture_id; (void)dst_w; (void)dst_h;
    ++g_null_stats.blit_calls;
    return 1;
}

int MikuPan_GPUReadTextureR8(unsigned int texture_id, int size, unsigned char *out_r8)
{
    (void)texture_id; (void)size; (void)out_r8;
    ++g_null_stats.read_r8_calls;
    return 0;
}

int MikuPan_GPUDepthQueryPointVisibleWorld(const float world_pos[4])
{
    (void)world_pos;
    ++g_null_stats.depth_query_calls;
    return 0;
}

int MikuPan_GPUDepthQueryPointVisibleWorldScreen(const float world_pos[4],
                                                 float screen_x, float screen_y)
{
    (void)world_pos; (void)screen_x; (void)screen_y;
    ++g_null_stats.depth_query_calls;
    return 0;
}

int MikuPan_GPUDepthQueryPointVisibleWorldScreenQueued(int kind, int object_id,
                                                       int point_index,
                                                       const float world_pos[4],
                                                       float screen_x, float screen_y)
{
    (void)kind; (void)object_id; (void)point_index;
    (void)world_pos; (void)screen_x; (void)screen_y;
    ++g_null_stats.depth_query_calls;
    return MIKUPAN_GPU_DEPTH_QUERY_PENDING;
}

bool MikuPan_GPUCopyTexture(unsigned int src_texture_id, unsigned int dst_texture_id,
                            int width, int height)
{
    ++g_null_stats.copy_tex_calls;
    return width > 0 && height > 0 && src_texture_id != dst_texture_id &&
           src_texture_id > 0 && src_texture_id < kMaxTextures && g_texture_used[src_texture_id] &&
           dst_texture_id > 0 && dst_texture_id < kMaxTextures && g_texture_used[dst_texture_id];
}

unsigned int MikuPan_GPURegisterVertexArray(int pipeline_type, unsigned int num_buffers,
                                            const unsigned int *buffers, unsigned int ibo)
{
    (void)pipeline_type; (void)num_buffers; (void)buffers; (void)ibo;
    return AllocSlot(g_vao_used, kMaxVaos, NULL);
}

void MikuPan_GPUUpdateVertexArrayBuffers(unsigned int vao, unsigned int num_buffers,
                                         const unsigned int *buffers, unsigned int ibo)
{
    (void)vao; (void)num_buffers; (void)buffers; (void)ibo;
}

void MikuPan_GPUBindVertexArray(unsigned int vao) { g_bound_vao = vao; }
unsigned int MikuPan_GPUGetBoundVertexArray(void) { return g_bound_vao; }
void MikuPan_GPUReleaseVertexArray(unsigned int vao) { FreeSlot(g_vao_used, kMaxVaos, vao, NULL); }

void MikuPan_GPUSetCurrentShader(int shader_index) { g_current_shader = shader_index; }
int MikuPan_GPUGetCurrentShader(void) { return g_current_shader; }
void MikuPan_GPUInvalidatePipelines(void) {}

void MikuPan_GPUSetRenderState3D(void) {}
void MikuPan_GPUSetRenderState3DMirror(void) {}
void MikuPan_GPUSetRenderState2D(void) {}
void MikuPan_GPUSetRenderState2DDepth(void) {}
void MikuPan_GPUSetRenderStateSprite3D(void) {}
void MikuPan_GPUSetRenderStateShadow(void) {}
void MikuPan_GPUSetRenderStateShadowReceiver(void) {}
void MikuPan_GPUSetDepthWrite(int enabled) { (void)enabled; }
void MikuPan_GPUSetDepthFunc(unsigned int gl_func) { (void)gl_func; }
void MikuPan_GPUSetBlendMode(int enabled, MikuPan_GPUBlendMode mode) { (void)enabled; (void)mode; }
void MikuPan_GPUSetCullBack(void) {}
void MikuPan_GPUSetCullFront(void) {}
void MikuPan_GPUSetCullNone(void) {}
void MikuPan_GPUSetColorWriteMask(int r, int g, int b, int a) { (void)r; (void)g; (void)b; (void)a; }
void MikuPan_GPUSetFillLine(int enabled) { (void)enabled; }

void MikuPan_GPUSetViewport(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }
void MikuPan_GPUSetScissor(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }
void MikuPan_GPUDisableScissor(void) {}
void MikuPan_GPUClearDepth(void) {}

void MikuPan_GPUSetTarget(MikuPan_GPUTarget target, int clear)
{
    (void)target; (void)clear;
    ++g_null_stats.target_switches;
}

void MikuPan_GPUSetShadowTarget(unsigned int texture_id, int size, int clear)
{
    (void)texture_id; (void)size; (void)clear;
    ++g_null_stats.target_switches;
}

void MikuPan_GPUSetScreenCopyTarget(unsigned int texture_id, int width, int height, int clear)
{
    (void)texture_id; (void)width; (void)height; (void)clear;
    ++g_null_stats.target_switches;
}

void MikuPan_GPUSetMirrorTarget(unsigned int color_id, unsigned int depth_id, int clear)
{
    (void)color_id; (void)depth_id; (void)clear;
    ++g_null_stats.target_switches;
}

void MikuPan_GPUBindTextureSlot(int slot, unsigned int texture_id)
{
    if (slot == 0)
        g_bound_tex0 = texture_id;
}

unsigned int MikuPan_GPUGetBoundTexture0(void) { return g_bound_tex0; }
void MikuPan_GPUSetVertexStorageBuffer(unsigned int buffer_id) { (void)buffer_id; }
void MikuPan_GPUSetSkinPalette(const void *palette, int bones, unsigned long long hash)
{
    (void)palette;
    (void)bones;
    (void)hash;
}

void MikuPan_GPUDrawArrays(unsigned int gl_mode, int first, int count)
{
    (void)gl_mode; (void)first;
    ++g_null_stats.draw_arrays_calls;
    if (count > 0)
        g_null_stats.total_vertices += (uint64_t)count;
}

void MikuPan_GPUDrawElements(unsigned int gl_mode, int count,
                             unsigned int gl_index_type, const void *indices)
{
    (void)gl_mode; (void)gl_index_type; (void)indices;
    ++g_null_stats.draw_elements_calls;
    if (count > 0)
        g_null_stats.total_vertices += (uint64_t)count;
}

MikuPan_GPUUniformBlock *MikuPan_GPUUniforms(void) { return &g_uniforms; }
MikuPan_LightData *MikuPan_GPULightData(void) { return &g_lights; }
MikuPan_MaterialData *MikuPan_GPUMaterialData(void) { return &g_material; }

void MikuPan_GPUSetMatrix4(const char *name, const float *mat) { (void)name; (void)mat; }
void MikuPan_GPUSetMatrix3(const char *name, const float *mat) { (void)name; (void)mat; }
#ifdef __vita__
void MikuPan_GPUSetMatrixById(MikuPan_GPUMatrixId id, const float *mat) { (void)id; (void)mat; }
#endif
void MikuPan_GPUSetVec4(const char *name, const float *vec) { (void)name; (void)vec; }
void MikuPan_GPUSetInt(const char *name, int value) { (void)name; (void)value; }
void MikuPan_GPUSetBlackWhiteTexel(int enabled) { g_uniforms.uFlags3[0] = enabled ? 1 : 0; }
void MikuPan_GPUSetUiHdrOutput(int enabled) { (void)enabled; }
void MikuPan_GPUSetFloat(const char *name, float value) { (void)name; (void)value; }
void MikuPan_GPUSetVec2(const char *name, float x, float y) { (void)name; (void)x; (void)y; }

// -- Shader registry (replaces mikupan_shader.cpp on Null backend) -----------

int MikuPan_InitShaders()
{
    for (int i = 0; i < MAX_SHADER_PROGRAMS; ++i)
        shader_list[i] = (u_int)(i + 1);
    return 0;
}

u_int MikuPan_SetCurrentShaderProgram(int shader_program)
{
    int effective = (g_shader_override >= 0) ? g_shader_override : shader_program;
    if (effective < 0 || effective >= MAX_SHADER_PROGRAMS)
        effective = 0;
    g_current_shader = effective;
    MikuPan_GPUSetCurrentShader(effective);
    return shader_list[effective];
}

u_int MikuPan_GetCurrentShaderProgram()
{
    if (g_current_shader < 0 || g_current_shader >= MAX_SHADER_PROGRAMS)
        return 0;
    return shader_list[g_current_shader];
}

void MikuPan_SetUniformMatrix4fvToAllShaders(float *mat, char *name) { MikuPan_GPUSetMatrix4(name, mat); }
void MikuPan_SetUniformMatrix3fvToAllShaders(float *mat, char *name) { MikuPan_GPUSetMatrix3(name, mat); }
void MikuPan_SetUniformMatrix4fvToCurrentShader(float *mat, char *name) { MikuPan_GPUSetMatrix4(name, mat); }
void MikuPan_SetUniformMatrix3fvToCurrentShader(float *mat, char *name) { MikuPan_GPUSetMatrix3(name, mat); }
void MikuPan_SetUniform4fvToAllShaders(float *vector, char *name) { MikuPan_GPUSetVec4(name, vector); }
void MikuPan_SetUniform4fvToCurrentShader(float *vector, char *name) { MikuPan_GPUSetVec4(name, vector); }
void MikuPan_SetUniform1iToAllShaders(int value, char *name) { MikuPan_GPUSetInt(name, value); }
void MikuPan_SetUniform1iToCurrentShader(int value, char *name) { MikuPan_GPUSetInt(name, value); }
void MikuPan_SetUniform1fToAllShaders(float value, char *name) { MikuPan_GPUSetFloat(name, value); }
void MikuPan_SetUniform1fToCurrentShader(float value, char *name) { MikuPan_GPUSetFloat(name, value); }
void MikuPan_SetUniform2fToAllShaders(float x, float y, char *name) { MikuPan_GPUSetVec2(name, x, y); }
void MikuPan_SetUniform2fToCurrentShader(float x, float y, char *name) { MikuPan_GPUSetVec2(name, x, y); }
void MikuPan_ResetShaderCache(void) { ++g_shader_gen; }
unsigned int MikuPan_GetShaderGeneration(void) { return g_shader_gen; }
void MikuPan_SetShaderOverride(int shader_index) { g_shader_override = shader_index; }
int MikuPan_GetShaderOverride(void) { return g_shader_override; }

int MikuPan_ReloadShader(int idx, char *err_buf, int err_buf_size)
{
    (void)idx;
    if (err_buf && err_buf_size > 0)
        snprintf(err_buf, (size_t)err_buf_size, "shader reload disabled on Vita null backend");
    return -1;
}

int MikuPan_ReloadAllShaders(char *err_buf, int err_buf_size)
{
    return MikuPan_ReloadShader(-1, err_buf, err_buf_size);
}

const char *MikuPan_GetShaderName(int idx)
{
    static const char *kNames[MAX_SHADER_PROGRAMS] = {
        "MESH_0x2", "MESH_0xA", "MESH_0x12", "UNTEXTURED_COLOURED_SPRITE",
        "BOUNDING_BOX", "SPRITE", "SPRITE_ALPHA_AS_RGB", "NORMALS_0x12",
        "NORMALS_0x2", "POSTPROCESS", "SHADOW_BLOB", "SHADOW_SILHOUETTE",
        "SHADOW_RECEIVER", "CAMERA_DEBUG", "HEAT_HAZE", "FINDER_VIEWPORT_BLUR",
        "MESH_0x2_SKINNED", "MESH_0xA_SKINNED",
#ifdef __vita__
        "FINDER_BLUR_COMPOSITE", "FINDER_DITHER_BOOST",
#endif
    };
    return (idx >= 0 && idx < MAX_SHADER_PROGRAMS) ? kNames[idx] : "UNKNOWN";
}

const char *MikuPan_GetShaderVertSource(int idx) { (void)idx; return NULL; }
const char *MikuPan_GetShaderGeomSource(int idx) { (void)idx; return NULL; }
const char *MikuPan_GetShaderFragSource(int idx) { (void)idx; return NULL; }

MIKUPAN_NAMESPACE_END
