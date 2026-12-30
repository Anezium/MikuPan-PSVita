#include "mikupan/mikupan_region.h"
#include "mikupan_renderer_internal.h"
#include "graphics/graph2d/message.h"
#include "mikupan/bake/mikupan_tim2.h"
#include "mikupan/mikupan_config.h"
#include "mikupan/mikupan_utils.h"
#include "mikupan/ui/mikupan_ui.h"
#include "mikupan_pipeline.h"
#include "mikupan_gpu.h"
#include "mikupan_font_textures.h"
#include "mikupan_font_identity.h"
#include "mikupan/mikupan_japanese_text.h"
#include "mikupan_profiler.h"
#include "mikupan_shader.h"
#include "mikupan_texture_slots.h"
#include <SDL3/SDL_log.h>
#include <stdlib.h>
#include <string>
#include <utility>
#include <format>
#include <mikupan/io/mikupan_file.h>


MIKUPAN_NAMESPACE_BEGIN

static MikuPan_TextureInfo *fnt_texture[6] = {0};
static unsigned int original_fnt_texture_id[6] = {0};
static unsigned int hd_fnt_texture_id[6] = {0};
#ifdef BUILD_EU_VERSION
// Queued sprites keep a pointer to the texture descriptor until the flush.
// Never mutate the EU descriptor to render one Japanese line.
static MikuPan_TextureInfo jp_font[6]{};

static void ReleaseJapaneseFonts()
{
    JapaneseText::pack.SetFontsReady(false);
    for (auto &texture : jp_font)
    {
        if (texture.id) MikuPan_GPUReleaseTexture(texture.id);
        texture = {};
    }
}

void MikuPan_PrepareJapaneseText()
{
    auto &pack = JapaneseText::pack;
    if (pack.Active()) return;

    auto readPack = [](const char *filename, size_t expectedSize,
                       bool (*validator)(const uint8_t *, size_t),
                       std::vector<uint8_t> &out) -> bool {
        const auto size = MikuPan_GetDataFileSize(filename);
        if (!size) return false;
        if (size != expectedSize)
        {
            SDL_Log("MikuPan: invalid %s, keeping European text", filename);
            return false;
        }
        out.resize(size);
        if (!MikuPan_ReadDataFileRange(filename, 0, out.data(), size) ||
            !validator(out.data(), out.size()))
        {
            out.clear();
            SDL_Log("MikuPan: invalid %s, keeping European text", filename);
            return false;
        }
        return true;
    };

    if (!pack.Installed())
    {
        std::vector<uint8_t> jpBytes;
        std::vector<uint8_t> cnBytes;
        const bool jpValid = readPack(JapaneseText::Filename, JapaneseText::PackSize,
                                      &JapaneseText::Pack::IsValidJapanese, jpBytes);
        const bool cnValid = readPack(JapaneseText::ChineseFilename, JapaneseText::ChinesePackSize,
                                      &JapaneseText::Pack::IsValidChinese, cnBytes);
        pack.SetAvailable(jpValid, cnValid);

        if (mikupan_configuration.chinese_text_enabled && cnValid)
        {
            pack.LoadChinese(std::move(cnBytes));
        }
        else if (mikupan_configuration.japanese_text_enabled && jpValid)
        {
            pack.Load(std::move(jpBytes));
        }
        else
        {
            return;
        }
    }
    if (!mikupan_configuration.japanese_text_enabled && !mikupan_configuration.chinese_text_enabled)
        return;

    const char *label = mikupan_configuration.chinese_text_enabled ? "Simplified Chinese" : "Japanese";
    MikuPanFonts::Atlases atlases;
    std::string error;
    if (!MikuPanFonts::Decode(pack.Font(), JapaneseText::FontSize, MikuPanFonts::BankTex0, atlases, error))
    {
        pack.FontFailure();
        SDL_Log("MikuPan: %s font decode failed: %s", label, error.c_str());
        return;
    }
    // Bank zero is the non-message ASCII font. EU menus still use it.
    for (size_t i = 1; i < atlases.size(); ++i)
    {
        const auto &atlas = atlases[i];
        const auto id = MikuPan_GPUCreateTextureRGBA8(atlas.width, atlas.height,
            atlas.rgba.data(), atlas.width * 4, 0, 0);
        if (!id)
        {
            ReleaseJapaneseFonts();
            pack.FontFailure();
            SDL_Log("MikuPan: %s font upload failed, keeping European text", label);
            return;
        }
        jp_font[i] = {atlas.width, atlas.height, id, MikuPanFonts::BankTex0[i], 0};
    }
    pack.SetFontsReady(true);
    SDL_Log("MikuPan: %s game text active", label);
}
#endif
static MikuPan_TextureInfo *curr_fnt_texture = NULL;
static int curr_fnt_texture_index = 0;
static int hd_font_textures_enabled = 1;
static MikuPan_TextureInfo g_photo_preview_texture = {0};
#ifdef MIKUPAN_USE_GXM_BACKEND
// A borrowed tiled target must never be destroyed or overwritten as a
// regular uploaded texture. Only the renderer owns its lifetime.
static MikuPan_TextureInfo g_photo_preview_ref = {};
// Same power-of-two extent as the raw GS texture. The 640x224 content
// occupies its top left corner, including the original half-texel inset.
// The fade spans multiple frames and must survive scene buffer resizing.
static MikuPan_TextureInfo g_photo_fade_target = {1024, 256, 0, 0, 0};

