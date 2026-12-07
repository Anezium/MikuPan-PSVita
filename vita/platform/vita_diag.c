#include "vita_diag.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __vita__
#include "mikupan/io/mikupan_vita_paths.h"
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#endif

static char g_last_marker[64] = "boot";
static volatile uint32_t g_marker_seq = 0;
static volatile int g_watchdog_running = 0;
static volatile int g_watchdog_armed = 1;
static FILE *g_log_file = NULL;

#ifdef __vita__
static SceUID g_watchdog_tid = -1;
static const char *kVitaRoot = MIKUPAN_VITA_DATA_ROOT;
static const char *kVitaLogsDir = "ux0:data/MikuPan/logs";
static const char *kVitaBootLog = "ux0:data/MikuPan/logs/boot.log";
static const char *kVitaWatchdogLog = "ux0:data/MikuPan/logs/watchdog.txt";
static const char *kVitaStartupTxt = "ux0:data/MikuPan/config/startup.txt";
/* Its presence turns on the boot self-tests (ILP32 contract tests, FFmpeg
 * MPEG-2 probe, 16 MiB storage read benchmark) that normal boots skip. */
static const char *kVitaDiagFlag = "ux0:data/MikuPan/run_diag.flag";

static int WatchdogThread(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    uint32_t prev_seq = g_marker_seq;
    int stagnant_s = 0;
    int stall_reported = 0;
    int elapsed_s = 0;

    while (g_watchdog_running)
    {
        SceUID fd = sceIoOpen(kVitaWatchdogLog,
                              SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
        if (fd >= 0)
        {
            char line[192];
            uint32_t cur_seq = g_marker_seq;
            if (cur_seq != prev_seq)
            {
                prev_seq = cur_seq;
                stagnant_s = 0;
                stall_reported = 0;
            }
            else if (g_watchdog_armed)
            {
                stagnant_s += 2;
            }

            int n = snprintf(line, sizeof(line), "t=%d last_marker=%s armed=%d\n",
                             elapsed_s, g_last_marker, (int)g_watchdog_armed);
            if (n > 0)
                sceIoWrite(fd, line, (SceSize)n);

            if (g_watchdog_armed && stagnant_s >= 10 && !stall_reported)
            {
                n = snprintf(line, sizeof(line), "stall after %s\n", g_last_marker);
                if (n > 0)
                    sceIoWrite(fd, line, (SceSize)n);
                stall_reported = 1;
            }
            sceIoClose(fd);
        }

        for (int i = 0; i < 20 && g_watchdog_running; ++i)
            sceKernelDelayThread(100 * 1000);
        elapsed_s += 2;
    }
    return 0;
}
#endif

const char *MikuPan_DiagDataRoot(void)
{
#ifdef __vita__
    return kVitaRoot;
#else
    return ".";
#endif
}

void MikuPan_DiagInit(void)
{
#ifdef __vita__
    sceIoMkdir(kVitaRoot, 0777);
    sceIoMkdir(kVitaLogsDir, 0777);

    /* Truncate boot & watchdog logs for fresh launch; writes use append-per-line
     * so logs survive both crashes and PS Vita suspend/resume FD invalidation. */
    SceUID bfd = sceIoOpen(kVitaBootLog,
                           SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (bfd >= 0)
        sceIoClose(bfd);

    MikuPan_VitaMigrateUserData(MIKUPAN_VITA_LEGACY_ROOT, kVitaRoot);
    sceIoMkdir(MIKUPAN_VITA_DATA_ROOT "/config", 0777);
    sceIoMkdir(MIKUPAN_VITA_DATA_ROOT "/game", 0777);

    g_log_file = NULL;
    g_watchdog_armed = 1;

    /* The watchdog appends a line to the memory card every 2 seconds, so it
     * only runs on diagnostic boots (run_diag.flag present). */
    SceIoStat diag_st;
    if (sceIoGetstat(kVitaDiagFlag, &diag_st) >= 0)
    {
        SceUID wfd = sceIoOpen(kVitaWatchdogLog,
                               SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
        if (wfd >= 0)
            sceIoClose(wfd);

        g_watchdog_running = 1;
        g_watchdog_tid = sceKernelCreateThread("ffv_watchdog", WatchdogThread,
                                               0x10000100, 0x10000, 0, 0, NULL);
        if (g_watchdog_tid >= 0)
        {
            if (sceKernelStartThread(g_watchdog_tid, 0, NULL) < 0)
            {
                sceKernelDeleteThread(g_watchdog_tid);
                g_watchdog_tid = -1;
                g_watchdog_running = 0;
            }
        }
        else
        {
            g_watchdog_running = 0;
        }
    }
    else
    {
        /* Remove any stale watchdog log from an earlier diagnostic boot. */
        sceIoRemove(kVitaWatchdogLog);
    }
#endif
    MikuPan_DiagMarker("boot");
}

void MikuPan_DiagShutdown(void)
{
#ifdef __vita__
    g_watchdog_running = 0;
    if (g_watchdog_tid >= 0)
    {
        sceKernelWaitThreadEnd(g_watchdog_tid, NULL, NULL);
        sceKernelDeleteThread(g_watchdog_tid);
        g_watchdog_tid = -1;
    }
#endif
    if (g_log_file)
    {
        fflush(g_log_file);
        fclose(g_log_file);
        g_log_file = NULL;
    }
#ifdef __vita__
    sceIoSync("ux0:", 0);
#endif
}

void MikuPan_DiagSetWatchdogArmed(int armed)
{
    g_watchdog_armed = armed ? 1 : 0;
}

void MikuPan_DiagLog(const char *fmt, ...)
{
    char buf[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    fprintf(stderr, "[FFV] %s\n", buf);
    fflush(stderr);
#ifdef __vita__
    {
        char line[800];
        int n = snprintf(line, sizeof(line), "[FFV] %s\n", buf);
        if (n > 0)
        {
            if (n >= (int)sizeof(line))
                n = (int)sizeof(line) - 1;
            SceUID fd = sceIoOpen(kVitaBootLog,
                                  SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
            if (fd >= 0)
            {
                sceIoWrite(fd, line, (SceSize)n);
                sceIoClose(fd);
            }
        }
    }
#else
    if (g_log_file)
    {
        fprintf(g_log_file, "[FFV] %s\n", buf);
        fflush(g_log_file);
    }
#endif
}

void MikuPan_DiagMarker(const char *marker)
{
    if (!marker)
        return;
    snprintf(g_last_marker, sizeof(g_last_marker), "%s", marker);
    ++g_marker_seq;
    MikuPan_DiagLog("marker=%s", marker);
#ifdef __vita__
    if (g_log_file)
        fflush(g_log_file);
#endif
}

void MikuPan_DiagLogMemoryAndClocks(const char *tag)
{
#ifdef __vita__
    SceKernelFreeMemorySizeInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    int rc = sceKernelGetFreeMemorySize(&info);
    int arm = scePowerGetArmClockFrequency();
    int bus = scePowerGetBusClockFrequency();
    int gpu = scePowerGetGpuClockFrequency();
    int xbar = scePowerGetGpuXbarClockFrequency();
    MikuPan_DiagLog(
        "mem[%s] rc=%d free_main=%u B (%.2f MiB) free_cdram=%u B (%.2f MiB) "
        "free_phycont=%u B (%.2f MiB) clocks=%d/%d/%d/%d MHz",
        tag ? tag : "?", rc,
        (unsigned)info.size_user, (double)info.size_user / (1024.0 * 1024.0),
        (unsigned)info.size_cdram, (double)info.size_cdram / (1024.0 * 1024.0),
        (unsigned)info.size_phycont, (double)info.size_phycont / (1024.0 * 1024.0),
        arm, bus, gpu, xbar);
#else
    MikuPan_DiagLog("mem[%s] host-build (no Vita kernel pools)", tag ? tag : "?");
#endif
}

static void ParseKeyValueLine(MikuPan_StartupConfig *cfg, char *line)
{
    char *eq = strchr(line, '=');
    if (!eq)
        return;
    *eq = '\0';
    char *k = line;
    char *v = eq + 1;
    while (*k == ' ' || *k == '\t') ++k;
    while (*v == ' ' || *v == '\t') ++v;
    size_t vl = strlen(v);
    while (vl > 0 && (v[vl - 1] == '\r' || v[vl - 1] == '\n' || v[vl - 1] == ' '))
        v[--vl] = '\0';

    if (strcmp(k, "gpu") == 0)
        cfg->use_gxm_presenter = (strcmp(v, "gxm") == 0 || strcmp(v, "presenter") == 0);
    else if (strcmp(k, "ilp32_tests") == 0)
        cfg->run_ilp32_tests = atoi(v) != 0;
    else if (strcmp(k, "ffmpeg_probe") == 0)
        cfg->run_ffmpeg_probe = atoi(v) != 0;
    else if (strcmp(k, "storage_probe") == 0)
        cfg->run_storage_probe = atoi(v) != 0;
    else if (strcmp(k, "census") == 0)
        cfg->enable_census = atoi(v) != 0;
    else if (strcmp(k, "audio") == 0)
        cfg->enable_audio = atoi(v) != 0;
    else if (strcmp(k, "frames") == 0)
        cfg->max_frames = atoi(v);
    else if (strcmp(k, "presenter_flips") == 0)
        cfg->presenter_flips = atoi(v);
}

void MikuPan_DiagLoadStartupConfig(MikuPan_StartupConfig *cfg, int argc, char **argv)
{
    memset(cfg, 0, sizeof(*cfg));
#ifdef __vita__
    cfg->use_gxm_presenter = 1;
    cfg->presenter_flips = 300;
    snprintf(cfg->data_dir, sizeof(cfg->data_dir), "%s", kVitaRoot);
    snprintf(cfg->census_path, sizeof(cfg->census_path), "%s/logs/census.csv", kVitaRoot);
#else
    cfg->use_gxm_presenter = 0;
    cfg->presenter_flips = 0;
    snprintf(cfg->data_dir, sizeof(cfg->data_dir), ".");
    snprintf(cfg->census_path, sizeof(cfg->census_path), "census.csv");
#endif
    /* Boot self-tests cost a 16 MiB card read plus the ILP32 and FFmpeg
     * checks; normal boots skip them unless run_diag.flag exists. startup.txt
     * keys below still override either way. */
    int run_diag = 0;
#ifdef __vita__
    {
        SceIoStat st;
        run_diag = (sceIoGetstat(kVitaDiagFlag, &st) >= 0) ? 1 : 0;
    }
#else
    run_diag = 1;
#endif
    cfg->run_ilp32_tests = run_diag;
    cfg->run_ffmpeg_probe = run_diag;
    cfg->run_storage_probe = run_diag;
    cfg->enable_census = 1;
#ifdef MIKUPAN_USE_GXM_BACKEND
    cfg->enable_audio = 1;
    cfg->max_frames = 0;
#else
    cfg->enable_audio = 0;
    cfg->max_frames = 60;
#endif

#ifdef __vita__
    SceUID fd = sceIoOpen(kVitaStartupTxt, SCE_O_RDONLY, 0);
    if (fd >= 0)
    {
        char text[2048];
        int n = sceIoRead(fd, text, sizeof(text) - 1);
        sceIoClose(fd);
        if (n > 0)
        {
            text[n] = '\0';
            char *p = text;
            while (*p)
            {
                char *nl = strchr(p, '\n');
                if (nl) *nl = '\0';
                if (p[0] != '#' && p[0] != '\0')
                    ParseKeyValueLine(cfg, p);
                if (!nl) break;
                p = nl + 1;
            }
        }
    }
#endif

    for (int i = 1; i < argc; ++i)
    {
        if (strcmp(argv[i], "--data") == 0 && i + 1 < argc)
            snprintf(cfg->data_dir, sizeof(cfg->data_dir), "%s", argv[++i]);
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
            cfg->max_frames = atoi(argv[++i]);
        else if (strcmp(argv[i], "--census") == 0 && i + 1 < argc)
        {
            cfg->enable_census = 1;
            snprintf(cfg->census_path, sizeof(cfg->census_path), "%s", argv[++i]);
        }
        else if (strcmp(argv[i], "--no-ffmpeg-probe") == 0)
            cfg->run_ffmpeg_probe = 0;
        else if (strcmp(argv[i], "--audio") == 0)
            cfg->enable_audio = 1;
    }

    MikuPan_DiagLog("startup effective: presenter=%d flips=%d diag_flag=%d ilp32=%d ffmpeg=%d storage=%d frames=%d audio=%d",
                    cfg->use_gxm_presenter, cfg->presenter_flips, run_diag, cfg->run_ilp32_tests,
                    cfg->run_ffmpeg_probe, cfg->run_storage_probe, cfg->max_frames, cfg->enable_audio);
}
