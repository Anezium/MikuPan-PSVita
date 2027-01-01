// Exercise the real message loop and trace writer with a deterministic 2 MHz clock.
#include "vita_diag.h"
#include <cassert>
#include <string>

namespace {
uint64_t now;
unsigned remaining;
bool available;
enum {
    SCE_COMMON_DIALOG_STATUS_RUNNING = 1, SCE_COMMON_DIALOG_RESULT_OK = 0,
    SCE_MSG_DIALOG_BUTTON_ID_YES = 1, SCE_CTRL_CROSS = 1, SCE_CTRL_CIRCLE = 2,
    SCE_CTRL_START = 4, SDL_EVENT_GAMEPAD_BUTTON_DOWN, SDL_EVENT_GAMEPAD_BUTTON_UP
};
struct SceCtrlData { unsigned buttons; };
struct SceMsgDialogResult { int result, buttonId; };
uint64_t SDL_GetPerformanceCounter() { return now; }
bool openDialog(const std::string&, bool, bool) { return available; }
int sceMsgDialogGetStatus() { return remaining ? SCE_COMMON_DIALOG_STATUS_RUNNING : 0; }
bool VitaDialogPresent(void*, bool)
{
    now += 2000000;
    --remaining;
    return true;
}
void sceMsgDialogAbort() { assert(false); }
int sceMsgDialogGetResult(SceMsgDialogResult*) { return 0; }
void sceMsgDialogTerm() {}
int sceCtrlPeekBufferPositive(int, SceCtrlData*, int) { return 0; }
void SDL_Delay(unsigned ms) { now += ms * 2000; }
void SDL_PumpEvents() {}
void SDL_FlushEvents(int, int) {}

#include "message.inc"

void frame(unsigned id)
{
    MikuPan_TraceBegin(id, now);
    auto* f = MikuPan_TraceCurrent();
    assert(f && !f->flags && !f->ota_wait_us);
    f->ticks = f->interval = 1;
    f->tick1_begin = now + 2000;
    f->tick1_end = now + 18000;
    MikuPan_TraceUpload(1, 1234);
    MikuPan_TraceScene(now + 6000, now + 18000, 0, 3, 0);
    MikuPan_TraceScene(now + 20000, now + 24000, 1, 2, MIKUPAN_TRACE_SCENE_DQ);
    MikuPan_TraceFinalizeScenes();
    f->submit = now + 26000;
    f->gate_end = now + 30000;
    f->queued = 1;
    now += 32000;
}
} // namespace

int main(int argc, char** argv)
{
    assert(argc == 3);
    for (int scenes = 0; scenes <= 1; ++scenes) {
        assert(MikuPan_TraceInit(2000000, scenes));
        now = 100;
        frame(0);
        available = false;
        message(nullptr, "unavailable", true);
        frame(1);
        MikuPan_TraceCurrent()->flags |= MIKUPAN_TRACE_TITLE | MIKUPAN_TRACE_SYNC_DIAG;
        available = true;
        remaining = 3;
        message(nullptr, "question", true);
        now += 8000; // 4 ms outside either message must remain in the engine interval.
        remaining = 2;
        message(nullptr, "result");
        frame(2);
        remaining = 64;
        message(nullptr, "long");
        frame(3);
        remaining = 66;
        message(nullptr, "overflow");
        frame(4);
        assert(MikuPan_TraceDump(argv[scenes + 1]));
        MikuPan_TraceShutdown();
    }
}