const MikuPan_TextureInfo *MikuPan_GetPhotoFadeTarget()
{
    auto &target = g_photo_fade_target;
    if (!target.id)
        target.id = MikuPan_GPUCreateRenderTextureRGBA8(target.width, target.height);
    return &target;
}
#endif
static MikuPan_TextureInfo g_photo_base_preview_texture = {0};
static MikuPan_TextureInfo g_photo_negative_source_texture = {0};
static int g_photo_preview_queued = 0;
static int g_photo_base_preview_active = 0;
static int g_photo_base_preview_drawn_in_game = 0;
static int g_photo_base_preview_x = 0;
static int g_photo_base_preview_y = 0;
static int g_photo_base_preview_w = 0;
static int g_photo_base_preview_h = 0;
static u_char g_photo_base_preview_alpha = 0x80;
static int g_photo_preview_x = 0;
static int g_photo_preview_y = 0;
static int g_photo_preview_w = 0;
static int g_photo_preview_h = 0;
static u_char g_photo_preview_alpha = 0x80;
static float g_photo_preview_negative_strength = 0.0f;
static MikuPan_PhotoDebugInfo g_photo_debug = {
    .force_negative_preview_strength = 1.0f,
};
/// What a TEX0 nothing uploaded shows: zero texels, as in empty VRAM.
static unsigned int g_blank_texture = 0;

MikuPan_TextureInfo *MikuPan_GetCurrentFontTexture(void)
{
    return curr_fnt_texture;
}

static void MikuPan_ApplyFontTexture(int fnt)
{
    if (fnt < 0 || fnt >= 6 || fnt_texture[fnt] == NULL)
    {
        curr_fnt_texture = NULL;
        return;
    }

    curr_fnt_texture_index = fnt;

    fnt_texture[fnt]->id =
        hd_font_textures_enabled && hd_fnt_texture_id[fnt] != 0
            ? hd_fnt_texture_id[fnt]
            : original_fnt_texture_id[fnt];

    curr_fnt_texture = fnt_texture[fnt];
}

void MikuPan_SetHdFontTexturesEnabled(int enabled)
{
    hd_font_textures_enabled = enabled ? 1 : 0;

    MikuPan_ApplyFontTexture(curr_fnt_texture_index);
    MikuPan_ResetGLBindCache();
}

const MikuPan_PhotoDebugInfo *MikuPan_GetPhotoDebugInfo(void)
{
    return &g_photo_debug;
}

void MikuPan_SetPhotoDebugForceOpaquePreviewEnabled(int enabled)
{
    g_photo_debug.force_opaque_preview_enabled = enabled != 0;
}

int MikuPan_IsPhotoDebugForceOpaquePreviewEnabled(void)
{
    return g_photo_debug.force_opaque_preview_enabled;
}

void MikuPan_SetPhotoDebugForceNegativePreviewEnabled(int enabled)
{
    g_photo_debug.force_negative_preview_enabled = enabled != 0;
}

int MikuPan_IsPhotoDebugForceNegativePreviewEnabled(void)
{
    return g_photo_debug.force_negative_preview_enabled;
}

void MikuPan_SetPhotoDebugForceNegativePreviewStrength(float strength)
{
    if (strength < 0.0f)
    {
        strength = 0.0f;
    }
    else if (strength > 1.0f)
    {
        strength = 1.0f;
    }

    g_photo_debug.force_negative_preview_strength = strength;
}

float MikuPan_GetPhotoDebugForceNegativePreviewStrength(void)
{
    return g_photo_debug.force_negative_preview_strength;
}

void MikuPan_ClearPhotoNegativeSourceTextureReference(void)
{
    g_photo_debug.negative_source_texture_valid = 0;
    g_photo_debug.negative_source_texture_id = 0;
    g_photo_debug.negative_source_texture_width = 0;
    g_photo_debug.negative_source_texture_height = 0;
}

void MikuPan_SetPhotoNegativeSourceTextureReference(unsigned int texture_id,
                                                    int width, int height)
{
    if (texture_id == 0 || width <= 0 || height <= 0)
    {
        MikuPan_ClearPhotoNegativeSourceTextureReference();
        return;
    }

    g_photo_debug.negative_source_texture_valid = 1;
    g_photo_debug.negative_source_texture_id = texture_id;
    g_photo_debug.negative_source_texture_width = width;
    g_photo_debug.negative_source_texture_height = height;
    g_photo_debug.negative_source_texture_update_count++;
}

void MikuPan_SetPhotoDebugTargetRectEnabled(int enabled)
{
    g_photo_debug.target_rect_enabled = enabled != 0;
}

int MikuPan_IsPhotoDebugTargetRectEnabled(void)
{
    return g_photo_debug.target_rect_enabled;
}

void MikuPan_SetPhotoDebugNegativeLayerEnabled(int enabled)
{
    g_photo_debug.negative_debug_layer_enabled = enabled != 0;
}

int MikuPan_IsPhotoDebugNegativeLayerEnabled(void)
{
    return g_photo_debug.negative_debug_layer_enabled;
}

