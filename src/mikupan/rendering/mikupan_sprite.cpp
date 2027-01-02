#include "mikupan/mikupan_region.h"
#include "mikupan_renderer_internal.h"
#include "graphics/graph2d/message.h"
#include "mikupan/debug/mikupan_logging_c.h"
#include "mikupan/mikupan_utils.h"
#include "mikupan/gameplay/mikupan_effect_compat.h"
#include "mikupan/ui/mikupan_ui.h"
#include "mikupan/ui/mikupan_ui_debug.h"
#include "mikupan_pipeline.h"
#include "mikupan_gpu.h"
#include "mikupan_profiler.h"
#include "mikupan_shader.h"
#include "main/glob.h"
#ifdef __vita__
#include "enums.h"
#include "mikupan/mikupan_config.h"
#endif
#include <math.h>
#include <string.h>
#if defined(__vita__) && (defined(__ARM_NEON__) || defined(__ARM_NEON))
#include <arm_neon.h>
#define MIKUPAN_COPY_BOUNDS_NEON 1
#endif

#ifdef __vita__
// Full batches flush before the next quad. Keep both deferred queues intact.
#define TEXTURED_SPRITE_BATCH_MAX 2048
#else
#define TEXTURED_SPRITE_BATCH_MAX 4096
#endif
#define MESSAGE_SPRITE_QUEUE_MAX 32768
#define LATE_2D_OVERLAY_QUEUE_MAX 8192


MIKUPAN_NAMESPACE_BEGIN

typedef struct
{
    int active;
    int sprite_count;
    GLuint texture_id;
    int depth_enabled;
} MikuPan_TexturedSpriteBatch;

typedef struct
{
    MikuPan_Rect src;
    MikuPan_Rect dst;
    u_char r;
    u_char g;
    u_char b;
    u_char a;
    float depth;
    int depth_enabled;
    MikuPan_TextureInfo *texture_info;
} MikuPan_QueuedMessageSprite;

typedef enum
{
    MIKUPAN_LATE_2D_TEXTURED,
    MIKUPAN_LATE_2D_UNTEXTURED,
    MIKUPAN_LATE_2D_MESSAGE,
} MikuPan_Late2DOverlayKind;

typedef struct
{
    MikuPan_Late2DOverlayKind kind;
    sceGsTex0 tex;
    union
    {
        float textured[4][12];
        float untextured[4][8];
        MikuPan_QueuedMessageSprite message;
    } vertices;
    int depth_enabled;
    int depth_write;
    unsigned int depth_func;
    MikuPan_GPUBlendMode blend_mode;
} MikuPan_Late2DOverlayPrimitive;

static MikuPan_TexturedSpriteBatch g_textured_sprite_batch = {0};
static float g_textured_sprite_cpu_buf[TEXTURED_SPRITE_BATCH_MAX * 6 * 12];
static MikuPan_QueuedMessageSprite
    g_message_sprite_queue[MESSAGE_SPRITE_QUEUE_MAX];
static int g_message_sprite_queue_count = 0;
static MikuPan_Late2DOverlayPrimitive
    g_late_2d_overlay_queue[LATE_2D_OVERLAY_QUEUE_MAX];
static int g_late_2d_overlay_queue_count = 0;
static int g_late_2d_overlay_queue_depth = 0;
static int g_late_2d_overlay_queue_flushing = 0;
static GLuint g_screen_copy_texture = 0;
#ifdef __vita__
static bool g_review_rectangle_pending;
static unsigned int g_black_copy_serial;
static void CheckPhotoReviewRectangle(const float *buffer);
#endif
/* Logical size the effect UV math and uRenderSize are written against. */
static int g_screen_copy_w = 0;
static int g_screen_copy_h = 0;
/* Size the copy texture was allocated at. Equal to the logical size on
 * desktop; the physical scene size on PS Vita (see
 * MikuPan_UpdateScreenCopyTexture). */
static int g_screen_copy_alloc_w = 0;
static int g_screen_copy_alloc_h = 0;
static float g_screen_copy_uv_offset[2] = {0.0f, 0.0f};
static float g_screen_copy_uv_scale[2] = {1.0f, 1.0f};
static float g_screen_copy_content_uv_max[2] = {1.0f, 1.0f};
static MikuPan_ScreenCopyDebugInfo g_screen_copy_debug = {0};

/* What a screen-copy draw samples from g_screen_copy_texture. Vita uses it
 * to decide whether the copy already taken can serve the draw. */
typedef enum MikuPan_ScreenCopySample
{
    MIKUPAN_SCREEN_COPY_SAMPLE_ANY = 0,     /* unknown: the whole copy */
    MIKUPAN_SCREEN_COPY_SAMPLE_DST,         /* the shaded pixel (heat_haze modes 1 and 4) */
    MIKUPAN_SCREEN_COPY_SAMPLE_UV_AND_DST,  /* saturate(uv) and the shaded pixel (modes 2 and 5) */
    MIKUPAN_SCREEN_COPY_SAMPLE_GHOST,       /* UV and destination plus one PS2 field pixel */
    MIKUPAN_SCREEN_COPY_SAMPLE_MAPPED_UV,   /* offset + uv * scale for uv.xy and uv.zw (mode 0) */
    MIKUPAN_SCREEN_COPY_SAMPLE_BLUR,        /* the shaded pixel +- 6 pixels (finder_blur_f) */
} MikuPan_ScreenCopySample;

static int MikuPan_ScreenCopyTrackBegin(void);
static void MikuPan_ScreenCopyTrackEnd(int tracked, const float *buffer,
                                       int vertex_count, int stride, int pos);
void MikuPan_ScreenCopyPhaseInvalidate(void);

static float MikuPan_NormalizeSpriteDepthValue(float z);
static void MikuPan_CopyAndNormalizeSpriteDepth(float dst[4][12], const float *src);
static void MikuPan_NormalizeUntexturedTriangleDepths(float *buffer, int vertex_count);
static void MikuPan_RenderSpriteInternal(MikuPan_Rect src, MikuPan_Rect dst,
                                         u_char r, u_char g, u_char b,
                                         u_char a,
                                         MikuPan_TextureInfo *texture_info,
                                         float depth, int depth_enabled);

static void MikuPan_RenderSprite2DInternal(sceGsTex0 *tex, float *buffer,
    int depth_enabled, int depth_write, unsigned int depth_func,
    int shader, MikuPan_GPUBlendMode blend_mode, int nearest_sampler);

static int MikuPan_IsLate2DOverlayQueueActive(void)
{
    return g_late_2d_overlay_queue_depth > 0 &&
           !g_late_2d_overlay_queue_flushing;
}

static int MikuPan_QueueLate2DTexturedOverlay(sceGsTex0 *tex,
                                              const float *buffer,
                                              int depth_enabled,
                                              int depth_write,
                                              unsigned int depth_func,
                                              MikuPan_GPUBlendMode blend_mode)
{
    if (tex == NULL || buffer == NULL ||
        g_late_2d_overlay_queue_count >= LATE_2D_OVERLAY_QUEUE_MAX)
    {
        return 0;
    }

    MikuPan_Late2DOverlayPrimitive *queued =
        &g_late_2d_overlay_queue[g_late_2d_overlay_queue_count++];
    queued->kind = MIKUPAN_LATE_2D_TEXTURED;
    queued->tex = *tex;
    queued->blend_mode = blend_mode;
    memcpy(queued->vertices.textured, buffer, sizeof(queued->vertices.textured));
    queued->depth_enabled = depth_enabled;
    queued->depth_write = depth_write;
    queued->depth_func = depth_func;
    return 1;
}

static int MikuPan_QueueLate2DUntexturedOverlay(const float *buffer,
                                                int depth_enabled,
                                                int depth_write,
                                                unsigned int depth_func)
{
    if (buffer == NULL ||
        g_late_2d_overlay_queue_count >= LATE_2D_OVERLAY_QUEUE_MAX)
    {
        return 0;
    }

    MikuPan_Late2DOverlayPrimitive *queued =
        &g_late_2d_overlay_queue[g_late_2d_overlay_queue_count++];
    queued->kind = MIKUPAN_LATE_2D_UNTEXTURED;
    queued->depth_enabled = depth_enabled;
    queued->depth_write = depth_write;
    queued->depth_func = depth_func;
    memcpy(queued->vertices.untextured,
           buffer,
           sizeof(queued->vertices.untextured));
    return 1;
}

static int MikuPan_QueueLate2DMessageOverlay(MikuPan_Rect src,
                                             MikuPan_Rect dst,
                                             u_char r,
                                             u_char g,
                                             u_char b,
                                             u_char a,
                                             float depth,
                                             int depth_enabled,
                                             MikuPan_TextureInfo *texture_info)
{
    if (texture_info == NULL ||
        g_late_2d_overlay_queue_count >= LATE_2D_OVERLAY_QUEUE_MAX)
    {
        return 0;
    }

    MikuPan_Late2DOverlayPrimitive *queued =
        &g_late_2d_overlay_queue[g_late_2d_overlay_queue_count++];
    queued->kind = MIKUPAN_LATE_2D_MESSAGE;
    queued->depth_enabled = depth_enabled;
    queued->depth_write = depth_enabled ? 1 : 0;
    queued->depth_func = GL_LEQUAL;
    queued->vertices.message.src = src;
    queued->vertices.message.dst = dst;
    queued->vertices.message.r = r;
    queued->vertices.message.g = g;
    queued->vertices.message.b = b;
    queued->vertices.message.a = a;
    queued->vertices.message.depth = depth;
    queued->vertices.message.depth_enabled = depth_enabled;
    queued->vertices.message.texture_info = texture_info;
    return 1;
}

void MikuPan_Render2DMessage(DISP_SPRT *sprite, float scale)
{
    MikuPan_Rect dst_rect = {0};
    MikuPan_Rect src_rect = {0};
    MikuPan_TextureInfo *texture_info = MikuPan_GetCurrentFontTexture();

    src_rect.x = (float) sprite->u;
    src_rect.y = (float) sprite->v;

    src_rect.w = (float) sprite->w;
    src_rect.h = (float) sprite->h;

    dst_rect.x = (float) sprite->x;
    dst_rect.y = (float) sprite->y;

    dst_rect.w = (float) sprite->w * scale;
    dst_rect.h = (float) sprite->h * scale;

    if (texture_info == NULL)
    {
        return;
    }

    float depth = MikuPan_NormalizeSpriteDepthValue((float)sprite->z);

    if (MikuPan_IsLate2DOverlayQueueActive())
    {
        if (!MikuPan_QueueLate2DMessageOverlay(
                src_rect,
                dst_rect,
                sprite->r,
                sprite->g,
                sprite->b,
                sprite->alpha,
                depth,
                1,
                texture_info))
        {
            info_log("Late 2D message overlay queue overflow");
        }
        return;
    }

    if (g_message_sprite_queue_count >= MESSAGE_SPRITE_QUEUE_MAX)
    {
        info_log("2D message queue overflow; drawing queued text early");
        MikuPan_Flush2DMessageQueue();
    }

    if (g_message_sprite_queue_count < MESSAGE_SPRITE_QUEUE_MAX)
    {
        MikuPan_QueuedMessageSprite *queued =
            &g_message_sprite_queue[g_message_sprite_queue_count++];
        queued->src = src_rect;
        queued->dst = dst_rect;
        queued->r = sprite->r;
        queued->g = sprite->g;
        queued->b = sprite->b;
        queued->a = sprite->alpha;
        queued->depth = depth;
        queued->depth_enabled = 1;
        queued->texture_info = texture_info;
    }
}

void MikuPan_DiscardSpriteQueues(void)
{
    g_message_sprite_queue_count = 0;
    g_late_2d_overlay_queue_count = 0;
    g_late_2d_overlay_queue_depth = 0;
    g_textured_sprite_batch = {};
#ifdef __vita__
    /* Queued sprites are the only writes the serial tracker can classify.
     * If they are discarded the bridge cannot prove what reached the scene. */
    MikuPan_ScreenCopyPhaseInvalidate();
#endif
}

void MikuPan_Flush2DMessageQueue(void)
{
    for (int i = 0; i < g_message_sprite_queue_count; i++)
    {
        const MikuPan_QueuedMessageSprite *queued =
            &g_message_sprite_queue[i];

        MikuPan_RenderSpriteInternal(queued->src, queued->dst,
                                     queued->r, queued->g, queued->b,
                                     queued->a, queued->texture_info,
                                     queued->depth,
                                     queued->depth_enabled);
    }

    g_message_sprite_queue_count = 0;
    MikuPan_FlushTexturedSpriteBatch();
}

void MikuPan_BeginLate2DOverlayQueue(void)
{
    g_late_2d_overlay_queue_depth++;
}

void MikuPan_EndLate2DOverlayQueue(void)
{
    if (g_late_2d_overlay_queue_depth > 0)
    {
        g_late_2d_overlay_queue_depth--;
    }
}

void MikuPan_FlushLate2DOverlayQueue(void)
{
    g_late_2d_overlay_queue_flushing = 1;

    for (int i = 0; i < g_late_2d_overlay_queue_count; i++)
    {
        MikuPan_Late2DOverlayPrimitive *queued =
            &g_late_2d_overlay_queue[i];

        if (queued->kind == MIKUPAN_LATE_2D_TEXTURED)
        {
            MikuPan_RenderSprite2DInternal(
                &queued->tex, &queued->vertices.textured[0][0],
                queued->depth_enabled, queued->depth_write, queued->depth_func,
                SPRITE_SHADER, queued->blend_mode, 0);
        }
        else if (queued->kind == MIKUPAN_LATE_2D_MESSAGE)
        {
            MikuPan_QueuedMessageSprite *message =
                &queued->vertices.message;

            MikuPan_RenderSpriteInternal(message->src, message->dst,
                                         message->r, message->g, message->b,
                                         message->a, message->texture_info,
                                         message->depth,
                                         message->depth_enabled);
        }
        else
        {
            if (queued->depth_enabled)
            {
                MikuPan_RenderUntexturedSpriteDepthState(
                    &queued->vertices.untextured[0][0],
                    queued->depth_enabled,
                    queued->depth_write,
                    queued->depth_func);
            }
            else
            {
                MikuPan_RenderUntexturedSprite(
                    &queued->vertices.untextured[0][0]);
            }
        }
    }

    g_late_2d_overlay_queue_count = 0;
    g_late_2d_overlay_queue_flushing = 0;
    MikuPan_FlushTexturedSpriteBatch();
}

void MikuPan_RenderLine(float x1, float y1, float x2, float y2, u_char r,
                        u_char g, u_char b, u_char a)
{
    MikuPan_FlushTexturedSpriteBatch();
    float render_w;
    float render_h;
    MikuPan_GetFrameRenderResolution(&render_w, &render_h);
    const float dx = x2 - x1;
    const float dy = y2 - y1;
    const float len = sqrtf(dx * dx + dy * dy);
    float ox = 0.5f;
    float oy = 0.5f;
    float ndc[4][2];

    float colours[4] = {
        MikuPan_ConvertScaleColor(r),
        MikuPan_ConvertScaleColor(g),
        MikuPan_ConvertScaleColor(b),
        MikuPan_ConvertScaleColor(a)
    };

    if (len > 0.00001f)
    {
        ox = (-dy / len) * 0.5f;
        oy = ( dx / len) * 0.5f;
    }

    MikuPan_ConvertPs2HalfScreenCoordToNDCMaintainAspectRatio(
        ndc[0], render_w, render_h, x1 - ox, y1 - oy);
    MikuPan_ConvertPs2HalfScreenCoordToNDCMaintainAspectRatio(
        ndc[1], render_w, render_h, x1 + ox, y1 + oy);
    MikuPan_ConvertPs2HalfScreenCoordToNDCMaintainAspectRatio(
        ndc[2], render_w, render_h, x2 - ox, y2 - oy);
    MikuPan_ConvertPs2HalfScreenCoordToNDCMaintainAspectRatio(
        ndc[3], render_w, render_h, x2 + ox, y2 + oy);

    float vertices[6][8] =
    {
        { colours[0], colours[1], colours[2], colours[3], ndc[0][0], ndc[0][1], 0.0f, 1.0f},
        { colours[0], colours[1], colours[2], colours[3], ndc[1][0], ndc[1][1], 0.0f, 1.0f},
        { colours[0], colours[1], colours[2], colours[3], ndc[2][0], ndc[2][1], 0.0f, 1.0f},
        { colours[0], colours[1], colours[2], colours[3], ndc[2][0], ndc[2][1], 0.0f, 1.0f},
        { colours[0], colours[1], colours[2], colours[3], ndc[1][0], ndc[1][1], 0.0f, 1.0f},
        { colours[0], colours[1], colours[2], colours[3], ndc[3][0], ndc[3][1], 0.0f, 1.0f},
    };

    MikuPan_SetCurrentShaderProgram(UNTEXTURED_COLOURED_SPRITE_SHADER);
    MikuPan_PipelineInfo* pipeline = MikuPan_GetPipelineInfo(COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER, pipeline->buffers[0].id,
        (GLsizeiptr)sizeof(vertices), vertices);

    MikuPan_SetRenderState2D();

    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, 6);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, &vertices[0][0], 6, 8, 4);
}

void MikuPan_RenderBoundingBox(sceVu0FVECTOR *vertices)
{
    if (!MikuPan_IsBoundingBoxRendering())
    {
        return;
    }

    MikuPan_FlushTexturedSpriteBatch();

    float bounding_box_color[4] = {0.0f, 1.0f, 0.0f, 1.0f};

    MikuPan_SetCurrentShaderProgram(BOUNDING_BOX_SHADER);
    MikuPan_PipelineInfo* pipeline = MikuPan_GetPipelineInfo(POSITION4);
    MikuPan_SetRenderState3D();

    MikuPan_SetUniform4fvToCurrentShader(bounding_box_color, "uColor");

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER, pipeline->buffers[0].id,
        (GLsizeiptr)pipeline->buffers[0].buffer_length,
        vertices);

    for (int i = 0; i < 6; i++)
    {
        MikuPan_TimedDrawArrays(GL_LINE_LOOP, i * 4, 4);
    }
}

void MikuPan_FlushTexturedSpriteBatch(void)
{
    MIKUPAN_PERF_SCOPE(PERF_SECT_BATCH_FLUSH);

    if (!g_textured_sprite_batch.active || g_textured_sprite_batch.sprite_count == 0)
    {
        g_textured_sprite_batch.active = 0;
        g_textured_sprite_batch.sprite_count = 0;
        g_textured_sprite_batch.depth_enabled = 0;
        return;
    }

    MikuPan_SetCurrentShaderProgram(SPRITE_SHADER);
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);
    MikuPan_BindVAO(pipeline->vao);
    if (g_textured_sprite_batch.depth_enabled)
    {
        MikuPan_SetRenderState2DDepth();
    }
    else
    {
        MikuPan_SetRenderState2D();
    }

    MikuPan_ActiveTextureCached(GL_TEXTURE0);
    MikuPan_BindTexture2DCached(g_textured_sprite_batch.texture_id);

    int n_verts = g_textured_sprite_batch.sprite_count * 6;
    MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id,
        (GLsizeiptr)(n_verts * 12 * sizeof(float)),
        g_textured_sprite_cpu_buf);

    int mode = MikuPan_IsWireframeRendering() ? GL_LINES : GL_TRIANGLES;
    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_TimedDrawArrays(mode, 0, n_verts);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, g_textured_sprite_cpu_buf, n_verts, 12, 8);
    MikuPan_PerfDrawCall();

    g_textured_sprite_batch.active = 0;
    g_textured_sprite_batch.sprite_count = 0;
    g_textured_sprite_batch.depth_enabled = 0;
}

