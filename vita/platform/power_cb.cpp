#include "power_cb.h"
#include "vita_diag.h"

#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#endif

static volatile uint32_t g_resume_epoch = 0;
static volatile int g_is_suspended = 0;

#ifdef __vita__
static volatile int g_cb_running = 0;
static SceUID g_cb_tid = -1;
static SceUID g_cb_id = -1;

static int PowerCallback(int notifyId, int notifyCount, int powerInfo, void *common)
{
    (void)notifyId;
    (void)notifyCount;
    (void)common;
    if (powerInfo & (SCE_POWER_CB_SYSTEM_SUSPEND | SCE_POWER_CB_APP_SUSPEND))
    {
        g_is_suspended = 1;
        MikuPan_DiagSetWatchdogArmed(0);
    }
    if (powerInfo & (SCE_POWER_CB_SYSTEM_RESUMING | SCE_POWER_CB_SYSTEM_RESUME |
                     SCE_POWER_CB_APP_RESUMING | SCE_POWER_CB_APP_RESUME |
                     SCE_POWER_CB_AFTER_SYSTEM_RESUME))
    {
        g_resume_epoch = g_resume_epoch + 1U;
        g_is_suspended = 0;
        MikuPan_DiagSetWatchdogArmed(1);
    }
    return 0;
}

static int PowerCallbackThread(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    g_cb_id = sceKernelCreateCallback("ffv_power_cb", 0, PowerCallback, NULL);
    if (g_cb_id >= 0)
        scePowerRegisterCallback(g_cb_id);

    while (g_cb_running)
        sceKernelDelayThreadCB(100 * 1000);

    if (g_cb_id >= 0)
    {
        scePowerUnregisterCallback(g_cb_id);
        sceKernelDeleteCallback(g_cb_id);
        g_cb_id = -1;
    }
    return 0;
}
#endif

void MikuPan_PowerInit(void)
{
#ifdef __vita__
    g_cb_running = 1;
    g_cb_tid = sceKernelCreateThread("ffv_power_thr", PowerCallbackThread,
                                     0x10000100, 0x10000, 0, 0, NULL);
    if (g_cb_tid >= 0)
        sceKernelStartThread(g_cb_tid, 0, NULL);
#endif
}

void MikuPan_PowerShutdown(void)
{
#ifdef __vita__
    g_cb_running = 0;
    if (g_cb_tid >= 0)
    {
        sceKernelWaitThreadEnd(g_cb_tid, NULL, NULL);
        sceKernelDeleteThread(g_cb_tid);
        g_cb_tid = -1;
    }
#endif
}

uint32_t MikuPan_PowerGetResumeEpoch(void)
{
    return g_resume_epoch;
}

int MikuPan_PowerIsSuspended(void)
{
    return g_is_suspended;
}