void MikuPan_TextureShutdown(void)
{
#ifdef MIKUPAN_USE_GXM_BACKEND
    g_photo_preview_ref = {};
    if (g_photo_fade_target.id)
    {
        MikuPan_GPUReleaseTexture(g_photo_fade_target.id);
        g_photo_fade_target.id = 0;
    }
#endif
    for (int i = 0; i < 6; i++)
    {
        if (fnt_texture[i] != NULL)
        {
            if (original_fnt_texture_id[i] != 0)
            {
                MikuPan_GPUReleaseTexture(original_fnt_texture_id[i]);
            }

            free(fnt_texture[i]);

            fnt_texture[i] = NULL;
        }

        original_fnt_texture_id[i] = 0;
        hd_fnt_texture_id[i] = 0;
    }

    MikuPanFonts::ShutdownGpu();
#ifdef BUILD_EU_VERSION
    ReleaseJapaneseFonts();
#endif
    curr_fnt_texture = NULL;
    curr_fnt_texture_index = 0;

    if (g_photo_preview_texture.id != 0)
    {
        MikuPan_GPUReleaseTexture(g_photo_preview_texture.id);
        g_photo_preview_texture.id = 0;
    }

    if (g_photo_base_preview_texture.id != 0)
    {
        MikuPan_GPUReleaseTexture(g_photo_base_preview_texture.id);
        g_photo_base_preview_texture.id = 0;
    }

    if (g_photo_negative_source_texture.id != 0)
    {
        MikuPan_GPUReleaseTexture(g_photo_negative_source_texture.id);
        g_photo_negative_source_texture.id = 0;
    }

    g_photo_debug.texture_valid = 0;
    g_photo_debug.texture_id = 0;
    g_photo_debug.negative_source_texture_valid = 0;
    g_photo_debug.negative_source_texture_id = 0;

    if (g_blank_texture != 0)
    {
        MikuPan_GPUReleaseTexture(g_blank_texture);
        g_blank_texture = 0;
    }

    MikuPan_TexSlots_Shutdown();
}

MikuPan_TextureInfo *MikuPan_CreateStandaloneGLTexture(sceGsTex0 *tex0)
{
    uint64_t tex0_value;
    memcpy(&tex0_value, tex0, sizeof(tex0_value));

    const unsigned int texture = MikuPan_TexSlots_CreateCopy(tex0_value);

    if (texture == 0)
    {
        return NULL;
    }

    MikuPan_TextureInfo *texture_info = (MikuPan_TextureInfo *)malloc(sizeof(MikuPan_TextureInfo));
    texture_info->height = 1 << tex0->TH;
    texture_info->width = 1 << tex0->TW;
    texture_info->id = texture;
    texture_info->tex0 = tex0_value;
    texture_info->hash = 0;
    return texture_info;
}

void MikuPan_SetTexture(sceGsTex0 *tex0)
{
    /// 2D textures: the slot the TEX0 names, no GS memory and no hashing
    /// (mikupan_texture_slots.h).
    uint64_t tex0_value;
    memcpy(&tex0_value, tex0, sizeof(tex0_value));

    Uint64 _t = MikuPan_PerfBegin();
    unsigned int texture = MikuPan_TexSlots_Resolve(tex0_value);
    MikuPan_PerfEnd(PERF_SECT_TEX_RESOLVE, _t);

    if (texture == 0)
    {
        /// A TEX0 the game cannot draw keeps the current binding, as it
        /// always did. Otherwise nothing uploaded shows it: zero texels.
        if (!MikuPanBake::Tex0Drawable(tex0_value))
        {
            return;
        }

        if (g_blank_texture == 0)
        {
            const unsigned char zero[4] = {0, 0, 0, 0};
            g_blank_texture = MikuPan_GPUCreateTextureRGBA8(1, 1, zero, 4, 1, 0);
        }

        texture = g_blank_texture;
    }

    _t = MikuPan_PerfBegin();
    MikuPan_ActiveTextureCached(GL_TEXTURE0);
    MikuPan_BindTexture2DCached(texture);
    MikuPan_PerfEnd(PERF_SECT_TEX_BIND, _t);
}

void MikuPan_SetupFntTexture()
{
    // Recreate every bank from the font pictures each time, instead of only
    // once ever, so a font reload after a language change reaches the GPU.
    for (int i = 0; i < 6; i++)
    {
        if (fnt_texture[i] != NULL)
        {
            MikuPan_GPUReleaseTexture(original_fnt_texture_id[i]);
            free(fnt_texture[i]);
            fnt_texture[i] = NULL;
        }

        original_fnt_texture_id[i] = hd_fnt_texture_id[i] = 0;
        fnt_texture[i] = MikuPan_CreateStandaloneGLTexture((sceGsTex0*) &fntdat[i].tex0);

        if (fnt_texture[i] == NULL)
        {
            continue;
        }

        original_fnt_texture_id[i] = fnt_texture[i]->id;

        hd_fnt_texture_id[i] = MikuPanFonts::Texture(i, fnt_texture[i]->width,
                                                    fnt_texture[i]->height);
    }

    MikuPan_SetHdFontTexturesEnabled(mikupan_configuration.renderer.hd_font_textures);
}