static void MikuPan_RenderSpriteInternal(MikuPan_Rect src, MikuPan_Rect dst,
                                         u_char r, u_char g, u_char b,
                                         u_char a,
                                         MikuPan_TextureInfo *texture_info,
                                         float depth, int depth_enabled)
{
    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);

    if (texture_info == NULL)
    {
        info_log("Cannot render texture due texture_info being NULL");
        return;
    }

    if (MikuPan_IsLate2DOverlayQueueActive())
    {
        if (!MikuPan_QueueLate2DMessageOverlay(
                src, dst, r, g, b, a, depth, depth_enabled, texture_info))
        {
            info_log("Late 2D message overlay queue overflow");
        }
        return;
    }

    float ndc[4] = {0};
    float render_w;
    float render_h;
    MikuPan_GetFrameRenderResolution(&render_w, &render_h);
    MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio(ndc, render_w, render_h, dst.x, dst.y);
    MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio(&ndc[2], render_w, render_h, dst.x + dst.w, dst.y + dst.h);

    float texW = (float) (texture_info->width);
    float texH = (float) (texture_info->height);

    float halfU = 0.5f / texW;
    float halfV = 0.5f / texH;

    float u0 = (src.x / texW) + halfU;
    float v0 = (src.y / texH) + halfV;
    float u1 = ((src.x + src.w) / texW) - halfU;
    float v1 = ((src.y + src.h) / texH) - halfV;

    const float c0 = MikuPan_ConvertScaleColor(r);
    const float c1 = MikuPan_ConvertScaleColor(g);
    const float c2 = MikuPan_ConvertScaleColor(b);
    const float c3 = MikuPan_ConvertScaleColor(a);

    // Flush if the texture changes or batch is full.
    if (g_textured_sprite_batch.active &&
        (g_textured_sprite_batch.texture_id != texture_info->id ||
         g_textured_sprite_batch.depth_enabled != depth_enabled ||
         g_textured_sprite_batch.sprite_count >= TEXTURED_SPRITE_BATCH_MAX))
    {
        MikuPan_FlushTexturedSpriteBatch();
    }

    if (!g_textured_sprite_batch.active)
    {
        g_textured_sprite_batch.active = 1;
        g_textured_sprite_batch.texture_id = texture_info->id;
        g_textured_sprite_batch.depth_enabled = depth_enabled;
        g_textured_sprite_batch.sprite_count = 0;
    }

    // Append 6 vertices (two triangles forming the quad: TL, BL, TR, TR, BL, BR).
    float *vp = g_textured_sprite_cpu_buf + g_textured_sprite_batch.sprite_count * 6 * 12;

    #define WRITE_VERT(idx, vu, vv, vx, vy) do { \
        float *p = vp + (idx) * 12; \
        p[0] = (vu); p[1] = (vv); p[2] = 0.0f; p[3] = 0.0f; \
        p[4] = c0;   p[5] = c1;   p[6] = c2;   p[7] = c3;   \
        p[8] = (vx); p[9] = (vy); p[10] = (depth); p[11] = 1.0f; \
    } while (0)

    WRITE_VERT(0, u0, v0, ndc[0], ndc[1]);  // TL
    WRITE_VERT(1, u0, v1, ndc[0], ndc[3]);  // BL
    WRITE_VERT(2, u1, v0, ndc[2], ndc[1]);  // TR
    WRITE_VERT(3, u1, v0, ndc[2], ndc[1]);  // TR
    WRITE_VERT(4, u0, v1, ndc[0], ndc[3]);  // BL
    WRITE_VERT(5, u1, v1, ndc[2], ndc[3]);  // BR

    #undef WRITE_VERT

    g_textured_sprite_batch.sprite_count++;
}

void MikuPan_RenderSprite(MikuPan_Rect src, MikuPan_Rect dst, u_char r,
                          u_char g, u_char b, u_char a,
                          MikuPan_TextureInfo *texture_info)
{
    MikuPan_RenderSpriteInternal(src, dst, r, g, b, a, texture_info, 0.0f, 0);
}

#ifdef MIKUPAN_USE_GXM_BACKEND
/*
 * YUV420p movie quad. The sprite batch keys its state on one texture id, so a
 * three-plane draw goes straight through the pipeline instead: same geometry,
 * half-texel inset, fade colour and 2D render state as the batched RGBA path,
 * which keeps the letterbox, the fade-in ramp and the subtitles drawn after it
 * byte-identical to the sws_scale path.
 */
void MikuPan_RenderMovieSprite(MikuPan_Rect src, MikuPan_Rect dst, u_char r,
                               u_char g, u_char b, u_char a,
                               MikuPan_TextureInfo *y_info,
                               unsigned int u_texture, unsigned int v_texture)
{
    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);

    if (y_info == NULL || y_info->id == 0 || u_texture == 0 || v_texture == 0 ||
        y_info->width <= 0 || y_info->height <= 0)
    {
        info_log("Cannot render YUV movie frame");
        return;
    }

    float ndc[4] = {0};
    float render_w;
    float render_h;
    MikuPan_GetFrameRenderResolution(&render_w, &render_h);
    MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio(ndc, render_w, render_h, dst.x, dst.y);
    MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio(&ndc[2], render_w, render_h, dst.x + dst.w, dst.y + dst.h);

    /* The inset is half a luma texel, exactly as the RGBA path computes it.
     * On the half-size chroma planes the same normalised offset is one chroma
     * texel, which only trims the outermost half pixel. */
    const float texW = (float) (y_info->width);
    const float texH = (float) (y_info->height);
    const float halfU = 0.5f / texW;
    const float halfV = 0.5f / texH;

    const float u0 = (src.x / texW) + halfU;
    const float v0 = (src.y / texH) + halfV;
    const float u1 = ((src.x + src.w) / texW) - halfU;
    const float v1 = ((src.y + src.h) / texH) - halfV;

    const float c0 = MikuPan_ConvertScaleColor(r);
    const float c1 = MikuPan_ConvertScaleColor(g);
    const float c2 = MikuPan_ConvertScaleColor(b);
    const float c3 = MikuPan_ConvertScaleColor(a);

    float verts[6][12];

    #define WRITE_MOVIE_VERT(idx, vu, vv, vx, vy) do { \
        float *p = verts[(idx)]; \
        p[0] = (vu); p[1] = (vv); p[2] = 0.0f; p[3] = 0.0f; \
        p[4] = c0;   p[5] = c1;   p[6] = c2;   p[7] = c3;   \
        p[8] = (vx); p[9] = (vy); p[10] = 0.0f; p[11] = 1.0f; \
    } while (0)

    WRITE_MOVIE_VERT(0, u0, v0, ndc[0], ndc[1]);  // TL
    WRITE_MOVIE_VERT(1, u0, v1, ndc[0], ndc[3]);  // BL
    WRITE_MOVIE_VERT(2, u1, v0, ndc[2], ndc[1]);  // TR
    WRITE_MOVIE_VERT(3, u1, v0, ndc[2], ndc[1]);  // TR
    WRITE_MOVIE_VERT(4, u0, v1, ndc[0], ndc[3]);  // BL
    WRITE_MOVIE_VERT(5, u1, v1, ndc[2], ndc[3]);  // BR

    #undef WRITE_MOVIE_VERT

    MikuPan_FlushTexturedSpriteBatch();

    MikuPan_SetCurrentShaderProgram(MOVIE_YUV_SHADER);
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);
    MikuPan_BindVAO(pipeline->vao);
    MikuPan_SetRenderState2D();

    MikuPan_BindTextureSlotCached(0, y_info->id);
    MikuPan_BindTextureSlotCached(1, u_texture);
    MikuPan_BindTextureSlotCached(2, v_texture);

    MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id,
                             (GLsizeiptr)sizeof(verts), &verts[0][0]);

    MikuPan_GPUSetBlendMode(1, MIKUPAN_GPU_BLEND_NORMAL);

    const int mode = MikuPan_IsWireframeRendering() ? GL_LINES : GL_TRIANGLES;
    MikuPan_TimedDrawArrays(mode, 0, 6);

    /* Unbind auxiliary chroma slots so freed movie ring IDs are never retained
     * in the engine bind cache after teardown. */
    MikuPan_BindTextureSlotCached(1, 0);
    MikuPan_BindTextureSlotCached(2, 0);

    /* Subtitles and the HUD that follow expect the sprite program. */
    MikuPan_SetCurrentShaderProgram(SPRITE_SHADER);
}
#endif

// Replaces the texture named by the TEX0 of the film grain while
// MikuPan_RenderScreenGrain draws.
static unsigned int g_screen_grain_texture = 0;

static void MikuPan_RenderSprite2DInternal(sceGsTex0 *tex, float *buffer,
                                           int depth_enabled,
                                           int depth_write,
                                           unsigned int depth_func,
                                           int shader,
                                           MikuPan_GPUBlendMode blend_mode,
                                           int nearest_sampler)
{
    float upload_buffer[4][12];

#ifdef __vita__
    // Both the fast blended and the discard sprite shaders leave color and
    // depth unchanged for these fully faded finder HUD quads.
    if (plyr_wrk.mode == PMODE_FINDER && shader == SPRITE_SHADER &&
        MikuPan_GetShaderOverride() < 0 && (!depth_enabled || !depth_write) &&
        (blend_mode == MIKUPAN_GPU_BLEND_NORMAL || blend_mode == MIKUPAN_GPU_BLEND_ADDITIVE) &&
        buffer[7] == 0.0f && buffer[19] == 0.0f &&
        buffer[31] == 0.0f && buffer[43] == 0.0f)
    {
        return;
    }
#endif

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);

    if (MikuPan_IsLate2DOverlayQueueActive()
        && shader == SPRITE_SHADER
        && nearest_sampler == 0
        && g_screen_grain_texture == 0)
    {
        if (!MikuPan_QueueLate2DTexturedOverlay(tex, buffer, depth_enabled,
                                                depth_write, depth_func, blend_mode))
        {
            info_log("Late 2D textured overlay queue overflow");
        }
        return;
    }

    MikuPan_VitaSectionTimer vita_sect_spr2d(MIKUPAN_VITA_SECT_SPR2D);

    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_SetCurrentShaderProgram(shader);
    MikuPan_PipelineInfo* pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    if (g_screen_grain_texture != 0)
    {
        MikuPan_ActiveTextureCached(GL_TEXTURE0);
        MikuPan_BindTexture2DCached(g_screen_grain_texture);
    }
    else
    {
        MikuPan_SetTexture(tex);
    }

    const int soft = MikuPan_IsScreenDitherSoft(tex);
#ifdef MIKUPAN_USE_GXM_BACKEND
    // Only the soft branch samples by texel size. This is the only writer
    // that enables it, and every such draw resets the flag below.
    if (soft || MikuPan_GetShaderOverride() >= 0)
#endif
    {
        const float texture_width =
            (tex != NULL && tex->TW >= 0 && tex->TW < 31) ?
                (float) (1u << tex->TW) : 1.0f;
        const float texture_height =
            (tex != NULL && tex->TH >= 0 && tex->TH < 31) ?
                (float) (1u << tex->TH) : 1.0f;
        MikuPan_SetUniform2fToCurrentShader(texture_width,
                                            texture_height,
                                            "uTextureSize");
        MikuPan_SetUniform1iToCurrentShader(soft, "uDitherSoftMode");
    }

    if (depth_enabled)
    {
        MikuPan_CopyAndNormalizeSpriteDepth(upload_buffer, buffer);
        MikuPan_SetRenderState2DDepth();
        MikuPan_GPUSetDepthWrite(depth_write);
        MikuPan_GPUSetDepthFunc(depth_func);
    }
    else
    {
        MikuPan_SetRenderState2D();
    }

    MikuPan_GPUSetBlendMode(1, blend_mode);
    // Caller passes a 4-vert quad worth of data (UV4_COLOUR4_POSITION4 layout).
    MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id,
                             (GLsizeiptr)sizeof(float[4][12]),
                             depth_enabled ? &upload_buffer[0][0] : buffer);

    MikuPan_GPUSetSamplerNearestOverride(nearest_sampler);
    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_TimedDrawArrays(MikuPan_GetRenderMode(), 0, 4);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, 4, 12, 8);
    MikuPan_GPUSetSamplerNearestOverride(0);
    if (soft)
        MikuPan_SetUniform1iToCurrentShader(0, "uDitherSoftMode");

    if (shader != SPRITE_SHADER || blend_mode != MIKUPAN_GPU_BLEND_NORMAL)
    {
        MikuPan_GPUSetBlendMode(1, MIKUPAN_GPU_BLEND_NORMAL);
        MikuPan_SetCurrentShaderProgram(SPRITE_SHADER);
    }
}

void MikuPan_RenderSprite2D(sceGsTex0 *tex, float *buffer)
{
    MikuPan_RenderSprite2DInternal(tex, buffer, 0, 0, GL_LEQUAL,
                                   SPRITE_SHADER,
                                   MIKUPAN_GPU_BLEND_NORMAL, 0);
}

void MikuPan_RenderSprite2DDepth(sceGsTex0 *tex, float *buffer)
{
    MikuPan_RenderSprite2DInternal(tex, buffer, 1, 1, GL_LEQUAL,
                                   SPRITE_SHADER,
                                   MIKUPAN_GPU_BLEND_NORMAL, 0);
}

void MikuPan_RenderSprite2DDepthState(sceGsTex0 *tex, float *buffer,
                                      int depth_test, int depth_write,
                                      unsigned int depth_func)
{
    MikuPan_RenderSprite2DInternal(tex, buffer, depth_test, depth_write,
                                   depth_func, SPRITE_SHADER,
                                   MIKUPAN_GPU_BLEND_NORMAL, 0);
}

void MikuPan_RenderSprite2DDepthStateFiltered(sceGsTex0 *tex, float *buffer,
                                             int depth_test, int depth_write,
                                             unsigned int depth_func,
                                             int nearest_sampler)
{
    MikuPan_RenderSprite2DInternal(tex, buffer, depth_test, depth_write,
                                   depth_func, SPRITE_SHADER,
                                   MIKUPAN_GPU_BLEND_NORMAL,
                                   nearest_sampler);
}

void MikuPan_RenderSpriteTextureId2DDepthStateFiltered(
    unsigned int texture_id, int texture_width, int texture_height,
    float *buffer, int depth_test, int depth_write, unsigned int depth_func,
    int nearest_sampler)
{
    float upload_buffer[4][12];

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);

    if (texture_id == 0 || texture_width <= 0 || texture_height <= 0 ||
        buffer == NULL)
    {
        return;
    }

#ifdef __vita__
    // Match the fully transparent finder sprites on the TEX0 path, while
    // retaining the game's packet and all fade counter updates.
    if (plyr_wrk.mode == PMODE_FINDER && MikuPan_GetShaderOverride() < 0 &&
        (!depth_test || !depth_write) &&
        buffer[7] == 0.0f && buffer[19] == 0.0f &&
        buffer[31] == 0.0f && buffer[43] == 0.0f)
        return;
#endif

    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_SetCurrentShaderProgram(SPRITE_SHADER);
    MikuPan_PipelineInfo* pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_ActiveTextureCached(GL_TEXTURE0);
    MikuPan_BindTexture2DCached(texture_id);
    MikuPan_SetUniform1iToCurrentShader(0, "uTexture");
    MikuPan_SetUniform2fToCurrentShader((float)texture_width,
                                        (float)texture_height,
                                        "uTextureSize");
    MikuPan_SetUniform1iToCurrentShader(0, "uDitherSoftMode");

    if (depth_test)
    {
        MikuPan_CopyAndNormalizeSpriteDepth(upload_buffer, buffer);
        MikuPan_SetRenderState2DDepth();
        MikuPan_GPUSetDepthWrite(depth_write);
        MikuPan_GPUSetDepthFunc(depth_func);
    }
    else
    {
        MikuPan_SetRenderState2D();
    }

    MikuPan_GPUSetBlendMode(1, MIKUPAN_GPU_BLEND_NORMAL);
    MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id,
                             (GLsizeiptr)sizeof(float[4][12]),
                             depth_test ? &upload_buffer[0][0] : buffer);

    MikuPan_GPUSetSamplerNearestOverride(nearest_sampler);
    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_TimedDrawArrays(MikuPan_GetRenderMode(), 0, 4);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, 4, 12, 8);
    MikuPan_GPUSetSamplerNearestOverride(0);
    MikuPan_SetUniform1iToCurrentShader(0, "uDitherSoftMode");
}

static void MikuPan_RenderSprite2DGSAlphaInternal(
    sceGsTex0 *tex, float *buffer, int depth_test, int depth_write,
    unsigned int depth_func, int nearest_sampler, u_long gs_alpha)
{
    switch (gs_alpha & 0xff)
    {
        case 0x64: /* (Cs - Cd) * FIX / 128 + Cd */
            MikuPan_RenderSprite2DInternal(
                tex, buffer, depth_test, depth_write, depth_func, SPRITE_SHADER,
                MikuPan_GPUBlendModeFromGSAlpha(gs_alpha), nearest_sampler);
            break;
        case MIKUPAN_GS_ALPHA_DST_MINUS_SRC:
            /*
             * GS ALPHA 0x41:
             *   (Cd - Cs) * As + Cd
             * = Cd + Cd * As - Cs * As
             *
             * Pass 1: Cd + Cd * As
             * Pass 2: Cd - Cs * As
             */
            {
                int boost_shader = SPRITE_ALPHA_AS_RGB_SHADER;
#ifdef __vita__
                if (plyr_wrk.mode == PMODE_FINDER && (!depth_test || !depth_write) &&
                    MikuPan_GetShaderOverride() < 0 &&
                    MikuPan_IsScreenDitherTexture(tex))
                {
                    boost_shader = FINDER_DITHER_BOOST_SHADER;
                }
#endif
                MikuPan_RenderSprite2DInternal(
                    tex, buffer, depth_test, depth_write, depth_func,
                    boost_shader, MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD,
                    nearest_sampler);
            }
            MikuPan_RenderSprite2DInternal(
                tex, buffer, depth_test, depth_write, depth_func, SPRITE_SHADER,
                MIKUPAN_GPU_BLEND_SUBTRACTIVE, nearest_sampler);
            break;

        case MIKUPAN_GS_ALPHA_SUBTRACTIVE:
            /* Cd - Cs * As */
            MikuPan_RenderSprite2DInternal(
                tex, buffer, depth_test, depth_write, depth_func, SPRITE_SHADER,
                MIKUPAN_GPU_BLEND_SUBTRACTIVE, nearest_sampler);
            break;

        case MIKUPAN_GS_ALPHA_SRC_MINUS_DST_ALPHA:
            /* Cs * As - Cd * As = (Cs - Cd) * As */
            MikuPan_RenderSprite2DInternal(
                tex, buffer, depth_test, depth_write, depth_func, SPRITE_SHADER,
                MIKUPAN_GPU_BLEND_SRC_MINUS_DST_ALPHA, nearest_sampler);
            break;

        case MIKUPAN_GS_ALPHA_ADDITIVE:
            /* Cs * As + Cd */
            MikuPan_RenderSprite2DInternal(
                tex, buffer, depth_test, depth_write, depth_func, SPRITE_SHADER,
                MIKUPAN_GPU_BLEND_ADDITIVE, nearest_sampler);
            break;

        case MIKUPAN_GS_ALPHA_DST_BOOST:
            /* Cd * As + Cd */
            MikuPan_RenderSprite2DInternal(
                tex, buffer, depth_test, depth_write, depth_func,
                SPRITE_ALPHA_AS_RGB_SHADER, MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD,
                nearest_sampler);
            break;

        case MIKUPAN_GS_ALPHA_NORMAL:
        default:
            MikuPan_RenderSprite2DInternal(
                tex, buffer, depth_test, depth_write, depth_func, SPRITE_SHADER,
                MIKUPAN_GPU_BLEND_NORMAL, nearest_sampler);
            break;
    }
}

void MikuPan_RenderSprite2DGSAlpha(sceGsTex0 *tex, float *buffer,
                                   u_long gs_alpha)
{
    MikuPan_RenderSprite2DGSAlphaInternal(tex, buffer, 0, 0, GL_LEQUAL, 0,
                                          gs_alpha);
}

void MikuPan_RenderSprite2DFilteredGSAlpha(sceGsTex0 *tex, float *buffer,
                                           int nearest_sampler,
                                           u_long gs_alpha)
{
    MikuPan_RenderSprite2DGSAlphaInternal(tex, buffer, 0, 0, GL_LEQUAL,
                                          nearest_sampler, gs_alpha);
}

void MikuPan_RenderScreenGrain(sceGsTex0 *tex, unsigned int texture_id,
                               float *buffer, int nearest_sampler,
                               u_long gs_alpha)
{
    g_screen_grain_texture = texture_id;
    MikuPan_RenderSprite2DGSAlphaInternal(tex, buffer, 0, 0, GL_LEQUAL,
                                          nearest_sampler, gs_alpha);
    g_screen_grain_texture = 0;
}

void MikuPan_RenderSprite2DDepthStateFilteredGSAlpha(
    sceGsTex0 *tex, float *buffer, int depth_test, int depth_write,
    unsigned int depth_func, int nearest_sampler, u_long gs_alpha)
{
    MikuPan_RenderSprite2DGSAlphaInternal(tex, buffer, depth_test, depth_write,
                                          depth_func, nearest_sampler,
                                          gs_alpha);
}

static float MikuPan_NormalizeSpriteDepthValue(float z)
{
    if (z >= -1.0f && z <= 1.0f)
    {
        return z;
    }

    return MikuPan_ConvertGsDepthToNDC(z);
}

static void MikuPan_CopyAndNormalizeSpriteDepth(float dst[4][12], const float *src)
{
    int i;
    int j;

    for (i = 0; i < 4; i++)
    {
        for (j = 0; j < 12; j++)
        {
            dst[i][j] = src[i * 12 + j];
        }

        dst[i][10] = MikuPan_NormalizeSpriteDepthValue(dst[i][10]);
    }
}

static void MikuPan_NormalizeTexturedTriangleDepths(float *buffer, int vertex_count)
{
    int i;

    for (i = 0; i < vertex_count; i++)
    {
        float *vertex = buffer + i * 12;
        vertex[10] = MikuPan_NormalizeSpriteDepthValue(vertex[10]);
    }
}

static void MikuPan_NormalizeUntexturedTriangleDepths(float *buffer, int vertex_count)
{
    int i;

    for (i = 0; i < vertex_count; i++)
    {
        float *vertex = buffer + i * 8;
        vertex[6] = MikuPan_NormalizeSpriteDepthValue(vertex[6]);
    }
}

