/* Offline Cg -> GXP compiler for Fatal Frame PS Vita shaders.
 * Runs in an isolated Vita3K copy (never shipped with the game) using
 * VitaShaRK / SceShaccCg and emits ux0:data/MikuPan/shaders/*.gxp. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <vitashark.h>

static FILE *g_log = NULL;

static void log_line(const char *fmt, ...)
{
    va_list ap;
    char buf[2048];
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (g_log)
    {
        fprintf(g_log, "%s\n", buf);
        fflush(g_log);
    }
    printf("%s\n", buf);
    fflush(stdout);
}

static char *read_file(const char *path, uint32_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0)
    {
        fclose(f);
        return NULL;
    }
    char *data = (char *)malloc((size_t)n + 1);
    if (!data)
    {
        fclose(f);
        return NULL;
    }
    if (fread(data, 1, (size_t)n, f) != (size_t)n)
    {
        free(data);
        fclose(f);
        return NULL;
    }
    fclose(f);
    data[n] = '\0';
    *size = (uint32_t)n;
    return data;
}

static int compile_one(const char *name, shark_type type)
{
    char src_path[128];
    snprintf(src_path, sizeof(src_path), "app0:shaders/%s.cg", name);
    uint32_t size = 0;
    char *src = read_file(src_path, &size);
    if (!src)
    {
        log_line("FAIL read %s", src_path);
        return 0;
    }

    SceGxmProgram *p = shark_compile_shader(src, &size, type);
    const SceShaccCgCompileOutput *out = shark_get_internal_compile_output();
    if (!p || !out || out->programSize == 0)
    {
        log_line("FAIL compile %s diagnostics=%d", name, out ? out->diagnosticCount : -1);
        if (out)
        {
            for (int i = 0; i < out->diagnosticCount; ++i)
            {
                const SceShaccCgSourceLocation *loc = out->diagnostics[i].location;
                log_line("  diag[%d] L%u:%u: %s", out->diagnostics[i].level,
                         loc ? loc->lineNumber : 0u, loc ? loc->columnNumber : 0u,
                         out->diagnostics[i].message ? out->diagnostics[i].message : "(null)");
            }
        }
        free(src);
        return 0;
    }

    int disc = (type == SHARK_FRAGMENT_SHADER)
                   ? sceGxmProgramIsDiscardUsed((const SceGxmProgram *)out->programData)
                   : 0;
    char out_path[128];
    snprintf(out_path, sizeof(out_path), "ux0:data/MikuPan/shaders/%s.gxp", name);
    sceIoRemove(out_path);
    FILE *f = fopen(out_path, "wb");
    if (!f)
    {
        log_line("FAIL write %s", out_path);
        free(src);
        return 0;
    }
    fwrite(out->programData, 1, out->programSize, f);
    fclose(f);
    log_line("OK %-22s bytes=%u discard=%d", name, out->programSize, disc);
    free(src);
    return 1;
}

typedef struct {
    const char *name;
    shark_type type;
} ShaderSpec;

static const ShaderSpec kShaders[] = {
    {"clear_v",              SHARK_VERTEX_SHADER},
    {"clear_f",              SHARK_FRAGMENT_SHADER},
    {"sprite_v",             SHARK_VERTEX_SHADER},
    {"sprite_fast_f",        SHARK_FRAGMENT_SHADER},
    {"sprite_f",             SHARK_FRAGMENT_SHADER},
    {"sprite_alpha_f",       SHARK_FRAGMENT_SHADER},
    {"hall_blur_pair_f", SHARK_FRAGMENT_SHADER},
    {"heat_ghost_f",         SHARK_FRAGMENT_SHADER},
    {"heat_haze_f",          SHARK_FRAGMENT_SHADER},
    {"finder_blur_f",        SHARK_FRAGMENT_SHADER},
    {"finder_blur_prefilter_f", SHARK_FRAGMENT_SHADER},
    {"finder_blur_composite_f", SHARK_FRAGMENT_SHADER},
    {"finder_dither_boost_f",   SHARK_FRAGMENT_SHADER},
    {"untex_v",              SHARK_VERTEX_SHADER},
    {"untex_f",              SHARK_FRAGMENT_SHADER},
    {"bbox_v",               SHARK_VERTEX_SHADER},
    {"mesh_0x2_v",           SHARK_VERTEX_SHADER},
    {"mesh_0xA_v",           SHARK_VERTEX_SHADER},
    {"mesh_0x12_v",          SHARK_VERTEX_SHADER},
    {"mesh_opaque_fast_f",   SHARK_FRAGMENT_SHADER},
    {"mesh_opaque_spot1_f",  SHARK_FRAGMENT_SHADER},
    {"mesh_opaque_spot_f",   SHARK_FRAGMENT_SHADER},
    {"mesh_opaque_f",        SHARK_FRAGMENT_SHADER},
    {"mesh_cutout_fast_f",   SHARK_FRAGMENT_SHADER},
    {"mesh_cutout_spot1_f",  SHARK_FRAGMENT_SHADER},
    {"mesh_cutout_spot_f",   SHARK_FRAGMENT_SHADER},
    {"mesh_cutout_f",        SHARK_FRAGMENT_SHADER},
    {"mesh_shadow_caster_f", SHARK_FRAGMENT_SHADER},
    {"mesh_mirror_f",        SHARK_FRAGMENT_SHADER},
    {"shadow_sil_v",         SHARK_VERTEX_SHADER},
    {"shadow_sil_f",         SHARK_FRAGMENT_SHADER},
    {"shadow_recv_v",        SHARK_VERTEX_SHADER},
    {"shadow_recv_f",        SHARK_FRAGMENT_SHADER},
    {"postprocess_fast_f",   SHARK_FRAGMENT_SHADER},
    {"mesh_opaque_spot2_f",  SHARK_FRAGMENT_SHADER},
    {"mesh_cutout_spot2_f",  SHARK_FRAGMENT_SHADER},
    {"sprite_cutout_f",      SHARK_FRAGMENT_SHADER},
    {"postprocess_negative_f", SHARK_FRAGMENT_SHADER},
    {"postprocess_band_f",   SHARK_FRAGMENT_SHADER},
    {"untex_positive_f", SHARK_FRAGMENT_SHADER},
    {"postprocess_invert128_f", SHARK_FRAGMENT_SHADER},
    {"heat_deform_color_f", SHARK_FRAGMENT_SHADER},
    {"heat_particle_color_f", SHARK_FRAGMENT_SHADER},
    {"heat_pair_f", SHARK_FRAGMENT_SHADER},
    {"mesh_0x12_amb_v", SHARK_VERTEX_SHADER},
    {"mesh_0x2_par_v", SHARK_VERTEX_SHADER},
    {"mesh_0xA_par_v", SHARK_VERTEX_SHADER},
    {"mesh_0x12_par_v", SHARK_VERTEX_SHADER},
    {"mesh_0x2_parflat_v", SHARK_VERTEX_SHADER},
    {"mesh_0xA_parflat_v", SHARK_VERTEX_SHADER},
    {"mesh_0x12_parflat_v", SHARK_VERTEX_SHADER},
    {"mesh_0x2_diff_v", SHARK_VERTEX_SHADER},
    {"mesh_0xA_diff_v", SHARK_VERTEX_SHADER},
    {"mesh_0x12_diff_v", SHARK_VERTEX_SHADER},
    {"mesh_0x2_diffflat_v", SHARK_VERTEX_SHADER},
    {"mesh_0xA_diffflat_v", SHARK_VERTEX_SHADER},
    {"mesh_0x12_diffflat_v", SHARK_VERTEX_SHADER},
    {"mesh_opaque_spot1du_f", SHARK_FRAGMENT_SHADER},
    {"mesh_cutout_spot1du_f", SHARK_FRAGMENT_SHADER},
    {"mesh_opaque_spot2du_f_t1", SHARK_FRAGMENT_SHADER},
    {"mesh_cutout_spot2du_f_t1", SHARK_FRAGMENT_SHADER},
    {"mesh_opaque_fast_f_t2", SHARK_FRAGMENT_SHADER},
    {"mesh_cutout_fast_f_t2", SHARK_FRAGMENT_SHADER},
    {"mesh_opaque_fast_tex0_f", SHARK_FRAGMENT_SHADER},
    {"mesh_cutout_fast_tex0_f", SHARK_FRAGMENT_SHADER},
    {"mesh_opaque_spot2du_f", SHARK_FRAGMENT_SHADER},
    {"mesh_cutout_spot2du_f", SHARK_FRAGMENT_SHADER},
    {"mesh_opaque_spot2su_f", SHARK_FRAGMENT_SHADER},
    {"mesh_cutout_spot2su_f", SHARK_FRAGMENT_SHADER},
    {"postprocess_f",        SHARK_FRAGMENT_SHADER},
    {"mesh_opaque_spot3du_f", SHARK_FRAGMENT_SHADER},
    {"mesh_cutout_spot3du_f", SHARK_FRAGMENT_SHADER},
    {"mesh_opaque_spot3su_f", SHARK_FRAGMENT_SHADER},
    {"mesh_cutout_spot3su_f", SHARK_FRAGMENT_SHADER},
    {"postprocess_grade_f",  SHARK_FRAGMENT_SHADER},
    {"movie_yuv_f",          SHARK_FRAGMENT_SHADER},
    {"mesh_0x2_skin_v",      SHARK_VERTEX_SHADER},
    {"mesh_0xA_skin_v",      SHARK_VERTEX_SHADER},
    {"mesh_0x2_skin_par_v",  SHARK_VERTEX_SHADER},
    {"mesh_0xA_skin_par_v",  SHARK_VERTEX_SHADER},
};

int main(void)
{
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/MikuPan", 0777);
    sceIoMkdir("ux0:data/MikuPan/shaders", 0777);
    g_log = fopen("ux0:data/MikuPan/shadertool.log", "w");
    log_line("ffv_shadertool start");

    int rc = shark_init_simple(NULL);
    if (rc < 0)
        rc = shark_init("ur0:data/external/libshacccg.suprx");
    if (rc < 0)
        rc = shark_init("ur0:data/libshacccg.suprx");
    log_line("shark_init rc=%d version=%s", rc,
             sceShaccCgGetVersionString ? sceShaccCgGetVersionString() : "(none)");

    int ok = 0;
    const int total = (int)(sizeof(kShaders) / sizeof(kShaders[0]));
    if (rc >= 0)
    {
        for (int i = 0; i < total; ++i)
            ok += compile_one(kShaders[i].name, kShaders[i].type);
    }

    log_line("ffv_shadertool done ok=%d/%d", ok, total);
    if (g_log)
        fclose(g_log);
    sceKernelExitProcess(0);
    return 0;
}