void MikuPan_SetFontTexture(int fnt, bool japanese)
{
#ifdef BUILD_EU_VERSION
    if (japanese && fnt >= 1 && fnt <= 5 && JapaneseText::pack.Active())
    {
        curr_fnt_texture = &jp_font[fnt];
        return;
    }
#else
    (void)japanese;
#endif
    MikuPan_ApplyFontTexture(fnt);
}

#ifdef MIKUPAN_USE_GXM_BACKEND
void MikuPan_ReferencePhotoPreview(unsigned int id, int width, int height)
{
    g_photo_preview_ref = {width, height, id, 0, 0};
    g_photo_debug.texture_valid = id != 0;
    g_photo_debug.texture_id = id;
    g_photo_debug.texture_width = width;
    g_photo_debug.texture_height = height;
    if (id)
        ++g_photo_debug.texture_update_count;
}
#endif

static const MikuPan_TextureInfo &PhotoPreview()
{
#ifdef MIKUPAN_USE_GXM_BACKEND
    if (g_photo_preview_ref.id)
        return g_photo_preview_ref;
#endif
    return g_photo_preview_texture;
}

int MikuPan_HasPhotoPreviewTexture(int width, int height)
{
    const auto &preview = PhotoPreview();
    return preview.id && preview.width == width && preview.height == height;
}

void MikuPan_UpdatePhotoPreviewTextureRGBA(int width, int height,
                                           const unsigned char *rgba)
{
    if (width <= 0 || height <= 0 || rgba == NULL)
    {
        return;
    }

#ifdef MIKUPAN_USE_GXM_BACKEND
    g_photo_preview_ref = {};
#endif
    if (!MikuPan_HasPhotoPreviewTexture(width, height))
    {
        if (g_photo_preview_texture.id != 0)
        {
            MikuPan_GPUReleaseTexture(g_photo_preview_texture.id);
        }

        g_photo_preview_texture.id = MikuPan_GPUCreateTextureRGBA8(
            width, height, rgba, width * 4, 0, 0);
        g_photo_preview_texture.width = width;
        g_photo_preview_texture.height = height;
        g_photo_preview_texture.tex0 = 0;
        g_photo_preview_texture.hash = 0;

        g_photo_debug.texture_valid = 1;
        g_photo_debug.texture_id = g_photo_preview_texture.id;
        g_photo_debug.texture_width = width;
        g_photo_debug.texture_height = height;
        g_photo_debug.texture_update_count++;
        return;
    }

    MikuPan_GPUUploadTextureRGBA8(
        g_photo_preview_texture.id, width, height, rgba, width * 4);

    g_photo_debug.texture_valid = 1;
    g_photo_debug.texture_id = g_photo_preview_texture.id;
    g_photo_debug.texture_width = width;
    g_photo_debug.texture_height = height;
    g_photo_debug.texture_update_count++;
}


int MikuPan_UpdatePhotoBasePreviewTextureRGBA(int width, int height,
                                              const unsigned char *rgba)
{
    if (width <= 0 || height <= 0 || rgba == NULL)
    {
        return 0;
    }

    if (g_photo_base_preview_texture.id == 0 ||
        g_photo_base_preview_texture.width != width ||
        g_photo_base_preview_texture.height != height)
    {
        if (g_photo_base_preview_texture.id != 0)
        {
            MikuPan_GPUReleaseTexture(g_photo_base_preview_texture.id);
        }

        g_photo_base_preview_texture.id = MikuPan_GPUCreateTextureRGBA8(
            width, height, rgba, width * 4, 0, 0);
        g_photo_base_preview_texture.width = width;
        g_photo_base_preview_texture.height = height;
        g_photo_base_preview_texture.tex0 = 0;
        g_photo_base_preview_texture.hash = 0;
        return g_photo_base_preview_texture.id != 0;
    }

    MikuPan_GPUUploadTextureRGBA8(
        g_photo_base_preview_texture.id, width, height, rgba, width * 4);
    return 1;
}

void MikuPan_UpdatePhotoNegativeSourceTextureRGBA(int width, int height,
                                                  const unsigned char *rgba)
{
    if (width <= 0 || height <= 0 || rgba == NULL)
    {
        return;
    }

    if (g_photo_negative_source_texture.id == 0 ||
        g_photo_negative_source_texture.width != width ||
        g_photo_negative_source_texture.height != height)
    {
        if (g_photo_negative_source_texture.id != 0)
        {
            MikuPan_GPUReleaseTexture(g_photo_negative_source_texture.id);
        }

        g_photo_negative_source_texture.id = MikuPan_GPUCreateTextureRGBA8(
            width, height, rgba, width * 4, 0, 0);
        g_photo_negative_source_texture.width = width;
        g_photo_negative_source_texture.height = height;
        g_photo_negative_source_texture.tex0 = 0;
        g_photo_negative_source_texture.hash = 0;

        g_photo_debug.negative_source_texture_valid = 1;
        g_photo_debug.negative_source_texture_id =
            g_photo_negative_source_texture.id;
        g_photo_debug.negative_source_texture_width = width;
        g_photo_debug.negative_source_texture_height = height;
        g_photo_debug.negative_source_texture_update_count++;
        return;
    }

    MikuPan_GPUUploadTextureRGBA8(
        g_photo_negative_source_texture.id, width, height, rgba, width * 4);

    g_photo_debug.negative_source_texture_valid = 1;
    g_photo_debug.negative_source_texture_id = g_photo_negative_source_texture.id;
    g_photo_debug.negative_source_texture_width = width;
    g_photo_debug.negative_source_texture_height = height;
    g_photo_debug.negative_source_texture_update_count++;
}