static void MikuPan_RenderUntexturedSpriteInternal(float *buffer,
                                                   int depth_enabled,
                                                   int depth_write,
                                                   unsigned int depth_func)
{
    float upload_buffer[4][8];

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);

    if (MikuPan_IsLate2DOverlayQueueActive())
    {
        if (!MikuPan_QueueLate2DUntexturedOverlay(buffer, depth_enabled,
                                                  depth_write, depth_func))
        {
            info_log("Late 2D untextured overlay queue overflow");
        }
        return;
    }

    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_SetCurrentShaderProgram(UNTEXTURED_COLOURED_SPRITE_SHADER);
    MikuPan_PipelineInfo* pipeline = MikuPan_GetPipelineInfo(COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);

    if (depth_enabled)
    {
        memcpy(upload_buffer, buffer, sizeof(upload_buffer));
        MikuPan_NormalizeUntexturedTriangleDepths(&upload_buffer[0][0], 4);
        MikuPan_SetRenderState2DDepth();
        MikuPan_GPUSetDepthWrite(depth_write);
        MikuPan_GPUSetDepthFunc(depth_func);
    }
    else
    {
        MikuPan_SetRenderState2D();
    }

    // Caller passes a 4-vert quad worth of data (COLOUR4_POSITION4 layout: 8 floats / vert).
    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER, pipeline->buffers[0].id,
        (GLsizeiptr)sizeof(float[4][8]),
        depth_enabled ? &upload_buffer[0][0] : buffer);

    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
#ifdef __vita__
    if (g_review_rectangle_pending)
        CheckPhotoReviewRectangle(depth_enabled ? &upload_buffer[0][0] : buffer);
#endif
    MikuPan_TimedDrawArrays(MikuPan_GetRenderMode(), 0, 4);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, 4, 8, 4);
}

void MikuPan_RenderUntexturedSprite(float *buffer)
{
    MikuPan_RenderUntexturedSpriteInternal(buffer, 0, 0, GL_LEQUAL);
}

void MikuPan_RenderUntexturedSpriteDepth(float *buffer)
{
    MikuPan_RenderUntexturedSpriteInternal(buffer, 1, 1, GL_LEQUAL);
}

void MikuPan_RenderUntexturedSpriteDepthState(float *buffer, int depth_test,
                                              int depth_write,
                                              unsigned int depth_func)
{
    MikuPan_RenderUntexturedSpriteInternal(buffer, depth_test, depth_write,
                                           depth_func);
}

static void MikuPan_RenderSprite3DInternal(sceGsTex0* tex, float* buffer,
                                             MikuPan_GPUBlendMode blend_mode)
{
#ifdef __vita__
    if (mikupan_hidden_game_tick)
        return;
#endif
    float upload_buffer[4][12];

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_SetCurrentShaderProgram(SPRITE_SHADER);
    MikuPan_PipelineInfo* pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);

    MikuPan_CopyAndNormalizeSpriteDepth(upload_buffer, buffer);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_SetTexture(tex);

    MikuPan_SetRenderStateSprite3D();
    MikuPan_GPUSetDepthWrite(0);
    MikuPan_GPUSetDepthFunc(GL_LEQUAL);
    MikuPan_GPUSetBlendMode(1, blend_mode);

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER, pipeline->buffers[0].id,
        (GLsizeiptr)sizeof(upload_buffer), upload_buffer);

    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_TimedDrawArrays(MikuPan_GetRenderMode(), 0, 4);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, &upload_buffer[0][0], 4, 12, 8);
    MikuPan_GPUSetBlendMode(1, MIKUPAN_GPU_BLEND_NORMAL);
    MikuPan_GPUSetDepthWrite(1);
    MikuPan_ResetRenderStateCache();
}

void MikuPan_RenderSprite3D(sceGsTex0* tex, float* buffer)
{
    MikuPan_RenderSprite3DInternal(tex, buffer, MIKUPAN_GPU_BLEND_NORMAL);
}

void MikuPan_RenderSprite3DWithState(sceGsTex0* tex, float* buffer,
                                     MikuPan_GPUBlendMode blend_mode)
{
    MikuPan_RenderSprite3DInternal(tex, buffer, blend_mode);
}

void MikuPan_RenderSprite3DWithStateGSAlpha(sceGsTex0* tex, float* buffer,
                                            u_long gs_alpha)
{
    MikuPan_RenderSprite3DWithState(
        tex, buffer, MikuPan_GPUBlendModeFromGSAlpha(gs_alpha));
}


static float *ExpandScreenCopy(const float *buffer, const uint16_t *indices, int count);

static void RenderTexturedTriangles3D(sceGsTex0 *tex, float *buffer, int vertex_count,
                                      const uint16_t *indices, int index_count, bool homogeneous_clip_space)
{
    if (vertex_count <= 0)
    {
        return;
    }

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_SetCurrentShaderProgram(SPRITE_SHADER);
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_SetTexture(tex);
#ifdef __vita__
    if (indices && (!pipeline->ibo ||
        !MikuPan_GPUPrepareIndexedStream(vertex_count * sizeof(float[12]), index_count * sizeof(uint16_t))))
    {
        buffer = ExpandScreenCopy(buffer, indices, index_count);
        if (!buffer) return;
        vertex_count = index_count;
        indices = NULL;
    }
#else
    (void)indices;
    (void)index_count;
#endif
    MikuPan_SetRenderStateSprite3D();
    MikuPan_GPUSetDepthWrite(0);
    MikuPan_GPUSetDepthFunc(GL_LEQUAL);
    if (!homogeneous_clip_space)
        MikuPan_NormalizeTexturedTriangleDepths(buffer, vertex_count);

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(vertex_count * 12 * (int)sizeof(float)),
        buffer);

#ifdef __vita__
    if (indices)
        MikuPan_StreamUploadFull(GL_ELEMENT_ARRAY_BUFFER, pipeline->ibo,
                                 (GLsizeiptr)(index_count * sizeof(uint16_t)), indices);
#endif
    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
#ifdef __vita__
    if (indices)
        MikuPan_TimedDrawElements(GL_TRIANGLES, index_count, GL_UNSIGNED_SHORT, (void *)0);
    else
#endif
        MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, vertex_count);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, vertex_count, 12, 8);
    MikuPan_PerfDrawCall();
    MikuPan_GPUSetDepthWrite(1);
    MikuPan_ResetRenderStateCache();
}

void MikuPan_RenderTexturedTriangles3D(sceGsTex0 *tex, float *buffer, int vertex_count,
                                      bool homogeneous_clip_space)
{
    RenderTexturedTriangles3D(tex, buffer, vertex_count, NULL, 0, homogeneous_clip_space);
}

#ifdef __vita__
void MikuPan_RenderWaterGrid(sceGsTex0 *tex, float *buffer, int vertex_count,
                             const uint16_t *indices, int index_count, bool homogeneous_clip_space)
{
    if (!indices || index_count <= 0 || index_count > MIKUPAN_SCREEN_COPY_INDEXED_MAX_INDICES)
        return;
    RenderTexturedTriangles3D(tex, buffer, vertex_count, indices, index_count, homogeneous_clip_space);
}
#endif

static GLenum MikuPan_GetDepthFuncForMode(int depth_mode)
{
    switch (depth_mode)
    {
    case MIKUPAN_DEPTH_ALWAYS:
        return GL_ALWAYS;
    case MIKUPAN_DEPTH_GEQUAL:
        return GL_GEQUAL;
    case MIKUPAN_DEPTH_LEQUAL:
    default:
        return GL_LEQUAL;
    }
}

static void MikuPan_ApplyParticleTriangleState(int depth_mode, MikuPan_GPUBlendMode blend_mode)
{
    MikuPan_SetRenderStateSprite3D();
    MikuPan_GPUSetDepthWrite(0);
    MikuPan_GPUSetDepthFunc(MikuPan_GetDepthFuncForMode(depth_mode));
    MikuPan_GPUSetBlendMode(1, blend_mode);
}

#ifdef __vita__
extern "C" int MikuPan_VitaGpuIsSceneTargetActive(void);
extern "C" void MikuPan_VitaGpuDrawSolidTriangles(const float *rgba, int count);
#endif

/*
 * GS ALPHA 0x64 ((Cs - Cd) * FIX + Cd) arrives as MIKUPAN_GPU_BLEND_FIXED_ALPHA.
 * The desktop backend blends it with a constant colour, so the fixed factor
 * applies whatever alpha the shader writes. The GXM backend has no constant
 * blend colour: its sprite shaders substitute uFixedAlpha for the output
 * alpha, but heat_haze_f and finder_blur_f have no such uniform and write the
 * vertex alpha. Every fixed-alpha screen-copy draw therefore landed at full
 * vertex alpha on Vita (SubBlur's 57/128 blend replaced the frame outright).
 *
 * Those shaders write saturate(vertex alpha) as the output alpha, so putting
 * the fixed factor in the vertex alpha and blending SRC_ALPHA /
 * ONE_MINUS_SRC_ALPHA gives the desktop result. Vertices the shader would
 * discard (alpha <= 0.004) stay at zero. The deform resolve mode writes 1.0
 * and is only ever drawn with NORMAL blending.
 */
static MikuPan_GPUBlendMode MikuPan_ScreenCopyBlendForHeatHaze(float *buffer,
                                                               int vertex_count,
                                                               MikuPan_GPUBlendMode blend_mode)
{
#ifdef __vita__
    if ((((unsigned int)blend_mode) & 0xFFu) == MIKUPAN_GPU_BLEND_FIXED_ALPHA &&
        buffer != NULL)
    {
        const float fixed_alpha =
            (float)((((unsigned int)blend_mode) >> 8) & 0xFFu) / 128.0f;
        int i;

        for (i = 0; i < vertex_count; i++)
        {
            float *vertex = buffer + i * 12;
            vertex[7] = vertex[7] > 0.004f ? fixed_alpha : 0.0f;
        }

        return MIKUPAN_GPU_BLEND_NORMAL;
    }
#else
    (void)buffer;
    (void)vertex_count;
#endif
    return blend_mode;
}

static void MikuPan_ApplyHeatHazeTriangleState(int depth_mode, MikuPan_GPUBlendMode blend_mode)
{
    MikuPan_SetRenderStateSprite3D();
    MikuPan_GPUSetDepthWrite(0);
    MikuPan_GPUSetDepthFunc(MikuPan_GetDepthFuncForMode(depth_mode));
    MikuPan_GPUSetBlendMode(1, blend_mode);
}

static void MikuPan_RestoreParticleTriangleState(void)
{
    MikuPan_GPUSetBlendMode(1, MIKUPAN_GPU_BLEND_NORMAL);
    MikuPan_GPUSetDepthFunc(GL_LEQUAL);
    MikuPan_GPUSetDepthWrite(1);
    MikuPan_ResetRenderStateCache();
}

static int MikuPan_EnsureScreenCopyTexture(int width, int height)
{
    if (width <= 0 || height <= 0)
    {
        return 0;
    }

    if (g_screen_copy_texture != 0 &&
        g_screen_copy_alloc_w == width &&
        g_screen_copy_alloc_h == height)
    {
        return 1;
    }

    if (g_screen_copy_texture != 0)
    {
        MikuPan_GPUReleaseTexture(g_screen_copy_texture);
        g_screen_copy_texture = 0;
#ifdef __vita__
        g_black_copy_serial = 0;
#endif
        MikuPan_ResetGLBindCache();
    }

    g_screen_copy_alloc_w = 0;
    g_screen_copy_alloc_h = 0;

    g_screen_copy_texture = MikuPan_GPUCreateRenderTextureRGBA8(width, height);
    if (g_screen_copy_texture == 0)
    {
        MikuPan_ResetGLBindCache();
        return 0;
    }

    g_screen_copy_alloc_w = width;
    g_screen_copy_alloc_h = height;
    return 1;
}

#ifdef MIKUPAN_USE_GXM_BACKEND
void MikuPan_VitaPrepareScreenCopyTarget(int width, int height)
{
    if (MikuPan_EnsureScreenCopyTexture(width, height))
        MikuPan_VitaGpuPrepareRenderTarget(g_screen_copy_texture);
}
#endif

static int MikuPan_IsPs2MainFramebufferAddress(int addr)
{
    return addr == 0 || addr == (224 * (640 / 64));
}

static int MikuPan_IsPs2DisplayedFramebufferAddress(int addr)
{
    return MikuPan_IsPs2MainFramebufferAddress(addr) &&
           addr == (int)((sys_wrk.count & 1) * (224 * (640 / 64)));
}

static int MikuPan_IsPs2NamedFeedbackCopyAddress(int addr)
{
    return addr == 0x1a40;
}

static unsigned int MikuPan_GetScreenCopySourceTexture(sceGsTex0 *tex, bool use_feedback = false)
{
    if (tex != NULL &&
        (use_feedback || MikuPan_IsPs2DisplayedFramebufferAddress(tex->TBP0)))
    {
        unsigned int feedback = MikuPan_GetSceneFeedbackTextureId(0);
        if (feedback != 0)
        {
            return feedback;
        }
    }

    /* 0x1A40 is the old PS2 scratch framebuffer address, but in MikuPan it
     * is just a named live screen copy used by haze/menu/loading paths.
     * DO NOT assume every 0x1A40 texture is feedback history.
     *
     * Effects can explicitly request feedback. */
    return render_back_msaa.texture.id;
}

#ifdef __vita__
extern "C" unsigned int MikuPan_VitaGpuTextureWriteSerial(unsigned int texture_id);
extern "C" int MikuPan_VitaGpuCopyIsCurrent(unsigned int src, unsigned int dst);
extern "C" void MikuPan_VitaGpuNoteScreenCopyReused(void);
extern "C" void MikuPan_VitaGpuNoteScreenCopyPhaseReused(void);
extern "C" void MikuPan_VitaGpuSetCopyReason(int reason);
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
extern "C" int MikuPan_VitaGpuTryGridCopy(unsigned int src, unsigned int dst, int width, int height,
                                          const float (*boxes)[4], int count,
                                          unsigned mode=0, unsigned indices=0);
extern "C" void MikuPan_VitaGridAbort(bool failed);
extern "C" void MikuPan_VitaGpuNoteGridWrite(unsigned int vao, int vertices, int indices, const float box[4]);
#endif
extern "C" void MikuPan_VitaGpuSceneNdcBoxToUv(const float ndc[4], float out[4]);
extern "C" unsigned int MikuPan_VitaGpuPrefilterFinderBlur(unsigned int src_id);

/*
 * Each screen-copy draw used to take its own copy of the live scene. On GXM a
 * copy ends the scene pass, runs a copy scene, then reopens the scene and
 * reloads its colour and depth: four effects in a frame cost eight scenes.
 *
 * The copy already taken can serve a later draw exactly when the scene pixels
 * that draw samples have not changed since. That holds when every scene write
 * since the copy was a tracked draw (checked with the scene texture's write
 * serial: an untracked mesh, particle, clear or any other draw breaks the
 * chain) and none of the tracked draws' screen boxes overlaps the new draw's
 * sample footprint. Anything else takes a fresh copy, so the exact-reuse path
 * matches one copy per draw pixel for pixel. Opted-in IG31 phase consumers
 * (ghost aura and finder blur) may additionally share one snapshot taken
 * inside the phase.
 *
 * The tracked draws keep up to MIKUPAN_SCREEN_COPY_DIRTY_BOXES separate
 * boxes, and the footprint is tested one triangle at a time, so two
 * disjoint deform grids or particle clusters can share one copy even when
 * their bounding boxes overlap.
 *
 * Boxes are [x0, y0, x1, y1] in [0, 1] scene target coordinates, y down,
 * which are also the copy's texture coordinates (the copy is 1:1).
 */
#define MIKUPAN_SCREEN_COPY_DIRTY_BOXES 8

typedef struct MikuPan_ScreenCopyReuse
{
    int valid;
    unsigned int src;
    unsigned int dst;
    int w;
    int h;
    unsigned int src_serial;    /* scene serial after the copy or the last tracked draw */
    unsigned int dst_serial;
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
    bool partial;               /* logical copy only, complete before any reuse */
#endif
    int dirty_count;            /* tracked draws since the copy */
    float dirty_box[MIKUPAN_SCREEN_COPY_DIRTY_BOXES][4];
} MikuPan_ScreenCopyReuse;

static MikuPan_ScreenCopyReuse g_screen_copy_reuse;

/* The screen-copy phase snapshot (see MikuPan_ScreenCopyPhaseBegin): the
 * copy the last AURA/FINDER draw of the phase sampled, and the copy
 * texture's write serial at that point. */
typedef struct MikuPan_ScreenCopyPhase
{
    int active;
    int valid;
    int active_ig2;
    int aura_bridge_valid;
    unsigned int aura_bridge_serial;
    float aura_bridge_alpha_scale = 1.0f;
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
    bool final_aura;
#endif
    unsigned int src;
    unsigned int dst;
    int w;
    int h;
    unsigned int dst_serial;
    unsigned int src_serial;
    unsigned int draw_src_serial;
    const float *draw_buffer;
    int draw_vertex_count;
    int draw_pending;
} MikuPan_ScreenCopyPhase;

static MikuPan_ScreenCopyPhase g_screen_copy_phase;

extern "C" unsigned int MikuPan_VitaGpuFreshBlackSceneSerial(void);
extern "C" int MikuPan_VitaGpuBlackReviewDraw(unsigned int serial, int blend, int mode);

/* DispPhotoFrame1 starts with an opaque black depth-writing rectangle.
 * Its only immediate draw advances the scene serial once. The live 0x2d00
 * quad that follows maps black to black (heat_haze mode 0, NORMAL, no depth
 * writes). Keep the rectangle and reuse only a successful full-size blit. */
enum PhotoReviewStep { PHOTO_OFF, PHOTO_BASE, PHOTO_DRAW_BASE, PHOTO_BLUR,
                       PHOTO_DRAW_BLUR, PHOTO_CONTRAST, PHOTO_DRAW_CONTRAST };
static PhotoReviewStep g_review_step;
static unsigned int g_review_scene_serial;
static unsigned int g_review_black_serial;
static unsigned int g_black_copy_texture;

static bool PhotoReviewCanSampleScene()
{
    return !mikupan_hidden_game_tick && !MikuPan_IsLate2DOverlayQueueActive() &&
        !g_textured_sprite_batch.active && !g_screen_copy_phase.active &&
        render_back_msaa.texture.id &&
        render_back_msaa.texture.id == MikuPan_GPUGetSceneTextureId();
}

int MikuPan_CanReuseBlackPhotoBackground(void)
{
    return PhotoReviewCanSampleScene() && !MikuPan_IsSceneFeedbackTextureValid(0) &&
        MikuPan_GetShaderOverride() < 0 && MikuPan_VitaGpuFreshBlackSceneSerial() &&
        MikuPan_GPUUniforms()->uParams1[1] == 0.0f;
}

void MikuPan_BeginPhotoReviewBackground(void)
{
    g_review_step = PHOTO_OFF;
#ifndef MIKUPAN_VITA_PHOTO_COPY_REFERENCE
    g_review_rectangle_pending = PhotoReviewCanSampleScene();
#endif
}

static void CheckPhotoReviewRectangle(const float *buffer)
{
    g_review_rectangle_pending = false;
    if (!MikuPan_VitaGpuMatchesSpriteUpload(COLOUR4_POSITION4, buffer, sizeof(float[4][8])))
        return;
    for (int i = 0; i < 4; ++i, buffer += 8)
        if (buffer[0] != 0.0f || buffer[1] != 0.0f || buffer[2] != 0.0f || buffer[3] != 1.0f)
            return;

    const unsigned int clear = MikuPan_VitaGpuFreshBlackSceneSerial();
    if (clear != 0 && clear + 1u != 0)
    {
        g_review_scene_serial = clear + 1u;
        g_review_step = PHOTO_BASE;
    }
}

static bool PhotoReviewDrawMatches(const float *vertices, int count)
{
    return count == 6 && MikuPan_GetShaderOverride() < 0 &&
           MikuPan_GPUGetCurrentShader() == HEAT_HAZE_SHADER &&
           g_black_copy_texture && g_black_copy_serial &&
           MikuPan_GPUGetBoundTexture0() == g_black_copy_texture &&
           MikuPan_VitaGpuTextureWriteSerial(g_black_copy_texture) == g_black_copy_serial &&
           MikuPan_VitaGpuMatchesSpriteUpload(UV4_COLOUR4_POSITION4, vertices, sizeof(float[6][12]));
}

// The validated live page is opaque black. Sampling it, optionally
// multiplying by a finite colour, still produces RGB zero. On this scene
// the blend alpha is a + 1 * (1 - a) and the depth write is disabled.
// Keep all sprite setup, packet side effects, and the original depth mask.
static bool SkipBlackReviewDraw(const float *buffer, int count,
                                MikuPan_GPUBlendMode blend, int mode)
{
    const bool base = g_review_step == PHOTO_DRAW_BASE;
    const bool blur = g_review_step == PHOTO_DRAW_BLUR;
    const bool contrast = g_review_step == PHOTO_DRAW_CONTRAST;
    if (!base && !blur && !contrast)
        return false;
    const unsigned int low = (unsigned int)blend & 255u;
    if ((base && (mode != 0 || low != MIKUPAN_GPU_BLEND_NORMAL)) ||
        (blur && (mode != 4 || low != MIKUPAN_GPU_BLEND_FIXED_ALPHA)) ||
        (contrast && (mode != 4 || low != MIKUPAN_GPU_BLEND_ADDITIVE)) ||
        !PhotoReviewDrawMatches(buffer, count) ||
        !MikuPan_VitaGpuBlackReviewDraw(g_review_scene_serial,
            contrast ? MIKUPAN_GPU_BLEND_ADDITIVE : MIKUPAN_GPU_BLEND_NORMAL, mode))
        return false;

    const float alpha = (float)(((unsigned int)blend >> 8) & 255u) / 128.0f;
    for (int i = 0; i < count; ++i)
    {
        const float *rgba = buffer + 12 * i + 4;
        if (!(rgba[3] >= 0.0f && rgba[3] <= 1.0f) ||
            (base && rgba[3] != 1.0f) || (blur && rgba[3] != alpha))
            return false;
        for (int c = 0; c < 3; ++c)
            if (contrast ? !(rgba[c] >= 0.0f && rgba[c] <= 2.0f)
                         : rgba[c] != (base ? 1.0f : 0.9375f))
                return false;
    }
    g_review_step = base ? PHOTO_BLUR : blur ? PHOTO_CONTRAST : PHOTO_OFF;
    g_screen_copy_reuse.valid = 0;
    g_screen_copy_phase.valid = 0;
    g_screen_copy_phase.aura_bridge_valid = 0;
    g_screen_copy_phase.aura_bridge_serial = 0;
    g_screen_copy_phase.aura_bridge_alpha_scale = 1.0f;
    MikuPan_RestoreParticleTriangleState();
    return true;
}

