#include "mikupan/mikupan_region.h"
#include "typedefs.h"

#include "mikupan/rendering/mikupan_gpu.h"
#include "mikupan/ui/mikupan_framegraph.h"
#include "mikupan/ui/mikupan_rmlui.h"
#include "mikupan/ui/mikupan_ui.h"
#include "mikupan/ui/mikupan_ui_save_preview.h"
#include "mikupan/ui/mikupan_ui_saves.h"
#include "mikupan/ui/mikupan_ui_settings.h"
#include "mikupan/ui/mikupan_ui_theme.h"
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>

MIKUPAN_NAMESPACE_BEGIN

int show_menu_bar = 0;
static SDL_Window *g_ui_window = NULL;

const int no_navigation_window = 0;

SDL_Window *MikuPan_GetUiWindow(void)
{
    return g_ui_window;
}

int MikuPan_UiIsMenuOpen(void)
{
    return 0;
}

void MikuPan_InitUi(SDL_Window *window)
{
    g_ui_window = window;
    MikuPan_UiThemeInit(window);
    MikuPan_UiSettingsInit();
    MikuPan_RmlUiInit(window);
}

void MikuPan_RenderUi(void)
{
    int w = 960;
    int h = 544;
    if (g_ui_window)
        SDL_GetWindowSizeInPixels(g_ui_window, &w, &h);
    MikuPan_GPUSetViewport(0, 0, w, h);
    MikuPan_RmlUiRender();
}

void MikuPan_StartFrameUi(void)
{
    MikuPan_RmlUiStartFrame();
}

void MikuPan_DrawUi(void)
{
    /* ImGui debug overlay is disabled on PS Vita. */
}

void MikuPan_DrawTextureBakeUi(void)
{
    /* On-device baking is disabled on PS Vita; RmlUi setup screen reports missing packs. */
}

void MikuPan_ShutDownUi(void)
{
    MikuPan_RmlUiShutdown();
    g_ui_window = NULL;
}

void MikuPan_ProcessEventUi(SDL_Event *event)
{
    MikuPan_RmlUiProcessEvent(event);
}

void MikuPan_RequestQuit(void)
{
    SDL_Event quit_event;
    SDL_zero(quit_event);
    quit_event.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&quit_event);
}

void MikuPan_UiHandleShortcuts(void) {}
void MikuPan_UiMenuBar(void) {}

namespace MikuPanUiSavePreview
{
void Init(SDL_GPUDevice *device) { (void)device; }
void Shutdown() {}
void Draw(const MikuPanSave::SlotInfo &slot, ImVec2 size) { (void)slot; (void)size; }
} // namespace MikuPanUiSavePreview

namespace MikuPanUiSaves
{
void Init(SDL_GPUDevice *device) { (void)device; }
void Shutdown() {}
void MenuItem() {}
bool IsOpen() { return false; }
void Draw(SDL_Window *window) { (void)window; }
} // namespace MikuPanUiSaves

void FrameTimeGraph_Update(FrameTimeGraph *g, float total_ms, float cpu_ms, float gpu_ms)
{
    (void)g; (void)total_ms; (void)cpu_ms; (void)gpu_ms;
}
int PerfTableBegin(const char *id) { (void)id; return 0; }
void PerfRow(const char *label, float ms, float total) { (void)label; (void)ms; (void)total; }
void FrameTimeGraph_Draw(FrameTimeGraph *g) { (void)g; }

MIKUPAN_NAMESPACE_END