void MikuPan_QueuePhotoPreviewTexture(int x, int y, int w, int h,
                                      u_char alpha)
{
    if (PhotoPreview().id == 0 || w <= 0 || h <= 0)
    {
        return;
    }

    g_photo_preview_x = x;
    g_photo_preview_y = y;
    g_photo_preview_w = w;
    g_photo_preview_h = h;
    g_photo_preview_alpha = alpha;
    g_photo_preview_queued = 1;

    g_photo_debug.queued = 1;
    g_photo_debug.queue_count++;
    g_photo_debug.queue_x = x;
    g_photo_debug.queue_y = y;
    g_photo_debug.queue_w = w;
    g_photo_debug.queue_h = h;
    g_photo_debug.queue_alpha = alpha;
}

void MikuPan_SetPhotoPreviewOverlayActiveForFrame(int x, int y, int w, int h,
                                                  u_char alpha)
{
    if (w <= 0 || h <= 0)
    {
        return;
    }

    g_photo_preview_x = x;
    g_photo_preview_y = y;
    g_photo_preview_w = w;
    g_photo_preview_h = h;
    g_photo_preview_alpha = alpha;

    g_photo_debug.effect_overlay_active = 1;
    g_photo_debug.effect_overlay_count++;
    g_photo_debug.queue_x = x;
    g_photo_debug.queue_y = y;
    g_photo_debug.queue_w = w;
    g_photo_debug.queue_h = h;
    g_photo_debug.queue_alpha = alpha;
}

void MikuPan_SetPhotoBasePreviewOverlayActiveForFrame(int x, int y, int w, int h,
                                                      u_char alpha)
{
    if (g_photo_base_preview_texture.id == 0 || w <= 0 || h <= 0)
    {
        return;
    }

    g_photo_base_preview_x = x;
    g_photo_base_preview_y = y;
    g_photo_base_preview_w = w;
    g_photo_base_preview_h = h;
    g_photo_base_preview_alpha = alpha;
    g_photo_base_preview_active = 1;
}

void MikuPan_ClearPhotoBasePreviewOverlay(void)
{
    g_photo_base_preview_active = 0;
    g_photo_base_preview_drawn_in_game = 0;
}

void MikuPan_SetPhotoNegativeOverlayActiveForFrame(int x, int y, int w, int h,
                                                   float strength)
{
    if (w <= 0 || h <= 0)
    {
        return;
    }

    g_photo_debug.negative_overlay_active = 1;
    g_photo_debug.negative_overlay_count++;
    g_photo_debug.negative_x = x;
    g_photo_debug.negative_y = y;
    g_photo_debug.negative_w = w;
    g_photo_debug.negative_h = h;
    g_photo_debug.negative_strength = strength;
}

void MikuPan_SetScreenNegativeOverlayActiveForFrame(float r, float g, float b,
                                                    float strength)
{
    if (strength <= 0.0f)
    {
        return;
    }

    if (strength > 1.0f)
    {
        strength = 1.0f;
    }

    g_photo_debug.screen_negative_overlay_active = 1;
    g_photo_debug.screen_negative_overlay_count++;
    g_photo_debug.screen_negative_r = r;
    g_photo_debug.screen_negative_g = g;
    g_photo_debug.screen_negative_b = b;
    g_photo_debug.screen_negative_strength = strength;
}

void MikuPan_ClearScreenNegativeOverlay(void)
{
    g_photo_debug.screen_negative_overlay_active = 0;
    g_photo_debug.screen_negative_strength = 0.0f;
}

void MikuPan_ClearPhotoPreviewOverlay(void)
{
    g_photo_preview_queued = 0;
    g_photo_preview_negative_strength = 0.0f;
    g_photo_debug.queued = 0;
    g_photo_debug.effect_overlay_active = 0;
    g_photo_debug.effect_overlay_drawn_in_game = 0;
    g_photo_debug.negative_overlay_drawn_in_game = 0;
}

void MikuPan_ClearPhotoNegativeOverlay(void)
{
    g_photo_debug.negative_overlay_active = 0;
    g_photo_debug.negative_strength = 0.0f;
}

static void MikuPan_RenderPhotoTextureInfo(const MikuPan_TextureInfo *texture_info,
                                             int x, int y, int w, int h,
                                             u_char alpha,
                                             float negative_strength)
{
    if (texture_info == NULL || texture_info->id == 0 || w <= 0 || h <= 0)
    {
        return;
    }

    MikuPan_FlushTexturedSpriteBatch();

    float tl[4] = {0};
    float br[4] = {0};
    float render_w;
    float render_h;
    MikuPan_GetFrameRenderResolution(&render_w, &render_h);
    MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio(
        tl, render_w, render_h, (float)x, (float)y);
    MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio(
        br, render_w, render_h, (float)(x + w), (float)(y + h));

    const float a = MikuPan_ConvertScaleColor(alpha);
    const float verts[6][12] = {
        {0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, a, tl[0], tl[1], 0.0f, 1.0f},
        {0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, a, tl[0], br[1], 0.0f, 1.0f},
        {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, a, br[0], tl[1], 0.0f, 1.0f},
        {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, a, br[0], tl[1], 0.0f, 1.0f},
        {0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, a, tl[0], br[1], 0.0f, 1.0f},
        {1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, a, br[0], br[1], 0.0f, 1.0f},
    };

    MikuPan_SetCurrentShaderProgram(SPRITE_SHADER);
    MikuPan_SetUniform1iToCurrentShader(0, "uTexture");
    MikuPan_SetUniform1fToCurrentShader(negative_strength,
                                        "uPhotoNegativeStrength");
    MikuPan_SetRenderState2D();

    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);
    MikuPan_BindVAO(pipeline->vao);
    MikuPan_BindTexture2DCached(texture_info->id);
    MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id,
                             (GLsizeiptr)sizeof(verts), verts);