void MikuPan_EndPhotoReviewBackground(void)
{
    // At PHOTO_BLUR the only operations have been the black rectangle
    // and its live copy. The first blur ends this reuse window.
    g_review_black_serial = g_review_step == PHOTO_BLUR ? g_review_scene_serial : 0;
    g_review_rectangle_pending = false;
    g_review_step = PHOTO_OFF;
}

unsigned int MikuPan_PhotoReviewBlackSerial()
{
    return g_review_black_serial;
}

static bool PhotoReviewBlackSource(const sceGsTex0 *tex, int vertex_count,
                                   const uint16_t *indices, MikuPan_ScreenCopySample sample,
                                   MikuPan_ScreenCopyReason reason, unsigned int source)
{
    if (reason != MIKUPAN_SCREEN_COPY_REASON_OTHER ||
        indices || vertex_count != 6 || g_screen_copy_phase.active ||
        MikuPan_GetShaderOverride() >= 0 ||
        !g_review_scene_serial || MikuPan_VitaGpuTextureWriteSerial(source) != g_review_scene_serial)
        return false;
    if (g_review_step == PHOTO_BASE)
        return sample == MIKUPAN_SCREEN_COPY_SAMPLE_MAPPED_UV && tex->TBP0 == 0x2d00;
    return (g_review_step == PHOTO_BLUR || g_review_step == PHOTO_CONTRAST) &&
           sample == MIKUPAN_SCREEN_COPY_SAMPLE_DST &&
           MikuPan_IsPs2MainFramebufferAddress(tex->TBP0);
}

/* fminf/fmaxf are libm calls on ARMv7 VFP without -ffast-math; these
 * compile to a compare and a conditional move. They match fminf/fmaxf
 * whenever b is not NaN: a NaN a fails the compare and b comes back, as the
 * libm call returns the non-NaN operand. Every call site passes the value
 * that can be NaN as a and a finite bound or running box edge as b. */
static inline float MikuPan_FastMinF(float a, float b)
{
    return (a < b) ? a : b;
}

static inline float MikuPan_FastMaxF(float a, float b)
{
    return (a > b) ? a : b;
}

static void MikuPan_ScreenCopyBoxSetAll(float box[4])
{
    box[0] = 0.0f;
    box[1] = 0.0f;
    box[2] = 1.0f;
    box[3] = 1.0f;
}

static void MikuPan_ScreenCopyBoxUnion(float box[4], const float add[4])
{
    box[0] = MikuPan_FastMinF(add[0], box[0]);
    box[1] = MikuPan_FastMinF(add[1], box[1]);
    box[2] = MikuPan_FastMaxF(add[2], box[2]);
    box[3] = MikuPan_FastMaxF(add[3], box[3]);
}

static int MikuPan_ScreenCopyBoxesOverlap(const float a[4], const float b[4])
{
    return a[0] < b[2] && b[0] < a[2] && a[1] < b[3] && b[1] < a[3];
}

#if defined(MIKUPAN_COPY_BOUNDS_NEON)
// Reversible signed order key for binary32. Leave positive bits alone and
// reverse the magnitudes of negative values. Integer min/max retains NaNs
// at either extreme, where we can decline the fast path.
static inline int32x4_t MikuPan_CopyBoxOrder(int32x4_t bits)
{
    const int32x4_t negative = vshrq_n_s32(bits, 31);
    return veorq_s32(bits, vandq_s32(negative, vdupq_n_s32(INT32_MAX)));
}

// Parts grids and auras have hundreds of screen-space vertices with w=1.
// Get x/y (or raw u/v) extrema without scalar compare/flag transfers.
// Keep the original bounds if projection, NaN handling or zero ties matter.
static bool MikuPan_CopyBoxExtrema(const float *buffer, int count, int stride,
                                    int pos, bool require_unit_w, float out[4])
{
    if (count < 16)
        return false;

    int32x4_t lo = vdupq_n_s32(INT32_MAX);
    int32x4_t hi = vdupq_n_s32(INT32_MIN);
    for (int i = 0; i < count; ++i)
    {
        const float32x4_t v = vld1q_f32(buffer + i * stride + pos);
        const int32x4_t key = MikuPan_CopyBoxOrder(vreinterpretq_s32_f32(v));
        lo = vminq_s32(lo, key);
        hi = vmaxq_s32(hi, key);
    }

    if (require_unit_w &&
        (vgetq_lane_s32(lo, 3) != 0x3f800000 || vgetq_lane_s32(hi, 3) != 0x3f800000))
        return false;

    const int32x4_t xy = vcombine_s32(vget_low_s32(lo), vget_low_s32(hi));
    const float32x4_t bounds = vreinterpretq_f32_s32(MikuPan_CopyBoxOrder(xy));
    float tmp[4];
    vst1q_f32(tmp, bounds);
    for (int i = 0; i < 4; ++i)
        if (!(fabsf(tmp[i]) >= 1e-30f && fabsf(tmp[i]) < 1e6f))
            return false;
    vst1q_f32(out, bounds);
    return true;
}
#endif

/* Screen box of a draw from the clip positions at float offset pos of each
 * stride-float vertex. The whole target when a vertex has w <= 0. */
static void MikuPan_ScreenCopyDrawBox(const float *buffer, int vertex_count,
                                      int stride, int pos, float out[4])
{
    float ndc[4] = {1e30f, 1e30f, -1e30f, -1e30f};
    int i = 0;
#if defined(MIKUPAN_COPY_BOUNDS_NEON)
    if (MikuPan_CopyBoxExtrema(buffer, vertex_count, stride, pos, true, ndc))
        i = vertex_count;
#endif
    for (; i < vertex_count; i++)
    {
        const float *v = buffer + i * stride + pos;
        float x;
        float y;

        if (!(v[3] > 1e-6f))
        {
            MikuPan_ScreenCopyBoxSetAll(out);
            return;
        }

        /* Screen-space draws (parts deform, aura, finder) pass w == 1: the
         * divide would return x and y unchanged. */
        if (v[3] == 1.0f)
        {
            x = v[0];
            y = v[1];
        }
        else
        {
            x = v[0] / v[3];
            y = v[1] / v[3];
        }
        if (!(fabsf(x) < 1e6f) || !(fabsf(y) < 1e6f))
        {
            MikuPan_ScreenCopyBoxSetAll(out);
            return;
        }

        /* x and y passed the finite test above. */
        ndc[0] = MikuPan_FastMinF(x, ndc[0]);
        ndc[1] = MikuPan_FastMinF(y, ndc[1]);
        ndc[2] = MikuPan_FastMaxF(x, ndc[2]);
        ndc[3] = MikuPan_FastMaxF(y, ndc[3]);
    }

    for (i = 0; i < 4; i++)
    {
        ndc[i] = MikuPan_FastMinF(MikuPan_FastMaxF(ndc[i], -1.0f), 1.0f);
    }

    MikuPan_VitaGpuSceneNdcBoxToUv(ndc, out);
}

/* Box of the copy texels a heat_haze_f / finder_blur_f draw of the given
 * 12-float vertices can read. Valid for any subset of a draw's triangles:
 * interpolated UVs stay inside the hull of the triangle's vertex UVs. */
static void MikuPan_ScreenCopyFootprint(const float *buffer, int vertex_count,
                                        MikuPan_ScreenCopySample sample,
                                        int copy_w, int copy_h, float out[4])
{
    /* Bilinear taps reach one texel past the sample point; keep two. */
    // A diagonal ghost tap can reach 544 / 224 scene pixels away.
    const float margin_px = sample == MIKUPAN_SCREEN_COPY_SAMPLE_BLUR ? 8.0f :
                            sample == MIKUPAN_SCREEN_COPY_SAMPLE_GHOST ? 4.0f : 2.0f;
    int pair;
    int i;

    if (sample == MIKUPAN_SCREEN_COPY_SAMPLE_ANY || buffer == NULL || vertex_count <= 0)
    {
        MikuPan_ScreenCopyBoxSetAll(out);
        return;
    }

    MikuPan_ScreenCopyDrawBox(buffer, vertex_count, 12, 8, out);

    if (sample == MIKUPAN_SCREEN_COPY_SAMPLE_GHOST ||
        sample == MIKUPAN_SCREEN_COPY_SAMPLE_UV_AND_DST ||
        sample == MIKUPAN_SCREEN_COPY_SAMPLE_MAPPED_UV)
    {
        const int mapped = sample == MIKUPAN_SCREEN_COPY_SAMPLE_MAPPED_UV;

        for (pair = 0; pair < (mapped ? 2 : 1); pair++)
        {
            float uv_box[4] = {1e30f, 1e30f, -1e30f, -1e30f};

#if defined(MIKUPAN_COPY_BOUNDS_NEON)
            // The viewport scales are nonnegative, so both sample
            // mappings are monotone. Map and clamp just the extrema.
            if (vertex_count >= 16 &&
                (!mapped || (g_screen_copy_uv_scale[0] >= 0.0f &&
                             g_screen_copy_uv_scale[1] >= 0.0f &&
                             g_screen_copy_uv_offset[0] >= 0.0f &&
                             g_screen_copy_uv_offset[1] >= 0.0f)) &&
                MikuPan_CopyBoxExtrema(buffer, vertex_count, 12, pair * 2, false, uv_box))
            {
                for (i = 0; i < 4; ++i)
                {
                    const int axis = i & 1;
                    if (mapped)
                    {
                        const float bias = g_screen_copy_uv_offset[axis];
                        uv_box[i] = MikuPan_FastMinF(
                            MikuPan_FastMaxF(bias + uv_box[i] * g_screen_copy_uv_scale[axis], bias),
                            g_screen_copy_content_uv_max[axis]);
                    }
                    else
                        uv_box[i] = MikuPan_FastMinF(MikuPan_FastMaxF(uv_box[i], 0.0f), 1.0f);

                    if (!(fabsf(uv_box[i]) < 1e6f))
                    {
                        MikuPan_ScreenCopyBoxSetAll(out);
                        return;
                    }
                }
                MikuPan_ScreenCopyBoxUnion(out, uv_box);
                continue;
            }
#endif

            for (i = 0; i < vertex_count; i++)
            {
                const float *v = buffer + i * 12 + pair * 2;
                float u = v[0];
                float t = v[1];

                if (mapped)
                {
                    /* Offset, scale and content max are finite (computed
                     * from viewport and texture sizes); only the vertex
                     * term can be NaN, and it goes first. */
                    u = MikuPan_FastMinF(
                        MikuPan_FastMaxF(g_screen_copy_uv_offset[0] + u * g_screen_copy_uv_scale[0],
                                         g_screen_copy_uv_offset[0]),
                        g_screen_copy_content_uv_max[0]);
                    t = MikuPan_FastMinF(
                        MikuPan_FastMaxF(g_screen_copy_uv_offset[1] + t * g_screen_copy_uv_scale[1],
                                         g_screen_copy_uv_offset[1]),
                        g_screen_copy_content_uv_max[1]);
                }
                else
                {
                    u = MikuPan_FastMinF(MikuPan_FastMaxF(u, 0.0f), 1.0f);
                    t = MikuPan_FastMinF(MikuPan_FastMaxF(t, 0.0f), 1.0f);
                }

                if (!(fabsf(u) < 1e6f) || !(fabsf(t) < 1e6f))
                {
                    MikuPan_ScreenCopyBoxSetAll(out);
                    return;
                }

                /* u and t passed the finite test above. */
                uv_box[0] = MikuPan_FastMinF(u, uv_box[0]);
                uv_box[1] = MikuPan_FastMinF(t, uv_box[1]);
                uv_box[2] = MikuPan_FastMaxF(u, uv_box[2]);
                uv_box[3] = MikuPan_FastMaxF(t, uv_box[3]);
            }

            MikuPan_ScreenCopyBoxUnion(out, uv_box);
        }
    }

    out[0] -= margin_px / (float)copy_w;
    out[1] -= margin_px / (float)copy_h;
    out[2] += margin_px / (float)copy_w;
    out[3] += margin_px / (float)copy_h;
}

static int MikuPan_ScreenCopyBoxHitsDirty(const MikuPan_ScreenCopyReuse *reuse,
                                          const float box[4])
{
    int i;

    for (i = 0; i < reuse->dirty_count; i++)
    {
        if (MikuPan_ScreenCopyBoxesOverlap(box, reuse->dirty_box[i]))
        {
            return 1;
        }
    }

    return 0;
}

/* 1 when no pixel the draw samples was written since the copy. The whole
 * draw's footprint is tested first; only when that hits a dirty box are its
 * triangles tested one by one. With indices, buffer holds the draw's unique
 * vertices and the triangles are indices[0 .. index_count). */
static int MikuPan_ScreenCopyFootprintIsClean(const MikuPan_ScreenCopyReuse *reuse,
                                              const float *buffer, int vertex_count,
                                              const uint16_t *indices, int index_count,
                                              MikuPan_ScreenCopySample sample)
{
    float box[4];
    int t;

    if (reuse->dirty_count == 0)
    {
        return 1;
    }

    MikuPan_ScreenCopyFootprint(buffer, vertex_count, sample, reuse->w, reuse->h, box);
    if (!MikuPan_ScreenCopyBoxHitsDirty(reuse, box))
    {
        return 1;
    }

    if (indices != NULL)
    {
        if (sample == MIKUPAN_SCREEN_COPY_SAMPLE_ANY || buffer == NULL ||
            index_count <= 3 || (index_count % 3) != 0)
        {
            return 0;
        }

        for (t = 0; t < index_count; t += 3)
        {
            float tri[3 * 12];

            memcpy(&tri[0], buffer + indices[t + 0] * 12, sizeof(float[12]));
            memcpy(&tri[12], buffer + indices[t + 1] * 12, sizeof(float[12]));
            memcpy(&tri[24], buffer + indices[t + 2] * 12, sizeof(float[12]));
            MikuPan_ScreenCopyFootprint(tri, 3, sample, reuse->w, reuse->h, box);
            if (MikuPan_ScreenCopyBoxHitsDirty(reuse, box))
            {
                return 0;
            }
        }

        return 1;
    }

    if (sample == MIKUPAN_SCREEN_COPY_SAMPLE_ANY || buffer == NULL ||
        vertex_count <= 3 || (vertex_count % 3) != 0)
    {
        return 0;
    }

    for (t = 0; t < vertex_count; t += 3)
    {
        MikuPan_ScreenCopyFootprint(buffer + t * 12, 3, sample, reuse->w, reuse->h, box);
        if (MikuPan_ScreenCopyBoxHitsDirty(reuse, box))
        {
            return 0;
        }
    }

    return 1;
}

/* Adds a tracked draw's box. Past the box budget the box is merged into the
 * entry whose area grows least, which only makes later tests stricter. */
static void MikuPan_ScreenCopyAddDirtyBox(MikuPan_ScreenCopyReuse *reuse, const float box[4])
{
    int best = 0;
    float best_growth = 1e30f;
    int i;

    if (reuse->dirty_count < MIKUPAN_SCREEN_COPY_DIRTY_BOXES)
    {
        memcpy(reuse->dirty_box[reuse->dirty_count++], box, sizeof(float[4]));
        return;
    }

    for (i = 0; i < reuse->dirty_count; i++)
    {
        float merged[4];
        const float *d = reuse->dirty_box[i];

        memcpy(merged, d, sizeof(merged));
        MikuPan_ScreenCopyBoxUnion(merged, box);

        const float growth = (merged[2] - merged[0]) * (merged[3] - merged[1]) -
                             (d[2] - d[0]) * (d[3] - d[1]);
        if (growth < best_growth)
        {
            best_growth = growth;
            best = i;
        }
    }

    MikuPan_ScreenCopyBoxUnion(reuse->dirty_box[best], box);
}

static void MikuPan_ScreenCopyAuraBridgeInvalidate(MikuPan_ScreenCopyPhase *phase)
{
    phase->aura_bridge_valid = 0;
    phase->aura_bridge_serial = 0;
    phase->aura_bridge_alpha_scale = 1.0f;
}

/* Intersected screen coverage of a tracked scene write. The IG2 -> IG31
 * aura bridge may skip only localized dust/particle writes; a dominant
 * overlay or filter must be resampled from a new snapshot. */
static float MikuPan_ScreenCopyBoxCoverage(const float box[4])
{
    const float x0 = MikuPan_FastMaxF(box[0], 0.0f);
    const float y0 = MikuPan_FastMaxF(box[1], 0.0f);
    const float x1 = MikuPan_FastMinF(box[2], 1.0f);
    const float y1 = MikuPan_FastMinF(box[3], 1.0f);

    if (!(x1 > x0) || !(y1 > y0))
    {
        return 0.0f;
    }

    return (x1 - x0) * (y1 - y0);
}

static int MikuPan_ScreenCopyBoxIsMostlyFullscreen(const float box[4])
{
    return MikuPan_ScreenCopyBoxCoverage(box) > 0.75f;
}

/* Alpha scaling is a whole-screen substitution. A localized uniform contrast
 * draw cannot use it without brightening aura pixels outside the contrast
 * rectangle, so the bridge must be resampled instead. */
static int MikuPan_ScreenCopyBoxCoversScreen(const float box[4])
{
    return MikuPan_ScreenCopyBoxCoverage(box) >= 0.999f;
}

static int MikuPan_ScreenCopyPhaseSerialUsable(const MikuPan_ScreenCopyPhase *phase,
                                               MikuPan_ScreenCopyReason reason,
                                               unsigned int scene_serial,
                                               int allow_scaled_aura_bridge)
{
    /* Once uniform contrast has scaled the live scene away from the IG2
     * snapshot, only an eligible additive aura draw (which compensates via
     * vertex alpha) may sample it. Finder blur, normal-blended aura and
     * deform draws must take a fresh post-contrast snapshot instead. */
    if (phase->aura_bridge_alpha_scale != 1.0f)
    {
        return reason == MIKUPAN_SCREEN_COPY_REASON_AURA &&
               allow_scaled_aura_bridge &&
               phase->aura_bridge_valid &&
               scene_serial == phase->aura_bridge_serial;
    }

    // A Finder mask may share an aura drawn in this phase, whose tracked
    // write advances src_serial. It must see intervening flashes or HUD
    // writes, even when the previous snapshot carried no contrast.
    if (scene_serial == phase->src_serial)
    {
        return 1;
    }

    return reason == MIKUPAN_SCREEN_COPY_REASON_AURA &&
           phase->aura_bridge_valid &&
           scene_serial == phase->aura_bridge_serial;
}
#endif

void MikuPan_ScreenCopyPhaseInvalidate(void)
{
#ifdef __vita__
    g_screen_copy_phase.valid = 0;
    g_screen_copy_phase.draw_pending = 0;
    g_screen_copy_reuse.valid = 0;
    MikuPan_ScreenCopyAuraBridgeInvalidate(&g_screen_copy_phase);
#endif
}

#ifdef MIKUPAN_VITA_GRID_TILE_COPY
void MikuPan_SetFinalAuraDraw(bool enabled)
{
    g_screen_copy_phase.final_aura = enabled;
}
#endif

void MikuPan_ScreenCopyPhaseBegin(void)
{
#ifdef __vita__
    g_screen_copy_phase.active = 1;
    g_screen_copy_phase.active_ig2 = 0;
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
    g_screen_copy_phase.final_aura = false;
#endif
    g_screen_copy_phase.draw_pending = 0;
    if (g_screen_copy_phase.valid)
    {
        const unsigned int src_serial =
            MikuPan_VitaGpuTextureWriteSerial(g_screen_copy_phase.src);
        const int bridge_current = g_screen_copy_phase.aura_bridge_valid &&
            src_serial == g_screen_copy_phase.aura_bridge_serial;

        if ((src_serial != g_screen_copy_phase.src_serial && !bridge_current) ||
            MikuPan_VitaGpuTextureWriteSerial(g_screen_copy_phase.dst) !=
                g_screen_copy_phase.dst_serial)
        {
            MikuPan_ScreenCopyPhaseInvalidate();
        }
    }
#endif
}

void MikuPan_ScreenCopyPhaseBeginIg2(void)
{
#ifdef __vita__
    MikuPan_ScreenCopyPhaseBegin();
    g_screen_copy_phase.active_ig2 = 1;
#endif
}

void MikuPan_ScreenCopyPhaseEnd(void)
{
#ifdef __vita__
    g_screen_copy_phase.active = 0;
    g_screen_copy_phase.active_ig2 = 0;
    g_screen_copy_phase.draw_pending = 0;
#endif
}

/* Call right before a draw that may land on the scene target, then pass the
 * result to MikuPan_ScreenCopyTrackEnd right after it. Returns 0 (and drops
 * the reuse state) if the scene changed since the last tracked event. */
