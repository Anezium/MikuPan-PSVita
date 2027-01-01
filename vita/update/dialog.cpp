#include "update.h"
#include "../platform/vita_diag.h"
#include "mikupan/mikupan_config.h"
#include "mikupan/mikupan_i18n.h"

#include <SDL3/SDL.h>
#include <psp2/appmgr.h>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/message_dialog.h>
#include <memory>

extern "C" bool VitaDialogPresent(void* snapshot, bool capture);

namespace VitaUpdate {
namespace {

using MIKUPAN_NAMESPACE::mikupan_configuration;
using MIKUPAN_NAMESPACE::MikuPan_Translate;
constexpr std::string_view kVersion = MIKUPAN_UPDATE_VERSION;
static_assert(kVersion.size() == 5 && kVersion[2] == '.');
constexpr int installed = (kVersion[0] - '0') * 1000 + (kVersion[1] - '0') * 100 +
                          (kVersion[3] - '0') * 10 + kVersion[4] - '0';

struct Task {
    SDL_Thread* thread = nullptr;
    Progress progress;
    std::atomic<bool> done{false};
    Release release;
    bool available = false;
    bool unmounted = false;
    Result result = Result::Failed;
};

Task task;
bool titleFrame = false;
bool checked = false;

bool spawn(SDL_ThreadFunction fn)
{
    const SDL_PropertiesID props = SDL_CreateProperties();
    if (!props)
        return false;
    task.done = false;
    task.progress.cancel = false;
    task.progress.percent = 0;
    SDL_SetPointerProperty(props, SDL_PROP_THREAD_CREATE_ENTRY_FUNCTION_POINTER, reinterpret_cast<void*>(fn));
    SDL_SetStringProperty(props, SDL_PROP_THREAD_CREATE_NAME_STRING, "vita-update");
    SDL_SetNumberProperty(props, SDL_PROP_THREAD_CREATE_STACKSIZE_NUMBER, 512 * 1024);
    task.thread = SDL_CreateThreadWithProperties(props);
    SDL_DestroyProperties(props);
    return task.thread != nullptr;
}

void join()
{
    if (task.thread)
        SDL_WaitThread(task.thread, nullptr);
    task.thread = nullptr;
}

int SDLCALL check(void*)
{
    try {
        task.available = checkGitHub(installed, task.release, task.progress);
    } catch (...) {
        task.available = false;
    }
    MikuPan_DiagLog("Update: installed %d, available %d", installed,
                    task.available ? task.release.version : 0);
    task.done.store(true);
    return 0;
}

bool unmount()
{
    const int rc = sceAppMgrUmount("app0:");
    MikuPan_DiagLog("Update: unmount 0x%08x", unsigned(rc));
    task.unmounted = rc == 0;
    return task.unmounted;
}

int SDLCALL apply(void*)
{
    try {
        uint64_t total = 0, free = 0;
        if (sceAppMgrGetDevInfo("ux0:", &total, &free) == 0 &&
            free < task.release.bytes + kMaxInstalled + 1024 * 1024) {
            task.result = Result::Storage;
        } else {
            const Install paths{"ux0:app/PZEROEU01", "ux0:data/PZEROEU01-update",
                                download, unmount, sceIoRename};
            task.result = install(paths, task.release, installed, task.progress);
        }
    } catch (...) {
        task.result = task.unmounted ? Result::RecoveryRequired : Result::Failed;
    }
    MikuPan_DiagLog("Update: install result %d", int(task.result));
    task.done.store(true);
    return 0;
}

const SceChar8* utf8(const std::string& message)
{
    return reinterpret_cast<const SceChar8*>(message.c_str());
}

bool openDialog(const std::string& message, bool yesNo, bool progress)
{
    SceMsgDialogParam param;
    sceMsgDialogParamInit(&param);
    SceMsgDialogUserMessageParam text{};
    SceMsgDialogProgressBarParam bar{};
    if (progress) {
        bar.barType = SCE_MSG_DIALOG_PROGRESSBAR_TYPE_PERCENTAGE;
        bar.msg = utf8(message);
        param.mode = SCE_MSG_DIALOG_MODE_PROGRESS_BAR;
        param.progBarParam = &bar;
    } else {
        text.buttonType = yesNo ? SCE_MSG_DIALOG_BUTTON_TYPE_YESNO : SCE_MSG_DIALOG_BUTTON_TYPE_OK;
        text.msg = utf8(message);
        param.mode = SCE_MSG_DIALOG_MODE_USER_MSG;
        param.userMsgParam = &text;
    }
    const int rc = sceMsgDialogInit(&param);
    if (rc < 0)
        MikuPan_DiagLog("Update: dialog init 0x%08x", unsigned(rc));
    return rc == 0;
}

bool message(void* background, const std::string& text, bool question = false)
{
    if (!openDialog(text, question, false))
        return false;
    // Only the modal question/acknowledgement and button release block on
    // user input. Keep the network check, progress and installation separate.
    const bool tracing = MikuPan_TraceCurrent() != nullptr;
    const uint64_t begin = tracing ? SDL_GetPerformanceCounter() : 0;
    bool first = question;
    while (sceMsgDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_RUNNING) {
        if (!VitaDialogPresent(background, first)) {
            sceMsgDialogAbort();
            break;
        }
        first = false;
    }
    SceMsgDialogResult result{};
    const bool accepted = sceMsgDialogGetResult(&result) == 0 &&
        result.result == SCE_COMMON_DIALOG_RESULT_OK && result.buttonId == SCE_MSG_DIALOG_BUTTON_ID_YES;
    sceMsgDialogTerm();
    // Do not feed the answer straight through to New Game or the title menu.
    SceCtrlData pad{};
    for (int i = 0; i < 120 && sceCtrlPeekBufferPositive(0, &pad, 1) > 0 &&
         (pad.buttons & (SCE_CTRL_CROSS | SCE_CTRL_CIRCLE | SCE_CTRL_START)); ++i)
        SDL_Delay(16);
    if (tracing)
        MikuPan_TraceOtaWait(begin, SDL_GetPerformanceCounter());
    SDL_PumpEvents();
    SDL_FlushEvents(SDL_EVENT_GAMEPAD_BUTTON_DOWN, SDL_EVENT_GAMEPAD_BUTTON_UP);
    return accepted;
}

void progressDialog(void* background)
{
    const std::string text = MikuPan_Translate("Downloading and verifying the update…");
    const std::string installing = MikuPan_Translate("Installing the update. Keep the game open.");
    if (!openDialog(text, false, true))
        return;
    if (!spawn(apply)) {
        sceMsgDialogAbort();
        sceMsgDialogTerm();
        return;
    }
    bool closing = false, writing = false;
    while (sceMsgDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_RUNNING) {
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND);
        const unsigned percent = task.progress.percent.load();
        if (percent >= 96 && !writing) {
            sceMsgDialogProgressBarSetMsg(SCE_MSG_DIALOG_PROGRESSBAR_TARGET_BAR_DEFAULT,
                                          utf8(installing));
            writing = true;
        }
        sceMsgDialogProgressBarSetValue(SCE_MSG_DIALOG_PROGRESSBAR_TARGET_BAR_DEFAULT, percent);
        if (!closing && task.done.load()) {
            if (sceMsgDialogClose() < 0) {
                sceMsgDialogAbort();
                break;
            }
            closing = true;
        }
        if (!VitaDialogPresent(background, false)) {
            sceMsgDialogAbort();
            break;
        }
    }
    sceMsgDialogTerm();
    task.progress.cancel = true;
    join();
}

void runDialog()
{
    std::unique_ptr<unsigned char[]> background(new (std::nothrow) unsigned char[960 * 544 * 4]);
    if (!background)
        return;
    const auto& release = task.release;
    const std::string prompt = buildUpdatePrompt(
        installed, release,
        MikuPan_Translate("Download this update from GitHub and restart the game?"),
        SCE_MSG_DIALOG_USER_MSG_SIZE - 1);
    if (!message(background.get(), prompt, true)) {
        MikuPan_DiagLog("Update: declined or dialog unavailable");
        return;
    }
    // Read translations while app0: is still mounted.
    const std::string failed = MikuPan_Translate("Update failed. The previous version was kept.");
    const std::string storage = std::string(MikuPan_Translate("Check free space and the update folder on ux0:.")) +
        "\nux0:data/PZEROEU01-update";
    const std::string recovery = MikuPan_Translate("Update interrupted. Reinstall the VPK with VitaShell.");
    const std::string reopen = MikuPan_Translate("Update installed. Open Project Zero again.");
    progressDialog(background.get());
    if (task.result == Result::Success) {
        const int rc = sceAppMgrLoadExec("app0:eboot.bin", nullptr, nullptr);
        MikuPan_DiagLog("Update: restart returned 0x%08x", unsigned(rc));
        if (sceAppMgrLaunchAppByUri(0xFFFFF, "psgm:play?titleid=PZEROEU01") >= 0)
            SDL_Delay(750);
        message(background.get(), reopen);
    } else if (task.result != Result::Cancelled) {
        message(background.get(), task.result == Result::RecoveryRequired ? recovery :
                                  task.result == Result::Storage ? storage : failed);
    }
    // After app0: has been released, never continue running the old process
    // against a different set of shaders, resources or executable.
    if (task.unmounted || task.result == Result::Success)
        sceKernelExitProcess(0);
}
} // namespace

extern "C" void VitaUpdaterTitleFrame() { titleFrame = true; }

void start()
{
    if (!mikupan_configuration.vita_updates_disabled && !spawn(check))
        MikuPan_DiagLog("Update: could not start check");
}

void poll()
{
    const bool safe = titleFrame;
    titleFrame = false;
    if (checked || !task.thread || !task.done.load())
        return;
    if (task.available && !mikupan_configuration.vita_updates_disabled && !safe)
        return;
    join();
    checked = true;
    if (task.available && !mikupan_configuration.vita_updates_disabled)
        runDialog();
}

void shutdown()
{
    task.progress.cancel = true;
    join();
}
} // namespace VitaUpdate