#ifdef MIKUPAN_USE_GXM_BACKEND
    const bool ordinary = texture_info == &PhotoPreview() && !g_photo_base_preview_active &&
                          negative_strength == 0.0f && alpha == 0x80;
    MikuPan_VitaGpuDrawPhotoPreview(texture_info->id,
        ordinary ? MikuPan_PhotoReviewBlackSerial() : 0, &verts[0][0]);
#else
    MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, 6);
#endif
    MikuPan_PerfDrawCall();

    if (negative_strength != 0.0f)
    {
        MikuPan_SetUniform1fToCurrentShader(0.0f, "uPhotoNegativeStrength");
    }
}

// The review shows the negative of the whole picture around the photo. That
// negative only exists in the final postprocess pass, so a copy of the scene
// lacks it. Fade the two images that made up the last review frame instead:
// both cover the full screen shape at the resolution the review used.
int MikuPan_RenderPhotoReviewFade(int x, int y, int w, int h, u_char alpha)
{
    const unsigned int negative = g_photo_debug.negative_source_texture_id;
    const unsigned int photo = PhotoPreview().id;
    if (negative == 0 || photo == 0 || w <= 0 || h <= 0)
        return 0;
    if (alpha == 0)
        return 1;

    float render_w, render_h, tl[2], br[2];
    MikuPan_GetFrameRenderResolution(&render_w, &render_h);
    MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio(
        tl, render_w, render_h, (float)x, (float)y);
    MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio(
        br, render_w, render_h, (float)(x + w), (float)(y + h));

    const float a = MikuPan_ConvertScaleColor(alpha);
    float verts[5][6][12];
    auto quad = [a](float (*v)[12], float x0, float y0, float x1, float y1, bool screen_uv) {
        static const int corners[6] = {0, 2, 1, 1, 2, 3};
        for (int i = 0; i < 6; ++i)
        {
            const bool right = corners[i] & 1, bottom = corners[i] & 2;
            const float px = right ? x1 : x0, py = bottom ? y1 : y0;
            const float u = screen_uv ? (px + 1.0f) * 0.5f : (right ? 1.0f : 0.0f);
            const float t = screen_uv ? (1.0f - py) * 0.5f : (bottom ? 1.0f : 0.0f);
            const float vertex[12] = {u, t, 0, 0, 1, 1, 1, a, px, py, 0, 1};
            memcpy(v[i], vertex, sizeof(vertex));
        }
    };
    quad(verts[0], -1.0f, 1.0f, 1.0f, tl[1], true);
    quad(verts[1], -1.0f, br[1], 1.0f, -1.0f, true);
    quad(verts[2], -1.0f, tl[1], tl[0], br[1], true);
    quad(verts[3], br[0], tl[1], 1.0f, br[1], true);
    quad(verts[4], tl[0], tl[1], br[0], br[1], false);

    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_SetCurrentShaderProgram(SPRITE_SHADER);
    MikuPan_SetUniform1iToCurrentShader(0, "uTexture");
    MikuPan_SetRenderState2D();
    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);
    MikuPan_BindVAO(pipeline->vao);
    MikuPan_ActiveTextureCached(GL_TEXTURE0);

    MikuPan_BindTexture2DCached(negative);
    MikuPan_SetUniform1fToCurrentShader(1.0f, "uPhotoNegativeStrength");
    MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id,
                             (GLsizeiptr)sizeof(verts[0]) * 4, &verts[0][0][0]);
    MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, 4 * 6);
    MikuPan_PerfDrawCall();

    MikuPan_BindTexture2DCached(photo);
    MikuPan_SetUniform1fToCurrentShader(0.0f, "uPhotoNegativeStrength");
    MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id,
                             (GLsizeiptr)sizeof(verts[4]), &verts[4][0][0]);
    MikuPan_TimedDrawArrays(GL_TRIANGLES, 0, 6);
    MikuPan_PerfDrawCall();
    return 1;
}

static void MikuPan_RenderPhotoBasePreviewTexture(int x, int y, int w, int h,
                                                  u_char alpha)
{
    MikuPan_RenderPhotoTextureInfo(
        &g_photo_base_preview_texture, x, y, w, h, alpha, 0.0f);
}