static int MikuPan_ScreenCopyTrackBegin(void)
{
#ifdef __vita__
    MikuPan_ScreenCopyReuse *reuse = &g_screen_copy_reuse;

    if (!reuse->valid)
    {
        return 0;
    }

    if (MikuPan_VitaGpuTextureWriteSerial(reuse->src) != reuse->src_serial)
    {
        reuse->valid = 0;
        return 0;
    }

    return 1;
#else
    return 0;
#endif
}

static void MikuPan_ScreenCopyTrackEndInternal(int tracked, const float *buffer,
                                               int vertex_count, int stride, int pos,
                                               const float *uniform_contrast_k)
{
#ifdef __vita__
    MikuPan_ScreenCopyReuse *reuse = &g_screen_copy_reuse;
    MikuPan_ScreenCopyPhase *phase = &g_screen_copy_phase;
    const int phase_draw = phase->draw_pending &&
                           buffer == phase->draw_buffer &&
                           vertex_count == phase->draw_vertex_count;
    const unsigned int phase_draw_src_serial = phase->draw_src_serial;
    float box[4];

    phase->draw_pending = 0;

    if (!tracked || !reuse->valid || !MikuPan_VitaGpuIsSceneTargetActive())
    {
        return;
    }

    if (MikuPan_VitaGpuTextureWriteSerial(reuse->dst) != reuse->dst_serial)
    {
        reuse->valid = 0;
        MikuPan_ScreenCopyAuraBridgeInvalidate(phase);
        return;
    }

    if (buffer != NULL && vertex_count > 0)
    {
        MikuPan_ScreenCopyDrawBox(buffer, vertex_count, stride, pos, box);
    }
    else
    {
        MikuPan_ScreenCopyBoxSetAll(box);
    }

    /* Rasterization can touch the pixel row or column on a box edge. */
    box[0] -= 1.0f / (float)reuse->w;
    box[1] -= 1.0f / (float)reuse->h;
    box[2] += 1.0f / (float)reuse->w;
    box[3] += 1.0f / (float)reuse->h;

    MikuPan_ScreenCopyAddDirtyBox(reuse, box);
    {
        const unsigned int prev_src_serial = reuse->src_serial;
        reuse->src_serial = MikuPan_VitaGpuTextureWriteSerial(reuse->src);

        if (phase_draw)
        {
            const int serial_ok =
                phase_draw_src_serial == phase->src_serial ||
                (phase->aura_bridge_valid &&
                 phase_draw_src_serial == phase->aura_bridge_serial);

            if (phase->valid && serial_ok)
            {
                phase->src_serial = reuse->src_serial;
                if (phase->aura_bridge_valid)
                {
                    phase->aura_bridge_serial = reuse->src_serial;
                }
            }
            else
            {
                MikuPan_ScreenCopyPhaseInvalidate();
            }
        }
        else if (phase->aura_bridge_valid)
        {
            if (uniform_contrast_k != NULL)
            {
                const float alpha_scale =
                    phase->aura_bridge_alpha_scale * (1.0f + uniform_contrast_k[0]);
                const int carry_contrast =
                    MikuPan_ScreenCopyBoxCoversScreen(box) &&
                    phase->valid && phase->src == reuse->src &&
                    phase->dst == reuse->dst && phase->w == reuse->w &&
                    phase->h == reuse->h && phase->dst_serial == reuse->dst_serial &&
                    prev_src_serial == phase->aura_bridge_serial &&
                    uniform_contrast_k[0] >= 0.0f && uniform_contrast_k[0] <= 2.0f &&
                    fabsf(uniform_contrast_k[0] - uniform_contrast_k[1]) <= 1e-4f &&
                    fabsf(uniform_contrast_k[0] - uniform_contrast_k[2]) <= 1e-4f &&
                    alpha_scale <= 4.0f;

                if (carry_contrast)
                {
                    phase->aura_bridge_serial = reuse->src_serial;
                    phase->aura_bridge_alpha_scale = alpha_scale;
                }
                else
                {
                    MikuPan_ScreenCopyAuraBridgeInvalidate(phase);
                }
            }
            /* A snapshot may cross IG2's small dust/particle sprites only while
             * every scene write is tracked here. Untracked writes leave
             * aura_bridge_serial behind the texture serial and invalidate the
             * bridge at the next phase begin; dominant writes invalidate now. */
            else if (!phase->valid || phase->src != reuse->src ||
                     phase->dst != reuse->dst || phase->w != reuse->w ||
                     phase->h != reuse->h || phase->dst_serial != reuse->dst_serial ||
                     prev_src_serial != phase->aura_bridge_serial ||
                     MikuPan_ScreenCopyBoxIsMostlyFullscreen(box))
            {
                MikuPan_ScreenCopyAuraBridgeInvalidate(phase);
            }
            else
            {
                phase->aura_bridge_serial = reuse->src_serial;
            }
        }
    }
#else
    (void)tracked;
    (void)buffer;
    (void)vertex_count;
    (void)stride;
    (void)pos;
    (void)uniform_contrast_k;
#endif
}

static void MikuPan_ScreenCopyTrackEnd(int tracked, const float *buffer,
                                       int vertex_count, int stride, int pos)
{
    MikuPan_ScreenCopyTrackEndInternal(tracked, buffer, vertex_count, stride, pos, NULL);
}

[[maybe_unused]] static void MikuPan_ScreenCopyTrackEndUniformContrast(int tracked, const float *buffer,
                                                      int vertex_count, int stride, int pos,
                                                      const float k[3])
{
    MikuPan_ScreenCopyTrackEndInternal(tracked, buffer, vertex_count, stride, pos, k);
}

/* heat_haze_f and finder_blur_f discard every fragment whose interpolated
 * vertex alpha is <= 1/255 (heat_haze_f on Vita uses 0.004, desktop shaders
 * 1/255; the FIXED_ALPHA rewrite in MikuPan_ScreenCopyBlendForHeatHaze maps
 * <= 0.004 to 0). Interpolation never leaves the range of the vertex values,
 * so a draw whose vertex alphas are all <= 1/255 draws nothing and needs no
 * copy. NaN alphas count as visible. */
static int MikuPan_ScreenCopyDrawIsInvisible(const float *buffer, int vertex_count)
{
    int i;

    if (buffer == NULL || vertex_count <= 0)
    {
        return 0;
    }

    for (i = 0; i < vertex_count; i++)
    {
        if (!(buffer[i * 12 + 7] <= (1.0f / 255.0f)))
        {
            return 0;
        }
    }

    return 1;
}

#ifdef __vita__
static int MikuPan_ScreenCopyIsAuraFanDraw(const uint16_t *indices, int vertex_count,
                                           int index_count, MikuPan_ScreenCopyReason reason)
{
    return reason == MIKUPAN_SCREEN_COPY_REASON_AURA && indices != NULL &&
           vertex_count > 0 && vertex_count % 5 == 0 &&
           index_count == vertex_count / 5 * 12;
}

/* Aura fan vertices 1..4 always carry alpha 0; only the fan centre can make
 * the draw visible. Test those 200 centres instead of all 1,000 vertices. */
static int MikuPan_ScreenCopyAuraFansAreInvisible(const float *buffer, int vertex_count)
{
    int i;

    if (buffer == NULL || vertex_count <= 0)
    {
        return 0;
    }

    for (i = 0; i < vertex_count; i += 5)
    {
        if (!(buffer[i * 12 + 7] <= (1.0f / 255.0f)))
        {
            return 0;
        }
    }

    return 1;
}
#endif

#ifdef __vita__
static void MikuPan_ScreenCopyPhaseNoteDraw(MikuPan_ScreenCopyPhase *phase,
                                            unsigned int source_texture,
                                            const float *buffer,
                                            int vertex_count)
{
    phase->draw_src_serial = MikuPan_VitaGpuTextureWriteSerial(source_texture);
    phase->draw_buffer = buffer;
    phase->draw_vertex_count = vertex_count;
    phase->draw_pending = 1;
}
#endif

/* Returns 0 when the draw must be skipped: this is a hidden tick, no copy
 * could be made, or the draw is invisible. For an indexed draw,
 * buffer holds only the vertices the indices reference, so every per-vertex
 * test sees the same set of values as the expanded triangle list. */
static int MikuPan_UpdateScreenCopyTextureIndexed(sceGsTex0 *tex,
                                                  const float *buffer,
                                                  int vertex_count,
                                                  const uint16_t *indices,
                                                  int index_count,
                                                  MikuPan_ScreenCopySample sample,
                                                  MikuPan_ScreenCopyReason reason,
                                                  bool allow_scaled_aura_bridge = false,
                                                  float *out_alpha_scale = NULL,
                                                  bool use_feedback = false,
                                                  unsigned int source_override = 0)
{
    if (out_alpha_scale != NULL)
    {
        *out_alpha_scale = 1.0f;
    }

#ifdef __vita__
    /* Screen-space filters and photo-review copies are never part of the
     * small-particle bridge, even when a copy-free or failure path returns
     * before touching the scratch texture. */
    if (reason == MIKUPAN_SCREEN_COPY_REASON_OTHER ||
        reason == MIKUPAN_SCREEN_COPY_REASON_DEFORM)
    {
        MikuPan_ScreenCopyAuraBridgeInvalidate(&g_screen_copy_phase);
    }

#ifdef MIKUPAN_VITA_GRID_TILE_COPY
    MikuPan_VitaGridAbort(false);
#endif
    // This scratch copy only feeds the calling draw, not a persistent capture.
    if (mikupan_hidden_game_tick)
    {
        return 0;
    }
#endif

    int texture_w;
    int texture_h;
    int render_w;
    int render_h;
    int copy_w;
    int copy_h;
    float viewport_x;
    float viewport_y;
    float viewport_w;
    float viewport_h;
    float viewport_scale;
    unsigned int source_texture;

    if (tex == NULL || render_back_msaa.texture.id == 0)
    {
        return 0;
    }

#ifdef __vita__
    if (MikuPan_ScreenCopyIsAuraFanDraw(indices, vertex_count, index_count, reason) ?
        MikuPan_ScreenCopyAuraFansAreInvisible(buffer, vertex_count) :
        MikuPan_ScreenCopyDrawIsInvisible(buffer, vertex_count))
#else
    if (MikuPan_ScreenCopyDrawIsInvisible(buffer, vertex_count))
#endif
    {
        return 0;
    }

    source_texture = source_override != 0
        ? source_override
        : MikuPan_GetScreenCopySourceTexture(tex, use_feedback);
    if (source_texture == 0)
    {
        return 0;
    }

    texture_w = 1 << tex->TW;
    texture_h = 1 << tex->TH;
    render_w = render_back_msaa.texture.width;
    render_h = render_back_msaa.texture.height;

    if (render_w <= 0 || render_h <= 0)
    {
        return 0;
    }

    MikuPan_GetPS2Viewport(render_w, render_h,
                           &viewport_x, &viewport_y,
                           &viewport_w, &viewport_h,
                           &viewport_scale);

    copy_w = render_w;
    copy_h = render_h;

#ifdef __vita__
    /*
     * Copy at the physical scene size. A logical-size copy would resample
     * twice and lose detail even when the scene matches the Vita display.
     * Every UV the effects use is normalized (offset/scale/content max or
     * gl_FragCoord / uRenderSize, and the GXM backend feeds uRenderSize the
     * physical target size), so the mapping is unchanged.
     */
    {
        const int scene_w = (int)MikuPan_GPUGetSceneWidth();
        const int scene_h = (int)MikuPan_GPUGetSceneHeight();

        if (scene_w > 0 && scene_h > 0)
        {
            copy_w = scene_w;
            copy_h = scene_h;
        }
    }
#endif

    if (!MikuPan_EnsureScreenCopyTexture(copy_w, copy_h))
    {
        return 0;
    }

    /* Uniforms that describe the copy stay in logical units. */
    g_screen_copy_w = render_w;
    g_screen_copy_h = render_h;

    g_screen_copy_uv_offset[0] = viewport_x / (float)render_w;
    g_screen_copy_uv_offset[1] = viewport_y / (float)render_h;
    g_screen_copy_uv_scale[0] =
        (viewport_w / (float)render_w) *
        ((float)texture_w / PS2_RESOLUTION_X_FLOAT);
    g_screen_copy_uv_scale[1] =
        (viewport_h / (float)render_h) *
        ((float)texture_h / PS2_CENTER_Y);

    g_screen_copy_content_uv_max[0] =
        g_screen_copy_uv_offset[0] +
        (PS2_RESOLUTION_X_FLOAT / (float)texture_w) * g_screen_copy_uv_scale[0];
    g_screen_copy_content_uv_max[1] =
        g_screen_copy_uv_offset[1] +
        (PS2_CENTER_Y / (float)texture_h) * g_screen_copy_uv_scale[1];

#ifdef __vita__
    MikuPan_ScreenCopyReuse *reuse = &g_screen_copy_reuse;
    MikuPan_ScreenCopyPhase *phase = &g_screen_copy_phase;
    const int live_scene = source_texture == render_back_msaa.texture.id &&
                           MikuPan_VitaGpuIsSceneTargetActive();
    const int phase_opt_in = phase->active &&
                             (reason == MIKUPAN_SCREEN_COPY_REASON_AURA ||
                              reason == MIKUPAN_SCREEN_COPY_REASON_PARTS_DEFORM ||
                              reason == MIKUPAN_SCREEN_COPY_REASON_FINDER);
    int have_copy = 0;

    phase->draw_pending = 0;
    if (phase_opt_in && g_review_step != PHOTO_OFF)
    {
        MikuPan_ScreenCopyPhaseInvalidate();
    }

    if (phase_opt_in && live_scene && g_review_step == PHOTO_OFF && phase->valid &&
        phase->src == source_texture &&
        phase->dst == g_screen_copy_texture &&
        phase->w == copy_w && phase->h == copy_h &&
        MikuPan_ScreenCopyPhaseSerialUsable(
            phase, reason, MikuPan_VitaGpuTextureWriteSerial(source_texture),
            allow_scaled_aura_bridge) &&
        MikuPan_VitaGpuTextureWriteSerial(g_screen_copy_texture) == phase->dst_serial)
    {
        if (out_alpha_scale != NULL)
        {
            *out_alpha_scale = phase->aura_bridge_alpha_scale;
        }
        MikuPan_VitaGpuNoteScreenCopyPhaseReused();
        MikuPan_ScreenCopyPhaseNoteDraw(phase, source_texture, buffer, vertex_count);
        return 1;
    }

    const bool tracked_copy = live_scene && reuse->valid &&
        reuse->src == source_texture &&
        reuse->dst == g_screen_copy_texture &&
        reuse->w == copy_w && reuse->h == copy_h &&
        MikuPan_VitaGpuTextureWriteSerial(source_texture) == reuse->src_serial &&
        MikuPan_VitaGpuTextureWriteSerial(g_screen_copy_texture) == reuse->dst_serial;
    /* Exact reuse: the copy still matches every scene pixel this draw reads. */
    // A complete deform grid samples the whole scene. With pending writes
    // go straight to the dirty-tile/full refresh below instead of expanding
    // up to 1536 triangles to discover the first overlap. A projected grid
    // of identical dimensions can conservatively take a fresh copy too.
    const bool refresh_grid = reason == MIKUPAN_SCREEN_COPY_REASON_DEFORM &&
        indices && reuse->dirty_count > 0 &&
        ((vertex_count == 33 * 25 && index_count == 32 * 24 * 6) ||
         (vertex_count == 25 * 17 && index_count == 24 * 16 * 6));
    if (tracked_copy && !refresh_grid && MikuPan_ScreenCopyFootprintIsClean(reuse, buffer, vertex_count,
                                           indices, index_count, sample))
    {
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
        if (reuse->partial)
        {
            // The new draw only samples unchanged pixels. Complete its
            // source now, retaining the dirty boxes and phase decisions
            // of the original full copy. Never publish this as a phase.
            MikuPan_VitaGpuSetCopyReason((int)reason);
            const bool copied = MikuPan_GPUCopyTexture(source_texture, g_screen_copy_texture, copy_w, copy_h);
            reuse->dst_serial = MikuPan_VitaGpuTextureWriteSerial(g_screen_copy_texture);
            if (!copied || !MikuPan_VitaGpuCopyIsCurrent(source_texture, g_screen_copy_texture))
            {
                reuse->valid = 0;
                MikuPan_ScreenCopyPhaseInvalidate();
                return 0;
            }
            reuse->partial = false;
        }
        else
#endif
            MikuPan_VitaGpuNoteScreenCopyReused();
        have_copy = 1;
    }

    if (!have_copy)
    {
        const bool black = g_review_step != PHOTO_OFF && live_scene && PhotoReviewBlackSource(
            tex, vertex_count, indices, sample, reason, source_texture);
        const bool use_black = black && g_black_copy_serial &&
            g_black_copy_texture == g_screen_copy_texture &&
            MikuPan_VitaGpuTextureWriteSerial(g_screen_copy_texture) == g_black_copy_serial;
        if (black && g_review_step == PHOTO_CONTRAST)
        {
            // The final screen-space heat-haze shader reads only RGB.
            // Never publish a post-blur alpha assumption to another effect.
            g_review_step = PHOTO_OFF;
            if (use_black)
            {
                g_review_step = PHOTO_DRAW_CONTRAST;
                reuse->valid = 0;
                MikuPan_VitaGpuNoteScreenCopyReused();
                return 1;
            }
        }
        bool partial = false;
        bool full_copy = false;
        if (use_black)
        {
            MikuPan_VitaGpuNoteScreenCopyReused();
        }
        else
        {
            g_black_copy_serial = 0;
            MikuPan_VitaGpuSetCopyReason((int)reason);
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
            const bool grid = !phase->active &&
                reason == MIKUPAN_SCREEN_COPY_REASON_PARTS_DEFORM &&
                (sample == MIKUPAN_SCREEN_COPY_SAMPLE_UV_AND_DST ||
                 sample == MIKUPAN_SCREEN_COPY_SAMPLE_GHOST) &&
                vertex_count <= 289 && index_count <= 1536;
            // Keep every shared snapshot complete. The last indexed aura
            // has two mapped UV pairs per vertex, both included below.
            const bool aura = phase->active && !phase->valid && phase->final_aura &&
                reason == MIKUPAN_SCREEN_COPY_REASON_AURA &&
                sample == MIKUPAN_SCREEN_COPY_SAMPLE_MAPPED_UV &&
                vertex_count <= 1000 && vertex_count % 5 == 0 &&
                index_count == vertex_count / 5 * 12;
            // A fullscreen warp must include the ghost and particles already
            // drawn into the scene. The complete IG2 snapshot still holds the
            // exact pixels outside the tracked writes. Preserve disjoint
            // boxes for one 1:1 blit scene. GXM rounds out to tiles and
            // declines large regions (including contrast), stale targets and
            // single-grid cases handled by its own dirty-grid optimization.
            // Keep the backend's partial flag for all subsequent consumers.
            if (reason == MIKUPAN_SCREEN_COPY_REASON_DEFORM && tracked_copy &&
                (sample == MIKUPAN_SCREEN_COPY_SAMPLE_UV_AND_DST ||
                 sample == MIKUPAN_SCREEN_COPY_SAMPLE_DST) &&
                reuse->src_serial && reuse->dst_serial && phase->active_ig2 && phase->valid && g_review_step == PHOTO_OFF &&
                !reuse->partial && reuse->dirty_count > 0 &&
                phase->src == reuse->src && phase->dst == reuse->dst &&
                phase->dst_serial == reuse->dst_serial &&
                phase->w == copy_w && phase->h == copy_h)
            {
                partial = MikuPan_VitaGpuTryGridCopy(source_texture, g_screen_copy_texture,
                                                     copy_w, copy_h, reuse->dirty_box,
                                                     reuse->dirty_count,0,0) != 0;
            }
            if (live_scene && (grid || aura) && g_review_step == PHOTO_OFF &&
                buffer && indices && vertex_count > 0 && index_count > 0)
            {
                float samples[4];
                MikuPan_ScreenCopyFootprint(buffer, vertex_count, sample, copy_w, copy_h, samples);
                const bool local=grid && !use_feedback && !source_override && tex->TBP0==0x1a40 &&
                    source_texture==render_back_msaa.texture.id;
                const int tiled=MikuPan_VitaGpuTryGridCopy(source_texture,g_screen_copy_texture,
                    copy_w,copy_h,&samples,1,local ? (sample==MIKUPAN_SCREEN_COPY_SAMPLE_GHOST ? 6 : 2) : 0,
                    index_count);
                if (tiled<0) { MikuPan_ScreenCopyPhaseInvalidate(); return 0; }
                partial=tiled!=0;
            }
#endif
            if (!partial)
                full_copy = MikuPan_GPUCopyTexture(source_texture, g_screen_copy_texture, copy_w, copy_h);
        }

        const bool copied = use_black || partial ||
                            (full_copy && MikuPan_VitaGpuCopyIsCurrent(source_texture, g_screen_copy_texture));
        reuse->valid = live_scene && copied;
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
        reuse->partial = partial || !copied;
#endif
        if (!copied)
        {
            // A failed full retry can leave the scratch texture partially
            // populated. No draw or phase may sample that old rectangle.
            MikuPan_ScreenCopyPhaseInvalidate();
            g_review_step = PHOTO_OFF;
            return 0;
        }
        reuse->src = source_texture;
        reuse->dst = g_screen_copy_texture;
        reuse->w = copy_w;
        reuse->h = copy_h;
        reuse->src_serial = MikuPan_VitaGpuTextureWriteSerial(source_texture);
        reuse->dst_serial = MikuPan_VitaGpuTextureWriteSerial(g_screen_copy_texture);
        reuse->dirty_count = 0;

        if (black && g_review_step != PHOTO_OFF)
        {
            g_black_copy_texture = g_screen_copy_texture;
            g_black_copy_serial = reuse->valid ? reuse->dst_serial : 0;
            if (g_black_copy_serial && g_review_step == PHOTO_BASE)
                g_review_step = PHOTO_DRAW_BASE;
            else if (g_black_copy_serial && g_review_step == PHOTO_BLUR)
                g_review_step = PHOTO_DRAW_BLUR;
            else
                g_review_step = PHOTO_OFF;
        }

        if (phase_opt_in && live_scene && g_review_step == PHOTO_OFF &&
            reuse->valid && !partial)
        {
            phase->valid = 1;
            phase->src = source_texture;
            phase->dst = g_screen_copy_texture;
            phase->w = copy_w;
            phase->h = copy_h;
            phase->src_serial = reuse->src_serial;
            phase->dst_serial = MikuPan_VitaGpuTextureWriteSerial(g_screen_copy_texture);
            /* Only a snapshot first taken by IG2 may cross into IG31. A
             * later G3 copy replaces it and therefore ends bridge eligibility. */
            phase->aura_bridge_valid = phase->active_ig2;
            phase->aura_bridge_serial = reuse->src_serial;
            phase->aura_bridge_alpha_scale = 1.0f;
        }
    }

    if (phase_opt_in)
    {
        MikuPan_ScreenCopyPhaseNoteDraw(phase, source_texture, buffer, vertex_count);
    }
#else
    (void)buffer;
    (void)vertex_count;
    (void)indices;
    (void)index_count;
    (void)sample;
    (void)reason;

    return MikuPan_GPUCopyTexture(source_texture, g_screen_copy_texture, copy_w, copy_h);
#endif
    return 1;
}

static int MikuPan_UpdateScreenCopyTexture(sceGsTex0 *tex,
                                           const float *buffer,
                                           int vertex_count,
                                           MikuPan_ScreenCopySample sample,
                                           MikuPan_ScreenCopyReason reason,
                                           bool use_feedback = false,
                                           unsigned int source_override = 0)
{
    return MikuPan_UpdateScreenCopyTextureIndexed(tex, buffer, vertex_count, NULL, 0,
                                                  sample, reason, false, NULL, use_feedback, source_override);
}

static void MikuPan_RenderUntexturedTriangles3DInternal(float *buffer, int vertex_count, int depth_mode,
                                                        MikuPan_GPUBlendMode blend_mode, bool opaque)
{
    if (vertex_count <= 0)
    {
        return;
    }

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_SetCurrentShaderProgram(UNTEXTURED_COLOURED_SPRITE_SHADER);
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_ApplyParticleTriangleState(depth_mode, blend_mode);
    if (opaque)
        MikuPan_GPUSetBlendMode(0, MIKUPAN_GPU_BLEND_NORMAL);
    MikuPan_NormalizeUntexturedTriangleDepths(buffer, vertex_count);

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(vertex_count * 8 * (int)sizeof(float)),
        buffer);

    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
#ifdef __vita__
    if (opaque)
        MikuPan_VitaGpuDrawSolidTriangles(buffer, vertex_count);
    else
#endif
        MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, vertex_count);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, vertex_count, 8, 4);
    MikuPan_PerfDrawCall();
    MikuPan_RestoreParticleTriangleState();
}

void MikuPan_RenderUntexturedTriangles3D(float *buffer, int vertex_count,
                                        int depth_mode, MikuPan_GPUBlendMode blend_mode)
{
    MikuPan_RenderUntexturedTriangles3DInternal(buffer, vertex_count, depth_mode, blend_mode, false);
}

#ifdef __vita__
void MikuPan_RenderOpaqueFinderMaskTriangles(float *buffer, int vertex_count)
{
    MikuPan_RenderUntexturedTriangles3DInternal(buffer, vertex_count, MIKUPAN_DEPTH_ALWAYS,
                                               MIKUPAN_GPU_BLEND_NORMAL, true);
}
#endif

void MikuPan_RenderSolidUntexturedTriangles3D(float *buffer, int vertex_count, int depth_mode)
{
    if (vertex_count <= 0)
    {
        return;
    }

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_SetCurrentShaderProgram(UNTEXTURED_COLOURED_SPRITE_SHADER);
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_SetRenderState3D();
    MikuPan_GPUSetCullNone();
    MikuPan_GPUSetDepthWrite(1);
    MikuPan_GPUSetDepthFunc(MikuPan_GetDepthFuncForMode(depth_mode));
    MikuPan_GPUSetBlendMode(1, MIKUPAN_GPU_BLEND_NORMAL);
    MikuPan_NormalizeUntexturedTriangleDepths(buffer, vertex_count);

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(vertex_count * 8 * (int)sizeof(float)),
        buffer);

    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, vertex_count);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, vertex_count, 8, 4);
    MikuPan_PerfDrawCall();

    MikuPan_GPUSetDepthFunc(GL_LEQUAL);
    MikuPan_GPUSetDepthWrite(1);
    MikuPan_GPUSetCullBack();
    MikuPan_ResetRenderStateCache();
}

static void MikuPan_SetHeatCopyUniforms(int mode)
{
    MikuPan_SetCurrentShaderProgram(HEAT_HAZE_SHADER);
#ifndef MIKUPAN_USE_GXM_BACKEND
    // GXM binds sampler zero directly and supplies the physical target size.
    MikuPan_SetUniform1iToCurrentShader(0, "uTexture");
    if (mode != 0)
    {
        // A retained capture can be the first screen effect of the frame.
        const int w = g_screen_copy_w > 0 ? g_screen_copy_w : render_back_msaa.texture.width;
        const int h = g_screen_copy_h > 0 ? g_screen_copy_h : render_back_msaa.texture.height;
        MikuPan_SetUniform2fToCurrentShader((float)(w > 0 ? w : 1),
                                            (float)(h > 0 ? h : 1), "uRenderSize");
    }
#endif
    // Scene/material/CLUT already handle monochrome. Late effects can be coloured.
    MikuPan_SetUniform1iToCurrentShader(0, "uBlackWhiteMode");
    MikuPan_SetUniform1iToCurrentShader(mode, "uUseScreenPos");
    // Direct UVs already span the entire physical scene. A retained blur
    // or enemy capture skips UpdateScreenCopyTexture and can inherit an
    // unrelated GS page transform. Leave the scratch copy metadata intact.
    if (mode == 5)
    {
        MikuPan_SetUniform2fToCurrentShader(0.0f, 0.0f, "uFramebufferUvOffset");
        MikuPan_SetUniform2fToCurrentShader(1.0f, 1.0f, "uFramebufferUvScale");
        MikuPan_SetUniform2fToCurrentShader(1.0f, 1.0f, "uFramebufferContentUvMax");
        return;
    }
    MikuPan_SetUniform2fToCurrentShader(g_screen_copy_uv_offset[0],
                                        g_screen_copy_uv_offset[1],
                                        "uFramebufferUvOffset");
    MikuPan_SetUniform2fToCurrentShader(g_screen_copy_uv_scale[0],
                                        g_screen_copy_uv_scale[1],
                                        "uFramebufferUvScale");
    MikuPan_SetUniform2fToCurrentShader(g_screen_copy_content_uv_max[0],
                                        g_screen_copy_content_uv_max[1],
                                        "uFramebufferContentUvMax");
}

static void MikuPan_RenderScreenCopyTriangles3DInternal(sceGsTex0 *tex, float *buffer,
                                                        int vertex_count, int depth_mode,
                                                        MikuPan_GPUBlendMode blend_mode,
                                                        MikuPan_ScreenCopyReason reason,
                                                        const uint16_t *indices = nullptr,
                                                        int index_count = 0)
{
#ifndef __vita__
    int i;
#endif

    if (vertex_count <= 0)
    {
        return;
    }

    if (MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed())
    {
        return;
    }

    MikuPan_FlushTexturedSpriteBatch();

    constexpr int max_scaled_aura_vertices = 200 * 5;
    float alpha_scale = 1.0f;
    const bool allow_scaled_aura_bridge =
        reason == MIKUPAN_SCREEN_COPY_REASON_AURA &&
        blend_mode == MIKUPAN_GPU_BLEND_ADDITIVE &&
        MikuPan_GetShaderOverride() < 0 &&
        vertex_count <= max_scaled_aura_vertices;

    if (!MikuPan_UpdateScreenCopyTextureIndexed(tex, buffer, vertex_count, indices, index_count,
                                                MIKUPAN_SCREEN_COPY_SAMPLE_MAPPED_UV, reason,
                                                allow_scaled_aura_bridge, &alpha_scale))
    {
        return;
    }

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_SetHeatCopyUniforms(reason == MIKUPAN_SCREEN_COPY_REASON_AURA ? 3 : 0);
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_ActiveTextureCached(GL_TEXTURE0);
    MikuPan_BindTexture2DCached(g_screen_copy_texture);
    MikuPan_ApplyHeatHazeTriangleState(
        depth_mode,
        MikuPan_ScreenCopyBlendForHeatHaze(buffer, vertex_count, blend_mode));
#ifdef __vita__
    /* Aura fans are generated directly in clip-space NDC. The legacy GS
     * depth normalization is a no-op for them, so don't rewrite 1,000 verts. */
    if (reason != MIKUPAN_SCREEN_COPY_REASON_AURA)
#endif
    MikuPan_NormalizeTexturedTriangleDepths(buffer, vertex_count);

    g_screen_copy_debug.vertex_count = vertex_count;
    g_screen_copy_debug.depth_mode = depth_mode;
    g_screen_copy_debug.blend_mode = blend_mode;
    g_screen_copy_debug.uv_min[0] = buffer[0];
    g_screen_copy_debug.uv_max[0] = buffer[0];
    g_screen_copy_debug.uv_min[1] = buffer[1];
    g_screen_copy_debug.uv_max[1] = buffer[1];
    g_screen_copy_debug.ndc_min[0] = buffer[8];
    g_screen_copy_debug.ndc_max[0] = buffer[8];
    g_screen_copy_debug.ndc_min[1] = buffer[9];
    g_screen_copy_debug.ndc_max[1] = buffer[9];

#ifndef __vita__
    /* Debug-panel bounds only; the panel is not drawn on Vita (ImGui stub),
     * where only the first vertex is recorded. */
    for (i = 1; i < vertex_count; i++)
    {
        float *v = buffer + i * 12;

        if (v[0] < g_screen_copy_debug.uv_min[0]) g_screen_copy_debug.uv_min[0] = v[0];
        if (v[0] > g_screen_copy_debug.uv_max[0]) g_screen_copy_debug.uv_max[0] = v[0];
        if (v[1] < g_screen_copy_debug.uv_min[1]) g_screen_copy_debug.uv_min[1] = v[1];
        if (v[1] > g_screen_copy_debug.uv_max[1]) g_screen_copy_debug.uv_max[1] = v[1];
        if (v[8] < g_screen_copy_debug.ndc_min[0]) g_screen_copy_debug.ndc_min[0] = v[8];
        if (v[8] > g_screen_copy_debug.ndc_max[0]) g_screen_copy_debug.ndc_max[0] = v[8];
        if (v[9] < g_screen_copy_debug.ndc_min[1]) g_screen_copy_debug.ndc_min[1] = v[9];
        if (v[9] > g_screen_copy_debug.ndc_max[1]) g_screen_copy_debug.ndc_max[1] = v[9];
    }
#endif

    const float *upload_buffer = buffer;
#ifdef __vita__
    if (alpha_scale > 1.0001f && vertex_count <= max_scaled_aura_vertices)
    {
        static float (*alpha_scaled)[12] = NULL;
        if (!alpha_scaled)
        {
            alpha_scaled = (float (*)[12])malloc(sizeof(float[12]) *
                                                 max_scaled_aura_vertices);
        }
        if (alpha_scaled)
        {
            memcpy(&alpha_scaled[0][0], buffer,
                   (size_t)vertex_count * sizeof(float[12]));
            for (int i = 0; i < vertex_count; i++)
            {
                float *vertex = &alpha_scaled[i][0];
                const float alpha = vertex[7];
                const float scaled_alpha = alpha * alpha_scale;
                vertex[7] = alpha <= 0.0f ? 0.0f :
                            scaled_alpha > 1.0f ? 1.0f : scaled_alpha;
            }
            upload_buffer = &alpha_scaled[0][0];
        }
    }

    if (indices && !MikuPan_GPUPrepareIndexedStream(vertex_count * sizeof(float[12]),
                                                     index_count * sizeof(uint16_t)))
    {
        MikuPan_RestoreParticleTriangleState();
        return;
    }
#endif
    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(vertex_count * 12 * (int)sizeof(float)),
        upload_buffer);

#ifdef __vita__
    if (indices)
        MikuPan_StreamUploadFull(GL_ELEMENT_ARRAY_BUFFER, pipeline->ibo,
                                 (GLsizeiptr)(index_count * sizeof(uint16_t)), indices);
    if (g_review_step == PHOTO_DRAW_BASE && !indices &&
        SkipBlackReviewDraw(buffer, vertex_count, blend_mode, 0))
        return;
#endif
    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
#ifdef __vita__
    if (indices)
        MikuPan_TimedDrawElements(GL_TRIANGLES, index_count, GL_UNSIGNED_SHORT, (void *)0);
    else
#endif
        MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, vertex_count);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, vertex_count, 12, 8);
#ifdef __vita__
    if (g_review_step == PHOTO_DRAW_BASE)
    {
        // Mode 0 maps opaque black to opaque black (output mask = 1).
        bool exact = blend_mode == MIKUPAN_GPU_BLEND_NORMAL &&
                     PhotoReviewDrawMatches(buffer, vertex_count);
        for (int i = 0; exact && i < vertex_count; ++i)
        {
            const float *rgba = buffer + 12 * i + 4;
            exact = rgba[0] == 1.0f && rgba[1] == 1.0f && rgba[2] == 1.0f && rgba[3] == 1.0f;
        }
        g_review_scene_serial = MikuPan_VitaGpuTextureWriteSerial(render_back_msaa.texture.id);
        g_review_step = exact ? PHOTO_BLUR : PHOTO_OFF;
    }
#endif
    MikuPan_PerfDrawCall();
    MikuPan_RestoreParticleTriangleState();
}

void MikuPan_RenderScreenCopyTriangles3D(sceGsTex0 *tex, float *buffer, int vertex_count,
                                         int depth_mode, MikuPan_GPUBlendMode blend_mode)
{
    MikuPan_RenderScreenCopyTriangles3DInternal(tex, buffer, vertex_count, depth_mode,
                                                blend_mode, MIKUPAN_SCREEN_COPY_REASON_OTHER);
}

void MikuPan_RenderGhostAuraScreenCopyTriangles3D(sceGsTex0 *tex, float *buffer,
                                                  int vertex_count, int depth_mode,
                                                  MikuPan_GPUBlendMode blend_mode)
{
    MikuPan_RenderScreenCopyTriangles3DInternal(tex, buffer, vertex_count, depth_mode,
                                                blend_mode, MIKUPAN_SCREEN_COPY_REASON_AURA);
}

// Backends without an index buffer share a lazily allocated expansion buffer.
static float *ExpandScreenCopy(const float *buffer, const uint16_t *indices, int count)
{
    static float (*expanded)[12] = NULL;
    if (!expanded)
    {
        expanded = (float (*)[12])malloc(sizeof(float[12]) *
                                         MIKUPAN_SCREEN_COPY_INDEXED_MAX_INDICES);
        if (!expanded) return NULL;
    }
    for (int i = 0; i < count; ++i)
        memcpy(expanded[i], buffer + indices[i] * 12, sizeof(float[12]));
    return &expanded[0][0];
}

#ifdef __vita__
void MikuPan_RenderGhostAuraFans(sceGsTex0 *tex, float *buffer, int vertex_count,
                                 int depth_mode, MikuPan_GPUBlendMode blend_mode)
{
    constexpr int max_particles = 200;
    static_assert(max_particles * 12 <= MIKUPAN_SCREEN_COPY_INDEXED_MAX_INDICES);
    if (vertex_count <= 0 || vertex_count > max_particles * 5 || vertex_count % 5)
        return;

    static uint16_t indices[max_particles * 12];
    static int built = 0;
    const int count = vertex_count / 5 * 12;
    while (built < count)
    {
        const int base = built / 12 * 5;
        static constexpr int fan[] = {0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 1};
        for (int offset : fan)
            indices[built++] = (uint16_t)(base + offset);
    }
    if (!MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4)->ibo)
    {
        float *expanded = ExpandScreenCopy(buffer, indices, count);
        if (expanded)
            MikuPan_RenderGhostAuraScreenCopyTriangles3D(tex, expanded, count, depth_mode, blend_mode);
        return;
    }
    MikuPan_RenderScreenCopyTriangles3DInternal(tex, buffer, vertex_count, depth_mode,
        blend_mode, MIKUPAN_SCREEN_COPY_REASON_AURA, indices, count);
}
#endif

void MikuPan_RenderScreenCopyTriangles3DGSAlpha(sceGsTex0 *tex,
                                                float *buffer,
                                                int vertex_count,
                                                int depth_mode,
                                                u_long gs_alpha)
{
    MikuPan_RenderScreenCopyTriangles3D(
        tex, buffer, vertex_count, depth_mode,
        MikuPan_GPUBlendModeFromGSAlpha(gs_alpha));
}


int MikuPan_RenderPauseScreenDeformTriangles(u_int addr, float *buffer, int vertex_count,
                                             int depth_mode,
                                             MikuPan_GPUBlendMode blend_mode)
{
    unsigned int texture_id;
    int texture_w;
    int texture_h;

    if (vertex_count <= 0)
    {
        return 0;
    }

    if (!MikuPan_GetPauseScreenCaptureTexture(addr, &texture_id, &texture_w, &texture_h))
    {
        return 0;
    }

    MikuPan_FlushTexturedSpriteBatch();

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_SetCurrentShaderProgram(HEAT_HAZE_SHADER);
    MikuPan_SetUniform1iToCurrentShader(0, "uTexture");
    MikuPan_SetUniform1iToCurrentShader(0, "uBlackWhiteMode");
    MikuPan_SetUniform2fToCurrentShader(0.0f, 0.0f, "uFramebufferUvOffset");
    MikuPan_SetUniform2fToCurrentShader(1.0f, 1.0f, "uFramebufferUvScale");
    MikuPan_SetUniform2fToCurrentShader(1.0f, 1.0f, "uFramebufferContentUvMax");
    MikuPan_SetUniform1iToCurrentShader(2, "uUseScreenPos");
    MikuPan_SetUniform2fToCurrentShader((float)texture_w, (float)texture_h, "uRenderSize");

    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);
    if (pipeline == NULL)
    {
        return 0;
    }

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_ActiveTextureCached(GL_TEXTURE0);
    MikuPan_BindTexture2DCached(texture_id);
    MikuPan_ApplyHeatHazeTriangleState(depth_mode, blend_mode);
    MikuPan_NormalizeTexturedTriangleDepths(buffer, vertex_count);

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(vertex_count * 12 * (int)sizeof(float)),
        buffer);

    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, vertex_count);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, vertex_count, 12, 8);
    MikuPan_PerfDrawCall();
    MikuPan_RestoreParticleTriangleState();
    return 1;
}

static int MikuPan_RenderTextureIdTriangles3DWithState(unsigned int texture_id,
                                                       int texture_w,
                                                       int texture_h,
                                                       float *buffer,
                                                       int vertex_count,
                                                       int depth_mode,
                                                       MikuPan_GPUBlendMode blend_mode,
                                                       int normalize_depth,
                                                       const uint16_t *indices = NULL,
                                                       int index_count = 0,
                                                       bool modulate_rgb = false)
{
    if (texture_id == 0 || texture_w <= 0 || texture_h <= 0 ||
        buffer == NULL || vertex_count <= 0)
    {
        return 0;
    }

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_FlushTexturedSpriteBatch();
#ifdef __vita__
    if (indices)
    {
        // Reserve both streams after the batch flush. A refused indexed
        // draw must leave the vertices and draw state untouched for retry.
        const auto *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);
        if (!pipeline || !pipeline->ibo ||
            !MikuPan_GPUPrepareIndexedStream(vertex_count * sizeof(float[12]),
                                             index_count * sizeof(uint16_t)))
            return 0;
    }
#else
    (void)indices;
    (void)index_count;
#endif
    if (modulate_rgb)
    {
        // A captured framebuffer's alpha is unrelated to the fade mask.
        MikuPan_SetHeatCopyUniforms(5);
    }
    else
    {
        MikuPan_SetCurrentShaderProgram(SPRITE_SHADER);
        MikuPan_SetUniform1iToCurrentShader(0, "uTexture");
        MikuPan_SetUniform1fToCurrentShader(0.0f, "uPhotoNegativeStrength");
        MikuPan_SetUniform2fToCurrentShader((float)texture_w,
                                            (float)texture_h,
                                            "uTextureSize");
        MikuPan_SetUniform1iToCurrentShader(0, "uDitherSoftMode");
    }

    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);
    if (pipeline == NULL)
    {
        return 0;
    }

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_ActiveTextureCached(GL_TEXTURE0);
    MikuPan_BindTexture2DCached(texture_id);
    MikuPan_ApplyParticleTriangleState(depth_mode, blend_mode);
    if (normalize_depth)
    {
        MikuPan_NormalizeTexturedTriangleDepths(buffer, vertex_count);
    }

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(vertex_count * 12 * (int)sizeof(float)),
        buffer);