void MikuPan_RenderPhotoPreviewTexture(int x, int y, int w, int h,
                                       u_char alpha)
{
    if (PhotoPreview().id == 0 || w <= 0 || h <= 0)
    {
        return;
    }

    MikuPan_RenderPhotoTextureInfo(
        &PhotoPreview(),
        x, y, w, h, alpha, g_photo_preview_negative_strength);

    g_photo_preview_negative_strength = 0.0f;
    MikuPan_SetUniform1fToCurrentShader(0.0f, "uPhotoNegativeStrength");

    g_photo_debug.last_draw_valid = 1;
    g_photo_debug.draw_count++;
    g_photo_debug.draw_x = x;
    g_photo_debug.draw_y = y;
    g_photo_debug.draw_w = w;
    g_photo_debug.draw_h = h;
    g_photo_debug.draw_alpha = alpha;
}

int MikuPan_RenderPhotoPreviewOverlayForFrame(void)
{
    int rendered = 0;

    if (g_photo_base_preview_active &&
        g_photo_base_preview_texture.id != 0 &&
        g_photo_base_preview_w > 0 &&
        g_photo_base_preview_h > 0)
    {
        MikuPan_RenderPhotoBasePreviewTexture(
            g_photo_base_preview_x,
            g_photo_base_preview_y,
            g_photo_base_preview_w,
            g_photo_base_preview_h,
            g_photo_base_preview_alpha);

        g_photo_base_preview_drawn_in_game = 1;
        rendered = 1;
    }

    if (g_photo_debug.effect_overlay_active &&
        PhotoPreview().id != 0 &&
        g_photo_preview_w > 0 &&
        g_photo_preview_h > 0)
    {
        MikuPan_RenderPhotoPreviewTexture(
            g_photo_preview_x,
            g_photo_preview_y,
            g_photo_preview_w,
            g_photo_preview_h,
            g_photo_preview_alpha);

        g_photo_debug.effect_overlay_drawn_in_game = 1;
        g_photo_debug.effect_overlay_in_game_count++;
        rendered = 1;
    }

    return rendered;
}

int MikuPan_RenderPhotoNegativePreviewOverlayForFrame(void)
{
    /*
     * The photo negative is an outside-the-photo full-frame effect. It cannot
     * be represented by drawing the captured photo texture again, because that
     * targets the exclusion rect. The final postprocess pass consumes
     * negative_overlay_active/negative_strength and applies the effect to the
     * composed framebuffer outside negative_x/y/w/h.
     */
    return 0;
}

static void MikuPan_RenderPhotoDebugRect(int x, int y, int w, int h,
                                         float r, float g, float b, float a)
{
    float tl[4] = {0};
    float br[4] = {0};

    if (w <= 0 || h <= 0)
    {
        return;
    }

    float render_w;
    float render_h;
    MikuPan_GetFrameRenderResolution(&render_w, &render_h);
    MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio(
        tl, render_w, render_h, (float)x, (float)y);
    MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio(
        br, render_w, render_h, (float)(x + w), (float)(y + h));

    const float verts[4][8] = {
        {r, g, b, a, tl[0], tl[1], 0.0f, 1.0f},
        {r, g, b, a, tl[0], br[1], 0.0f, 1.0f},
        {r, g, b, a, br[0], tl[1], 0.0f, 1.0f},
        {r, g, b, a, br[0], br[1], 0.0f, 1.0f},
    };

    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_SetCurrentShaderProgram(UNTEXTURED_COLOURED_SPRITE_SHADER);
    MikuPan_SetRenderState2D();

    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(COLOUR4_POSITION4);
    MikuPan_BindVAO(pipeline->vao);
    MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id,
                             (GLsizeiptr)sizeof(verts), verts);

    MikuPan_TimedDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    MikuPan_PerfDrawCall();
}

static int MikuPan_GetPhotoPreviewDebugRect(int *x, int *y, int *w, int *h)
{
    if (g_photo_preview_w > 0 && g_photo_preview_h > 0)
    {
        *x = g_photo_preview_x;
        *y = g_photo_preview_y;
        *w = g_photo_preview_w;
        *h = g_photo_preview_h;
        return 1;
    }

    if (g_photo_debug.last_draw_valid &&
        g_photo_debug.draw_w > 0 &&
        g_photo_debug.draw_h > 0)
    {
        *x = g_photo_debug.draw_x;
        *y = g_photo_debug.draw_y;
        *w = g_photo_debug.draw_w;
        *h = g_photo_debug.draw_h;
        return 1;
    }

    return 0;
}

static int MikuPan_GetPhotoNegativeDebugRect(int *x, int *y, int *w, int *h)
{
    if (g_photo_debug.negative_w > 0 && g_photo_debug.negative_h > 0)
    {
        *x = g_photo_debug.negative_x;
        *y = g_photo_debug.negative_y;
        *w = g_photo_debug.negative_w;
        *h = g_photo_debug.negative_h;
        return 1;
    }

    return MikuPan_GetPhotoPreviewDebugRect(x, y, w, h);
}

static void MikuPan_RenderPhotoDebugTargetRect(void)
{
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    g_photo_debug.target_rect_drawn = 0;

    if (!g_photo_debug.target_rect_enabled ||
        !MikuPan_GetPhotoPreviewDebugRect(&x, &y, &w, &h))
    {
        return;
    }

    MikuPan_RenderPhotoDebugRect(x, y, w, h, 1.0f, 0.0f, 1.0f, 0.22f);
    g_photo_debug.target_rect_drawn = 1;
}