#ifdef __vita__
    if (indices)
        MikuPan_StreamUploadFull(GL_ELEMENT_ARRAY_BUFFER, pipeline->ibo,
                                 (GLsizeiptr)(index_count * sizeof(uint16_t)), indices);
#endif
    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
#ifdef __vita__
    if (indices)
        MikuPan_TimedDrawElements(GL_TRIANGLES, index_count, GL_UNSIGNED_SHORT, (void *)0);
    else
#endif
        MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, vertex_count);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, vertex_count, 12, 8);
    MikuPan_PerfDrawCall();
    MikuPan_RestoreParticleTriangleState();
    return 1;
}

int MikuPan_RenderTextureIdClipTriangles3DRaw(
    unsigned int texture_id,
    int texture_width,
    int texture_height,
    float *buffer,
    int vertex_count,
    int depth_mode,
    MikuPan_GPUBlendMode blend_mode)
{
    return MikuPan_RenderTextureIdTriangles3DWithState(
        texture_id,
        texture_width,
        texture_height,
        buffer,
        vertex_count,
        depth_mode,
        blend_mode,
        0);
}

int MikuPan_RenderEnemyOutScreenCaptureTriangles(int slot,
                                                 float *buffer,
                                                 int vertex_count,
                                                 int depth_mode,
                                                 MikuPan_GPUBlendMode blend_mode)
{
    unsigned int texture_id = 0;
    int texture_w = 0;
    int texture_h = 0;

    if (!MikuPan_GetEnemyOutScreenCaptureTexture(slot,
                                                 &texture_id,
                                                 &texture_w,
                                                 &texture_h))
    {
        return 0;
    }

    return MikuPan_RenderTextureIdTriangles3DWithState(texture_id,
                                                       texture_w,
                                                       texture_h,
                                                       buffer,
                                                       vertex_count,
                                                       depth_mode,
                                                       blend_mode,
                                                       1, nullptr, 0, true);
}


void MikuPan_RenderEnemyOutGrid(int slot, sceGsTex0 *fallback, float vertices[17 * 17][12],
                                bool overlay)
{
    // Both passes sample RGB only. White vertices preserve the base image,
    // tinted vertices colour the overlay, and vertex alpha controls each fade.
    // Keep the diagonal, winding and draw order of both original triangle lists.
    constexpr int side = 17;
    constexpr int count = (side - 1) * (side - 1) * 6;
    struct Grid { uint16_t index[count]; };
    static constexpr Grid grid = [] {
        Grid g = {};
        int i = 0;
        for (int y = 0; y < side - 1; ++y)
            for (int x = 0; x < side - 1; ++x)
            {
                const int tl = y * side + x;
                g.index[i++] = tl;
                g.index[i++] = tl + 1;
                g.index[i++] = tl + side;
                g.index[i++] = tl + 1;
                g.index[i++] = tl + side + 1;
                g.index[i++] = tl + side;
            }
        return g;
    }();

#ifdef __vita__
    unsigned int id;
    int width, height;
    if (MikuPan_GetEnemyOutScreenCaptureTexture(slot, &id, &width, &height) &&
        MikuPan_RenderTextureIdTriangles3DWithState(id, width, height, vertices[0], side * side,
            MIKUPAN_DEPTH_ALWAYS, MIKUPAN_GPU_BLEND_NORMAL, 1, grid.index, count, true))
        return;
#endif
    static_assert(count <= MIKUPAN_SCREEN_COPY_INDEXED_MAX_INDICES);
    float *expanded = ExpandScreenCopy(vertices[0], grid.index, count);
    if (!expanded)
        return;
    if (!MikuPan_RenderEnemyOutScreenCaptureTriangles(slot, expanded, count,
            MIKUPAN_DEPTH_ALWAYS, MIKUPAN_GPU_BLEND_NORMAL) && !overlay)
        MikuPan_RenderTexturedTriangles3DWithState(fallback, expanded, count,
            MIKUPAN_DEPTH_ALWAYS, MIKUPAN_GPU_BLEND_NORMAL);
}

bool MikuPan_RenderScreenCopyTriangles3DDirectUvGSAlpha(sceGsTex0 *tex,
                                                        float *buffer,
                                                        int vertex_count,
                                                        int depth_mode,
                                                        u_long gs_alpha,
                                                        bool refresh_copy,
                                                        bool use_previous_blur_frame)
{
    if (vertex_count <= 0)
    {
        return false;
    }

    if (MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed())
    {
        return false;
    }

    MikuPan_FlushTexturedSpriteBatch();

#ifdef __vita__
    if (mikupan_hidden_game_tick)
        return false;
#endif
    // A retained texture is already a complete scene copy. Sample it directly.
    const unsigned int previous = use_previous_blur_frame ? MikuPan_RequestPreviousBlurFrame() : 0;
    if (!previous && refresh_copy &&
        !MikuPan_UpdateScreenCopyTexture(tex, buffer, vertex_count,
                                         MIKUPAN_SCREEN_COPY_SAMPLE_UV_AND_DST,
                                         MIKUPAN_SCREEN_COPY_REASON_OTHER, false,
                                         render_back_msaa.texture.id))
        return false;

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_SetHeatCopyUniforms(5);
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_ActiveTextureCached(GL_TEXTURE0);
    MikuPan_BindTexture2DCached(previous ? previous : g_screen_copy_texture);
    MikuPan_ApplyHeatHazeTriangleState(
        depth_mode,
        MikuPan_ScreenCopyBlendForHeatHaze(
            buffer, vertex_count, MikuPan_GPUBlendModeFromGSAlpha(gs_alpha)));
    MikuPan_NormalizeTexturedTriangleDepths(buffer, vertex_count);

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(vertex_count * 12 * (int)sizeof(float)),
        buffer);

    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, vertex_count);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, vertex_count, 12, 8);
    MikuPan_PerfDrawCall();
    MikuPan_RestoreParticleTriangleState();
    return true;
}


typedef enum MikuPan_ScreenCopyScreenPosMode
{
    MIKUPAN_SCREEN_COPY_SCREEN_POS_NORMAL = 0,
    MIKUPAN_SCREEN_COPY_SCREEN_POS_MODULATE = 1,
    MIKUPAN_SCREEN_COPY_SCREEN_POS_RESOLVE = 2,
} MikuPan_ScreenCopyScreenPosMode;

static MikuPan_ScreenCopyScreenPosMode MikuPan_ScreenCopyScreenPosModeFromTex(const sceGsTex0 *tex)
{
    if (tex != NULL && tex->TFX == SCE_GS_MODULATE)
    {
        return MIKUPAN_SCREEN_COPY_SCREEN_POS_MODULATE;
    }

    return MIKUPAN_SCREEN_COPY_SCREEN_POS_NORMAL;
}

#ifdef __vita__
#define MIKUPAN_COPY_FREE_MAX_VERTICES 96

// Only the unrotated unit-scale live pass can be skipped. Temporal blur needs a capture.
bool MikuPan_TrySkipNeutralScreenBlur(sceGsTex0 *tex)
{
    if (MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed())
        return true;
    MikuPan_FlushTexturedSpriteBatch();
    return render_back_msaa.texture.id != 0 &&
           MikuPan_GetScreenCopySourceTexture(tex) == render_back_msaa.texture.id &&
           MikuPan_VitaGpuIsSceneTargetActive();
}

/*
 * Screen-position modes 1 (plain) and 4 (modulate) sample the screen copy at
 * the pixel being shaded. With a 1:1 copy of the live scene, that sample is
 * the destination colour Cd itself, so the draw only depends on Cd:
 *
 *   shader rgb:            mode 1: Cd          mode 4: Cd * c
 *   NORMAL / FIXED_ALPHA:  rgb * a + Cd * (1 - a)
 *   ADDITIVE:              rgb * a + Cd
 *
 * With c == 1 (always true in mode 1) the NORMAL / FIXED_ALPHA result is Cd.
 * SubBlur at scale 1.0 is exactly that case: a scene copy plus a fullscreen
 * pass that leave the frame unchanged on desktop.
 *
 * ADDITIVE is Cd + Cd * (c * a). The SRC_TIMES_DST_ADD blend (src * Cd + Cd)
 * draws it from an untextured colour k = c * a, without a copy. That covers
 * SubContrast2, the EF_NCONTRAST / EF_NCONTRAST2 fullscreen passes. It needs
 * c <= 1, so the shader's clamp of Cd * c cannot differ, and one colour on
 * every vertex, so the per-pixel product c * a matches the interpolated k.
 *
 * Returns 1 when the draw is fully handled here (drawn, or a proven no-op).
 */
static int MikuPan_TryCopyFreeScreenPosDraw(sceGsTex0 *tex,
                                            const float *buffer,
                                            int vertex_count,
                                            int depth_mode,
                                            MikuPan_GPUBlendMode blend_mode,
                                            MikuPan_ScreenCopyScreenPosMode screen_pos_mode)
{
    static float untextured[MIKUPAN_COPY_FREE_MAX_VERTICES][8];
    const unsigned int blend_low = ((unsigned int)blend_mode) & 0xFFu;
    const int modulate =
        screen_pos_mode == MIKUPAN_SCREEN_COPY_SCREEN_POS_MODULATE;
    const float eps = 0.5f / 255.0f;
    float k[3];
    float alpha;
    int i;
    int c;

    if (screen_pos_mode == MIKUPAN_SCREEN_COPY_SCREEN_POS_RESOLVE ||
        buffer == NULL || vertex_count <= 0)
    {
        return 0;
    }

    /* Only valid when the copy would be the live scene and the draw lands
     * on that same scene. */
    if (render_back_msaa.texture.id == 0 ||
        MikuPan_GetScreenCopySourceTexture(tex) != render_back_msaa.texture.id ||
        !MikuPan_VitaGpuIsSceneTargetActive())
    {
        return 0;
    }

    if (blend_low == MIKUPAN_GPU_BLEND_NORMAL ||
        blend_low == MIKUPAN_GPU_BLEND_FIXED_ALPHA)
    {
        if (modulate)
        {
            for (i = 0; i < vertex_count; i++)
            {
                const float *v = buffer + i * 12;

                if (fabsf(v[4] - 1.0f) > eps ||
                    fabsf(v[5] - 1.0f) > eps ||
                    fabsf(v[6] - 1.0f) > eps)
                {
                    return 0;
                }
            }
        }

        return 1;
    }

    if (blend_low != MIKUPAN_GPU_BLEND_ADDITIVE ||
        vertex_count > MIKUPAN_COPY_FREE_MAX_VERTICES)
    {
        return 0;
    }

    for (i = 1; i < vertex_count; i++)
    {
        const float *v = buffer + i * 12;

        for (c = 4; c < 8; c++)
        {
            if (fabsf(v[c] - buffer[c]) > eps)
            {
                return 0;
            }
        }
    }

    alpha = buffer[7] < 0.0f ? 0.0f : (buffer[7] > 1.0f ? 1.0f : buffer[7]);
    if (alpha <= 0.004f)
    {
        /* The shader discards every fragment of this draw. */
        return 1;
    }

    for (c = 0; c < 3; c++)
    {
        const float colour = modulate ? buffer[4 + c] : 1.0f;

        if (colour < 0.0f || colour > 1.0f + eps)
        {
            return 0;
        }

        k[c] = (colour > 1.0f ? 1.0f : colour) * alpha;
    }

    if (k[0] < eps && k[1] < eps && k[2] < eps)
    {
        return 1;
    }

    for (i = 0; i < vertex_count; i++)
    {
        const float *v = buffer + i * 12;

        untextured[i][0] = k[0];
        untextured[i][1] = k[1];
        untextured[i][2] = k[2];
        untextured[i][3] = 1.0f;
        untextured[i][4] = v[8];
        untextured[i][5] = v[9];
        untextured[i][6] = v[10];
        untextured[i][7] = v[11];
    }

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_SetCurrentShaderProgram(UNTEXTURED_COLOURED_SPRITE_SHADER);
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_ApplyHeatHazeTriangleState(depth_mode,
                                       MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD);
    MikuPan_NormalizeUntexturedTriangleDepths(&untextured[0][0], vertex_count);

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(vertex_count * 8 * (int)sizeof(float)),
        &untextured[0][0]);

    // The alternate contrast pass computes src * dst + dst, retaining
    // destination alpha. It too is an identity only over certified black.
    if (g_review_step == PHOTO_CONTRAST && modulate && vertex_count == 6 &&
        k[0] >= 0.0f && k[1] >= 0.0f && k[2] >= 0.0f &&
        MikuPan_VitaGpuBlackReviewDraw(g_review_scene_serial,
                                      MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD, -1) &&
        MikuPan_VitaGpuMatchesSpriteUpload(COLOUR4_POSITION4, &untextured[0][0], sizeof(float[6][8])))
    {
        g_review_step = PHOTO_OFF;
        g_screen_copy_reuse.valid = 0;
        g_screen_copy_phase.valid = 0;
        g_screen_copy_phase.aura_bridge_valid = 0;
        g_screen_copy_phase.aura_bridge_serial = 0;
        g_screen_copy_phase.aura_bridge_alpha_scale = 1.0f;
        MikuPan_RestoreParticleTriangleState();
        return 1;
    }
    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_VitaGpuDrawSolidTriangles(&untextured[0][0], vertex_count);
    MikuPan_ScreenCopyTrackEndUniformContrast(sc_tracked, &untextured[0][0], vertex_count, 8, 4, k);
    MikuPan_PerfDrawCall();
    MikuPan_RestoreParticleTriangleState();
    return 1;
}
#endif

static void MikuPan_RenderScreenCopyTriangles3DScreenPosMode(sceGsTex0 *tex,
                                                              float *buffer,
                                                              int vertex_count,
                                                              int depth_mode,
                                                              MikuPan_GPUBlendMode blend_mode,
                                                              MikuPan_ScreenCopyScreenPosMode screen_pos_mode,
                                                              MikuPan_ScreenCopyReason reason)
{
    if (vertex_count <= 0)
    {
        return;
    }

    if (MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed())
    {
        return;
    }

    MikuPan_FlushTexturedSpriteBatch();

#ifdef __vita__
    if (mikupan_hidden_game_tick ||
        MikuPan_TryCopyFreeScreenPosDraw(tex, buffer, vertex_count, depth_mode,
                                         blend_mode, screen_pos_mode))
    {
        return;
    }
#endif

    if (!MikuPan_UpdateScreenCopyTexture(
            tex, buffer, vertex_count,
            screen_pos_mode == MIKUPAN_SCREEN_COPY_SCREEN_POS_RESOLVE
                ? MIKUPAN_SCREEN_COPY_SAMPLE_UV_AND_DST
                : MIKUPAN_SCREEN_COPY_SAMPLE_DST,
            reason))
    {
        return;
    }

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_SetHeatCopyUniforms(
        screen_pos_mode == MIKUPAN_SCREEN_COPY_SCREEN_POS_MODULATE ? 4 :
        screen_pos_mode == MIKUPAN_SCREEN_COPY_SCREEN_POS_RESOLVE ? 2 : 1);
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_ActiveTextureCached(GL_TEXTURE0);
    MikuPan_BindTexture2DCached(g_screen_copy_texture);
    MikuPan_ApplyHeatHazeTriangleState(
        depth_mode,
        screen_pos_mode == MIKUPAN_SCREEN_COPY_SCREEN_POS_RESOLVE
            ? blend_mode
            : MikuPan_ScreenCopyBlendForHeatHaze(buffer, vertex_count, blend_mode));
    MikuPan_NormalizeTexturedTriangleDepths(buffer, vertex_count);

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(vertex_count * 12 * (int)sizeof(float)),
        buffer);

#ifdef __vita__
    if (g_review_step != PHOTO_OFF &&
        screen_pos_mode == MIKUPAN_SCREEN_COPY_SCREEN_POS_MODULATE &&
        SkipBlackReviewDraw(buffer, vertex_count, blend_mode, 4))
        return;
    if (g_review_step == PHOTO_DRAW_CONTRAST)
        g_review_step = PHOTO_OFF;
#endif
    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, vertex_count);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, vertex_count, 12, 8);
#ifdef __vita__
    if (g_review_step == PHOTO_DRAW_BLUR)
    {
        // SubBlur multiplies black by 120/128 before NORMAL blending.
        // RGB stays black (or the fragment is discarded for alpha=0).
        // Bright SubContrast2 may still request a third copy.
        const unsigned int mode = (unsigned int)blend_mode;
        const float alpha = (float)((mode >> 8) & 255u) / 128.0f;
        bool exact = screen_pos_mode == MIKUPAN_SCREEN_COPY_SCREEN_POS_MODULATE &&
                     (mode & 255u) == MIKUPAN_GPU_BLEND_FIXED_ALPHA && alpha <= 1.0f &&
                     PhotoReviewDrawMatches(buffer, vertex_count);
        for (int i = 0; exact && i < vertex_count; ++i)
        {
            const float *rgba = buffer + 12 * i + 4;
            exact = rgba[0] == 0.9375f && rgba[1] == 0.9375f && rgba[2] == 0.9375f &&
                    rgba[3] == alpha;
        }
        g_review_scene_serial = MikuPan_VitaGpuTextureWriteSerial(render_back_msaa.texture.id);
        g_review_step = exact ? PHOTO_CONTRAST : PHOTO_OFF;
    }
#endif
    MikuPan_PerfDrawCall();
    MikuPan_RestoreParticleTriangleState();
}

void MikuPan_RenderScreenCopyTriangles3DScreenPos(sceGsTex0 *tex,
                                                   float *buffer,
                                                   int vertex_count,
                                                   int depth_mode,
                                                   MikuPan_GPUBlendMode blend_mode)
{
    MikuPan_RenderScreenCopyTriangles3DScreenPosMode(
        tex, buffer, vertex_count, depth_mode, blend_mode,
        MikuPan_ScreenCopyScreenPosModeFromTex(tex),
        MIKUPAN_SCREEN_COPY_REASON_OTHER);
}

void MikuPan_RenderScreenCopyTriangles3DResolve(sceGsTex0 *tex,
                                                float *buffer,
                                                int vertex_count,
                                                int depth_mode,
                                                MikuPan_GPUBlendMode blend_mode)
{
    MikuPan_RenderScreenCopyTriangles3DScreenPosMode(
        tex, buffer, vertex_count, depth_mode, blend_mode,
        MIKUPAN_SCREEN_COPY_SCREEN_POS_RESOLVE,
        MIKUPAN_SCREEN_COPY_REASON_OTHER);
}

static bool MikuPan_MapFullDeformUV(float *buffer, int vertex_count)
{
    float half_w;
    float half_h;
    float source_x0;
    float source_y0;
    int i;

    if (buffer == NULL || vertex_count <= 0)
    {
        return false;
    }

    MikuPan_GetFullScreenHalfExtent(&half_w, &half_h);
    if (half_w <= 0.0f || half_h <= 0.0f)
    {
        return false;
    }

    source_x0 = PS2_CENTER_X - half_w;
    source_y0 = (PS2_CENTER_Y - half_h) * 0.5f;

    for (i = 0; i < vertex_count; i++)
    {
        float *vertex = buffer + i * 12;
        float source_x = vertex[0] * 1024.0f;
        float source_y = vertex[1] * 256.0f;

        vertex[0] = (source_x - source_x0) / (half_w * 2.0f);
        vertex[1] = (source_y - source_y0) / half_h;
    }

    return true;
}

#ifdef __vita__
static constexpr void BuildDeformIndices(uint16_t *indices, int cols, int rows)
{
    const int stride = cols + 1;
    int n = 0;
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < cols; ++x)
        {
            const int tl = y * stride + x;
            indices[n++] = tl;
            indices[n++] = tl + stride;
            indices[n++] = tl + 1;
            indices[n++] = tl + 1;
            indices[n++] = tl + stride;
            indices[n++] = tl + stride + 1;
        }
}

struct FullDeformGrid
{
    uint16_t indices[32 * 24 * 6] = {};
    constexpr FullDeformGrid() { BuildDeformIndices(indices, 32, 24); }
};
static constexpr FullDeformGrid full_deform_grid;

// GXM checks the original upload source in cached RAM. Only this immutable
// lattice is trusted. Projected grids can have identical counts but different indices.
extern "C" bool MikuPan_VitaIsTrustedDeformGrid(const void *src, unsigned vertex_count, unsigned index_count)
{
    return src == full_deform_grid.indices && vertex_count == 33 * 25 && index_count == 32 * 24 * 6;
}

// EffectScrDrawGrid emits final mapped UVs directly into the vertex stream.
void MikuPan_RenderScreenCopyDeformGrid(sceGsTex0 *tex, float *buffer, int cols, int rows)
{
    if (!buffer || cols <= 0 || cols > 32 || rows <= 0 || rows > 24)
        return;

    const uint16_t *indices = full_deform_grid.indices;
    if (cols != 32 || rows != 24)
    {
        static uint16_t other[MIKUPAN_SCREEN_COPY_INDEXED_MAX_INDICES];
        static int last_cols, last_rows;
        if (last_cols != cols || last_rows != rows)
        {
            BuildDeformIndices(other, cols, rows);
            last_cols = cols;
            last_rows = rows;
        }
        indices = other;
    }
    MikuPan_RenderScreenCopyTriangles3DSTQIndexed(
        tex, buffer, (cols + 1) * (rows + 1), indices, cols * rows * 6, 1, MIKUPAN_SCREEN_COPY_REASON_DEFORM);
}
#endif