static void MikuPan_RenderPhotoNegativeDebugLayer(void)
{
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    g_photo_debug.negative_debug_layer_drawn = 0;

    if (!g_photo_debug.negative_debug_layer_enabled ||
        !MikuPan_GetPhotoNegativeDebugRect(&x, &y, &w, &h))
    {
        return;
    }

    MikuPan_RenderPhotoDebugRect(0, 0, 640, y, 0.0f, 0.85f, 1.0f, 0.22f);
    MikuPan_RenderPhotoDebugRect(0, y + h, 640, 448 - (y + h),
                                 0.0f, 0.85f, 1.0f, 0.22f);
    MikuPan_RenderPhotoDebugRect(0, y, x, h, 0.0f, 0.85f, 1.0f, 0.22f);
    MikuPan_RenderPhotoDebugRect(x + w, y, 640 - (x + w), h,
                                 0.0f, 0.85f, 1.0f, 0.22f);
    g_photo_debug.negative_debug_layer_drawn = 1;
    g_photo_debug.negative_debug_layer_count++;
}

static void MikuPan_RenderPhotoPreviewFrameBorder(int enabled)
{
    const int border = 6;
    const float r = 0xcf / 255.0f;
    const float g = 0xbd / 255.0f;
    const float b = 0xa1 / 255.0f;

    if (!enabled ||
        PhotoPreview().id == 0 ||
        g_photo_preview_w <= 0 ||
        g_photo_preview_h <= 0)
    {
        return;
    }

    MikuPan_RenderPhotoDebugRect(
        g_photo_preview_x - border,
        g_photo_preview_y - border,
        g_photo_preview_w + border * 2,
        border,
        r, g, b, 1.0f);
    MikuPan_RenderPhotoDebugRect(
        g_photo_preview_x - border,
        g_photo_preview_y + g_photo_preview_h,
        g_photo_preview_w + border * 2,
        border,
        r, g, b, 1.0f);
    MikuPan_RenderPhotoDebugRect(
        g_photo_preview_x - border,
        g_photo_preview_y,
        border,
        g_photo_preview_h,
        r, g, b, 1.0f);
    MikuPan_RenderPhotoDebugRect(
        g_photo_preview_x + g_photo_preview_w,
        g_photo_preview_y,
        border,
        g_photo_preview_h,
        r, g, b, 1.0f);
}

void MikuPan_RenderQueuedPhotoPreviewTexture(void)
{
    int rendered_preview = 0;
    int base_context =
        g_photo_base_preview_active || g_photo_base_preview_drawn_in_game;
    int preview_context =
        base_context || g_photo_preview_queued ||
        g_photo_debug.effect_overlay_active ||
        g_photo_debug.effect_overlay_drawn_in_game;

    if (base_context &&
        g_photo_base_preview_texture.id != 0 &&
        g_photo_base_preview_w > 0 &&
        g_photo_base_preview_h > 0)
    {
        MikuPan_RenderPhotoBasePreviewTexture(
            g_photo_base_preview_x,
            g_photo_base_preview_y,
            g_photo_base_preview_w,
            g_photo_base_preview_h,
            g_photo_base_preview_alpha);
    }

    if (g_photo_preview_queued &&
        !g_photo_debug.effect_overlay_drawn_in_game)
    {
        g_photo_preview_queued = 0;
        g_photo_debug.queued = 0;
        MikuPan_RenderPhotoPreviewTexture(
            g_photo_preview_x,
            g_photo_preview_y,
            g_photo_preview_w,
            g_photo_preview_h,
            g_photo_preview_alpha);
        rendered_preview = 1;
    }
    else if (g_photo_preview_queued)
    {
        g_photo_preview_queued = 0;
        g_photo_debug.queued = 0;
    }

    if (!rendered_preview &&
        !g_photo_debug.force_negative_preview_enabled &&
        preview_context &&
        PhotoPreview().id != 0 &&
        g_photo_preview_w > 0 &&
        g_photo_preview_h > 0)
    {
        MikuPan_RenderPhotoPreviewTexture(
            g_photo_preview_x,
            g_photo_preview_y,
            g_photo_preview_w,
            g_photo_preview_h,
            g_photo_preview_alpha);
    }

    MikuPan_RenderPhotoPreviewFrameBorder(preview_context || rendered_preview);
    MikuPan_RenderPhotoNegativeDebugLayer();
    MikuPan_RenderPhotoDebugTargetRect();
    MikuPan_DiscardPhotoPreviewQueue();
}

void MikuPan_DiscardPhotoPreviewQueue(void)
{
    g_photo_preview_queued = 0;
    g_photo_debug.queued = 0;
    MikuPan_ClearPhotoBasePreviewOverlay();
    g_photo_debug.effect_overlay_active = 0;
    g_photo_debug.effect_overlay_drawn_in_game = 0;
    g_photo_debug.negative_overlay_drawn_in_game = 0;
    MikuPan_ClearScreenNegativeOverlay();
}

void MikuPan_DeleteTexture(MikuPan_TextureInfo *texture_info)
{
    if (texture_info == NULL)
    {
        return;
    }

    for (int i = 0; i < 6; i++)
    {
        if (fnt_texture[i] != NULL && fnt_texture[i]->id == texture_info->id)
        {
            return;
        }
    }

    MikuPan_GPUReleaseTexture(texture_info->id);
    free(texture_info);
}

MIKUPAN_NAMESPACE_END