void MikuPan_RenderScreenCopyTriangles3DFullDeform(sceGsTex0 *tex,
                                                   float *buffer,
                                                   int vertex_count,
                                                   int depth_mode,
                                                   MikuPan_GPUBlendMode blend_mode)
{
    if (!MikuPan_MapFullDeformUV(buffer, vertex_count))
        return;

    MikuPan_RenderScreenCopyTriangles3DScreenPosMode(
        tex, buffer, vertex_count, depth_mode, blend_mode,
        MIKUPAN_SCREEN_COPY_SCREEN_POS_RESOLVE,
        MIKUPAN_SCREEN_COPY_REASON_DEFORM);
}

void MikuPan_RenderScreenCopyTriangles3DScreenPosGSAlpha(sceGsTex0 *tex,
                                                         float *buffer,
                                                         int vertex_count,
                                                         int depth_mode,
                                                         u_long gs_alpha)
{
    MikuPan_RenderScreenCopyTriangles3DScreenPos(
        tex, buffer, vertex_count, depth_mode,
        MikuPan_GPUBlendModeFromGSAlpha(gs_alpha));
}


void MikuPan_RenderScreenCopyTriangles3DModulate(sceGsTex0 *tex,
                                                 float *buffer,
                                                 int vertex_count,
                                                 int depth_mode,
                                                 MikuPan_GPUBlendMode blend_mode,
                                                 bool use_feedback)
{
    if (vertex_count <= 0)
    {
        return;
    }

    if (MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed())
    {
        return;
    }

    MikuPan_FlushTexturedSpriteBatch();

    if (!MikuPan_UpdateScreenCopyTexture(tex, buffer, vertex_count,
                                         MIKUPAN_SCREEN_COPY_SAMPLE_MAPPED_UV,
                                         MIKUPAN_SCREEN_COPY_REASON_OTHER, use_feedback))
    {
        return;
    }

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_SetHeatCopyUniforms(3);
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_ActiveTextureCached(GL_TEXTURE0);
    MikuPan_BindTexture2DCached(g_screen_copy_texture);
    MikuPan_ApplyHeatHazeTriangleState(
        depth_mode,
        MikuPan_ScreenCopyBlendForHeatHaze(buffer, vertex_count, blend_mode));
    MikuPan_NormalizeTexturedTriangleDepths(buffer, vertex_count);

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(vertex_count * 12 * (int)sizeof(float)),
        buffer);

    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, vertex_count);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, vertex_count, 12, 8);
    MikuPan_PerfDrawCall();
    MikuPan_RestoreParticleTriangleState();
}

void MikuPan_RenderFinderViewportBlurTriangles3D(sceGsTex0 *tex,
                                                 float *buffer,
                                                 int vertex_count,
                                                 int depth_mode,
                                                 MikuPan_GPUBlendMode blend_mode)
{
    if (vertex_count <= 0)
    {
        return;
    }

    if (MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed())
    {
        return;
    }

    MikuPan_FlushTexturedSpriteBatch();

    GLuint source_texture = 0;
    int shader = FINDER_VIEWPORT_BLUR_SHADER;
#ifdef __vita__
    if (mikupan_configuration.renderer.frame_rate_mode != MIKUPAN_FRAME_VARIABLE &&
        !mikupan_hidden_game_tick && !MikuPan_IsWireframeRendering() &&
        blend_mode == MIKUPAN_GPU_BLEND_NORMAL &&
        g_screen_copy_phase.active && !g_screen_copy_phase.valid && g_review_step == PHOTO_OFF)
    {
        const unsigned int scene = MikuPan_GetScreenCopySourceTexture(tex);
        const bool current_copy = g_screen_copy_reuse.valid &&
            g_screen_copy_reuse.src == scene &&
            MikuPan_VitaGpuTextureWriteSerial(scene) == g_screen_copy_reuse.src_serial &&
            MikuPan_VitaGpuTextureWriteSerial(g_screen_copy_texture) == g_screen_copy_reuse.dst_serial;
        bool opaque = !current_copy;
        for (int i = 0; i < vertex_count; ++i)
            opaque &= buffer[i * 12 + 7] == 1.0f;
        if (opaque)
        {
            source_texture = MikuPan_VitaGpuPrefilterFinderBlur(scene);
            if (source_texture)
                shader = FINDER_BLUR_COMPOSITE_SHADER;
        }
    }
#endif
    if (!source_texture)
    {
        if (!MikuPan_UpdateScreenCopyTexture(tex, buffer, vertex_count,
                                             MIKUPAN_SCREEN_COPY_SAMPLE_BLUR,
                                             MIKUPAN_SCREEN_COPY_REASON_FINDER))
        {
            return;
        }
        source_texture = g_screen_copy_texture;
    }

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_SetCurrentShaderProgram(shader);
    MikuPan_SetUniform1iToCurrentShader(0, "uTexture");
    if (shader == FINDER_VIEWPORT_BLUR_SHADER)
    {
        MikuPan_SetUniform2fToCurrentShader((float)g_screen_copy_w,
                                            (float)g_screen_copy_h,
                                            "uRenderSize");
    }
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_ActiveTextureCached(GL_TEXTURE0);
    MikuPan_BindTexture2DCached(source_texture);
    MikuPan_ApplyHeatHazeTriangleState(
        depth_mode,
        MikuPan_ScreenCopyBlendForHeatHaze(buffer, vertex_count, blend_mode));
    MikuPan_NormalizeTexturedTriangleDepths(buffer, vertex_count);

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(vertex_count * 12 * (int)sizeof(float)),
        buffer);

    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, vertex_count);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, vertex_count, 12, 8);
    MikuPan_PerfDrawCall();
    MikuPan_RestoreParticleTriangleState();
}

static unsigned int PrepareDeformSource(sceGsTex0 *tex, const float *buffer, int count,
                                        const uint16_t *indices, int index_count,
                                        MikuPan_ScreenCopyReason reason, bool ghost)
{
    if (ghost && tex && MikuPan_IsPs2MainFramebufferAddress(tex->TBP0))
    {
        // The previous field is already a complete texture. Keep the live IG2
        // snapshot in scratch for the other sheets and the indexed fire fans.
        const unsigned int previous = MikuPan_RequestGhostFrame();
        if (!previous || MikuPan_ScreenCopyDrawIsInvisible(buffer, count))
            return 0;
        const int w = render_back_msaa.texture.width, h = render_back_msaa.texture.height;
        float x, y, vw, vh, scale;
        MikuPan_GetPS2Viewport(w, h, &x, &y, &vw, &vh, &scale);
        MikuPan_SetHeatCopyUniforms(7);
        MikuPan_SetUniform2fToCurrentShader((vw / w) * (1024.0f / PS2_RESOLUTION_X_FLOAT),
                                            (vh / h) * (256.0f / PS2_CENTER_Y),
                                            "uFramebufferUvScale");
        return previous;
    }

    const auto sample = ghost ? MIKUPAN_SCREEN_COPY_SAMPLE_GHOST :
                                MIKUPAN_SCREEN_COPY_SAMPLE_UV_AND_DST;
    if (!MikuPan_UpdateScreenCopyTextureIndexed(tex, buffer, count, indices, index_count,
                                                sample, reason))
        return 0;
    MikuPan_SetHeatCopyUniforms(ghost ? 6 : 2);
    return g_screen_copy_texture;
}

void MikuPan_RenderScreenCopyTriangles3DSTQ(sceGsTex0 *tex, float *buffer, int vertex_count,
                                            int depth_mode, MikuPan_ScreenCopyReason reason, bool ghost)
{
    if (vertex_count <= 0)
    {
        return;
    }

    if (MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed())
    {
        return;
    }

    MikuPan_FlushTexturedSpriteBatch();

    const unsigned int source = PrepareDeformSource(tex, buffer, vertex_count,
        nullptr, 0, reason, ghost);
    if (!source)
        return;

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_ActiveTextureCached(GL_TEXTURE0);
    MikuPan_BindTexture2DCached(source);
    MikuPan_ApplyHeatHazeTriangleState(depth_mode, MIKUPAN_GPU_BLEND_NORMAL);
#ifndef __vita__
    MikuPan_NormalizeTexturedTriangleDepths(buffer, vertex_count);
#endif

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(vertex_count * 12 * (int)sizeof(float)),
        buffer);

    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, vertex_count);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, vertex_count, 12, 8);
    MikuPan_PerfDrawCall();
    MikuPan_RestoreParticleTriangleState();
}

void MikuPan_RenderScreenCopyTriangles3DSTQIndexed(sceGsTex0 *tex, float *buffer,
                                                   int vertex_count,
                                                   const uint16_t *indices,
                                                   int index_count,
                                                   int depth_mode,
                                                   MikuPan_ScreenCopyReason reason, bool ghost)
{
    if (vertex_count <= 0 || index_count <= 0 || indices == NULL)
    {
        return;
    }

#ifdef __vita__
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);

    if (pipeline->ibo != 0)
    {
        if (MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed())
        {
            return;
        }

        MikuPan_FlushTexturedSpriteBatch();

        const unsigned int source = PrepareDeformSource(tex, buffer, vertex_count,
            indices, index_count, reason, ghost);
        if (!source)
            return;

        MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);

        MikuPan_BindVAO(pipeline->vao);
        MikuPan_ActiveTextureCached(GL_TEXTURE0);
        MikuPan_BindTexture2DCached(source);
        MikuPan_ApplyHeatHazeTriangleState(depth_mode, MIKUPAN_GPU_BLEND_NORMAL);
#ifndef __vita__
        /* Per vertex, so normalizing each unique vertex once matches
         * normalizing every copy in the expanded list. */
        MikuPan_NormalizeTexturedTriangleDepths(buffer, vertex_count);
#endif

        if (!MikuPan_GPUPrepareIndexedStream(vertex_count * sizeof(float[12]),
                                              index_count * sizeof(uint16_t)))
        {
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
            MikuPan_VitaGridAbort(true);
#endif
            MikuPan_RestoreParticleTriangleState();
            return;
        }
        MikuPan_StreamUploadFull(
            GL_ARRAY_BUFFER,
            pipeline->buffers[0].id,
            (GLsizeiptr)(vertex_count * 12 * (int)sizeof(float)),
            buffer);
        MikuPan_StreamUploadFull(
            GL_ELEMENT_ARRAY_BUFFER,
            pipeline->ibo,
            (GLsizeiptr)(index_count * (int)sizeof(uint16_t)),
            indices);

        const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
        MikuPan_TimedDrawElements(GL_TRIANGLES, index_count, GL_UNSIGNED_SHORT, (void *)0);
        MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, vertex_count, 12, 8);
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
        if (sc_tracked && reason == MIKUPAN_SCREEN_COPY_REASON_PARTS_DEFORM &&
            g_screen_copy_reuse.valid && g_screen_copy_reuse.dirty_count == 1)
            MikuPan_VitaGpuNoteGridWrite(pipeline->vao, vertex_count, index_count,
                                        g_screen_copy_reuse.dirty_box[0]);
#endif
        MikuPan_PerfDrawCall();
        MikuPan_RestoreParticleTriangleState();
        return;
    }
#endif

    if (index_count > MIKUPAN_SCREEN_COPY_INDEXED_MAX_INDICES)
        index_count = MIKUPAN_SCREEN_COPY_INDEXED_MAX_INDICES - (MIKUPAN_SCREEN_COPY_INDEXED_MAX_INDICES % 3);
    float *expanded = ExpandScreenCopy(buffer, indices, index_count);
    if (expanded)
        MikuPan_RenderScreenCopyTriangles3DSTQ(tex, expanded, index_count, depth_mode, reason, ghost);
}

const MikuPan_TextureInfo *MikuPan_GetScreenCopyTextureInfo(void)
{
    static MikuPan_TextureInfo info = {0};

#ifdef MIKUPAN_VITA_GRID_TILE_COPY
    if (g_screen_copy_reuse.partial)
        return NULL;
#endif
    if (g_screen_copy_texture == 0)
    {
        return NULL;
    }

    info.id = g_screen_copy_texture;
    info.width = g_screen_copy_w;
    info.height = g_screen_copy_h;
    info.tex0 = 0;
    info.hash = 0;

    return &info;
}

const MikuPan_ScreenCopyDebugInfo *MikuPan_GetScreenCopyDebugInfo(void)
{
    if (g_screen_copy_debug.vertex_count <= 0)
    {
        return NULL;
    }

    return &g_screen_copy_debug;
}

void MikuPan_RenderTexturedTriangles3DWithState(sceGsTex0 *tex,
                                           float *buffer,
                                           int vertex_count,
                                           int depth_mode,
                                           MikuPan_GPUBlendMode blend_mode)
{
    if (vertex_count <= 0)
    {
        return;
    }

    MIKUPAN_PERF_SCOPE(PERF_SECT_SPRITE_RENDER);
    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_SetCurrentShaderProgram(SPRITE_SHADER);
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    MikuPan_SetTexture(tex);
    MikuPan_ApplyParticleTriangleState(depth_mode, blend_mode);
    MikuPan_NormalizeTexturedTriangleDepths(buffer, vertex_count);

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(vertex_count * 12 * (int)sizeof(float)),
        buffer);

    const int sc_tracked = MikuPan_ScreenCopyTrackBegin();
    MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, vertex_count);
    MikuPan_ScreenCopyTrackEnd(sc_tracked, buffer, vertex_count, 12, 8);
    MikuPan_PerfDrawCall();
    MikuPan_RestoreParticleTriangleState();
}

#ifdef __vita__
/*
 * Frame rate readout for the "Show FPS" option: a dark backing box and up to
 * three seven-segment digits in the top-left corner of the window, drawn as
 * one untextured triangle list after the scene has been resolved, so it never
 * lands in screen copies, photos or pause captures. The rate is averaged over
 * 30 frames.
 */
enum
{
    FPS_OVERLAY_WINDOW_FRAMES = 30,
    FPS_OVERLAY_MAX_DIGITS = 3,
    /* Backing box plus seven segments per digit, two triangles each. */
    FPS_OVERLAY_MAX_VERTS = 6 + FPS_OVERLAY_MAX_DIGITS * 7 * 6,
};

/* Segment bits: a top, b upper right, c lower right, d bottom, e lower left,
 * f upper left, g middle. */
static const unsigned char kFpsOverlayDigitSegments[10] = {
    0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F,
};
static const unsigned char kFpsOverlayDashSegments = 0x40;

typedef struct
{
    float *verts;
    int count;
    float inv_w2;
    float inv_h2;
} MikuPan_FpsOverlayBuilder;

/* Appends a pixel-space rectangle (top-left origin) as two triangles. */
static void MikuPan_FpsOverlayRect(MikuPan_FpsOverlayBuilder *b,
                                   float x0, float y0, float x1, float y1,
                                   const float colour[4])
{
    const float nx0 = x0 * b->inv_w2 - 1.0f;
    const float nx1 = x1 * b->inv_w2 - 1.0f;
    const float ny0 = 1.0f - y0 * b->inv_h2;
    const float ny1 = 1.0f - y1 * b->inv_h2;
    const float corners[6][2] = {
        {nx0, ny0}, {nx1, ny0}, {nx0, ny1},
        {nx1, ny0}, {nx1, ny1}, {nx0, ny1},
    };

    for (int i = 0; i < 6; i++)
    {
        float *v = b->verts + b->count * 8;
        v[0] = colour[0];
        v[1] = colour[1];
        v[2] = colour[2];
        v[3] = colour[3];
        v[4] = corners[i][0];
        v[5] = corners[i][1];
        v[6] = 0.0f;
        v[7] = 1.0f;
        b->count++;
    }
}

static void MikuPan_FpsOverlayDigit(MikuPan_FpsOverlayBuilder *b,
                                    unsigned int segments,
                                    float x, float y, float w, float h,
                                    float t, const float colour[4])
{
    const float mid = y + (h - t) * 0.5f;
    const float half = y + h * 0.5f;

    if (segments & 0x01) MikuPan_FpsOverlayRect(b, x, y, x + w, y + t, colour);
    if (segments & 0x02) MikuPan_FpsOverlayRect(b, x + w - t, y, x + w, half, colour);
    if (segments & 0x04) MikuPan_FpsOverlayRect(b, x + w - t, half, x + w, y + h, colour);
    if (segments & 0x08) MikuPan_FpsOverlayRect(b, x, y + h - t, x + w, y + h, colour);
    if (segments & 0x10) MikuPan_FpsOverlayRect(b, x, half, x + t, y + h, colour);
    if (segments & 0x20) MikuPan_FpsOverlayRect(b, x, y, x + t, half, colour);
    if (segments & 0x40) MikuPan_FpsOverlayRect(b, x, mid, x + w, mid + t, colour);
}

void MikuPan_DrawFpsOverlay(void)
{
    static Uint64 window_start = 0;
    static Uint64 last_call = 0;
    static int window_frames = 0;
    static int shown_fps = -1;
    static float verts[FPS_OVERLAY_MAX_VERTS * 8];

    const int target_w = mikupan_render.width;
    const int target_h = mikupan_render.height;

    if (target_w <= 0 || target_h <= 0)
    {
        return;
    }

    const Uint64 now = SDL_GetPerformanceCounter();
    const Uint64 freq = SDL_GetPerformanceFrequency();

    /* Restart the window after a gap (the option was off, or loading stalled
     * the frame loop) so the first reading covers only shown frames. */
    if (window_frames == 0 || freq == 0 || now - last_call > freq / 2)
    {
        window_start = now;
        window_frames = 0;
    }
    last_call = now;

    if (++window_frames > FPS_OVERLAY_WINDOW_FRAMES)
    {
        const double seconds = (double)(now - window_start) / (double)freq;
        int fps = seconds > 0.0
                      ? (int)((double)FPS_OVERLAY_WINDOW_FRAMES / seconds + 0.5)
                      : 0;

        shown_fps = fps < 0 ? 0 : (fps > 999 ? 999 : fps);
        window_start = now;
        window_frames = 1;
    }

    unsigned char digits[FPS_OVERLAY_MAX_DIGITS];
    int digit_count = 0;

    if (shown_fps < 0)
    {
        digits[0] = kFpsOverlayDashSegments;
        digits[1] = kFpsOverlayDashSegments;
        digit_count = 2;
    }
    else
    {
        int value = shown_fps;
        unsigned char reversed[FPS_OVERLAY_MAX_DIGITS];

        do
        {
            reversed[digit_count++] = kFpsOverlayDigitSegments[value % 10];
            value /= 10;
        } while (value != 0 && digit_count < FPS_OVERLAY_MAX_DIGITS);

        for (int i = 0; i < digit_count; i++)
        {
            digits[i] = reversed[digit_count - 1 - i];
        }
    }

    /* Sizes in window pixels, tuned for 960x544 and scaled with the height so
     * the readout keeps its size on other windows. Whole pixels keep the
     * segment edges sharp. */
    const float scale = (float)target_h / 544.0f;
    const float digit_w = floorf(12.0f * scale + 0.5f);
    const float digit_h = floorf(22.0f * scale + 0.5f);
    const float stroke = fmaxf(2.0f, floorf(3.0f * scale + 0.5f));
    const float gap = floorf(5.0f * scale + 0.5f);
    const float pad = floorf(5.0f * scale + 0.5f);
    const float origin = floorf(8.0f * scale + 0.5f);
    const float backing[4] = {0.0f, 0.0f, 0.0f, 0.55f};
    const float lit[4] = {0.3f, 1.0f, 0.4f, 1.0f};

    MikuPan_FpsOverlayBuilder b;
    b.verts = verts;
    b.count = 0;
    b.inv_w2 = 2.0f / (float)target_w;
    b.inv_h2 = 2.0f / (float)target_h;

    const float box_w = pad * 2.0f + digit_count * digit_w + (digit_count - 1) * gap;
    const float box_h = pad * 2.0f + digit_h;
    MikuPan_FpsOverlayRect(&b, origin, origin, origin + box_w, origin + box_h, backing);

    for (int i = 0; i < digit_count; i++)
    {
        MikuPan_FpsOverlayDigit(&b, digits[i],
                                origin + pad + i * (digit_w + gap), origin + pad,
                                digit_w, digit_h, stroke, lit);
    }

    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_SetCurrentShaderProgram(UNTEXTURED_COLOURED_SPRITE_SHADER);
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(COLOUR4_POSITION4);

    MikuPan_BindVAO(pipeline->vao);
    /* Force the 2D state through the cache: no depth test, no culling,
     * normal blending, vertex alpha (uFixedAlpha < 0). */
    MikuPan_ResetRenderStateCache();
    MikuPan_SetRenderState2D();
    MikuPan_GPUSetBlendMode(1, MIKUPAN_GPU_BLEND_NORMAL);

    MikuPan_StreamUploadFull(
        GL_ARRAY_BUFFER,
        pipeline->buffers[0].id,
        (GLsizeiptr)(b.count * 8 * (int)sizeof(float)),
        verts);
    MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, b.count);

    /* Whoever draws next re-applies its own state. */
    MikuPan_ResetRenderStateCache();
}
#endif

MIKUPAN_NAMESPACE_END
