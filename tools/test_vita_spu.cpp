// Compile the production libsd with real register definitions and voice setters.
#include <cassert>
#include <cstdint>
#include <cstring>
#include <strings.h>

struct SDL_AudioStream;
using SDL_AudioDeviceID = unsigned;
struct SDL_AudioSpec { int channels, format, freq; };
constexpr int SDL_INIT_AUDIO = 1, SDL_AUDIO_S16 = 2, SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK = 3;
#define SDL_zero(x) ((x) = {})
#define SDL_strcasecmp strcasecmp
static bool SDL_InitSubSystem(int) { return false; }
static int SDL_GetNumAudioDrivers() { return 0; }
static const char *SDL_GetAudioDriver(int) { return "dummy"; }
static const char *SDL_GetCurrentAudioDriver() { return "dummy"; }
static const char *SDL_GetError() { return ""; }
static const char *SDL_GetPlatform() { return "host"; }
static SDL_AudioDeviceID SDL_OpenAudioDevice(int, const SDL_AudioSpec *) { return 0; }
static void SDL_CloseAudioDevice(SDL_AudioDeviceID) {}
static void SDL_ResumeAudioDevice(SDL_AudioDeviceID) {}
static void info_log(const char *, ...) {}

#undef NULL
#include "libsd.cpp"

static_assert(sizeof(sd_param_regs) + sizeof(sd_switch_regs) <= 1024,
              "SPU register storage exceeds 1 KiB");
static_assert(sizeof(spuRam) == 2 * 1024 * 1024);

VOICE voices[VOICE_NUM];
void VoicesInit() {}
void CloseVoices() {}
static bool locked;
static int ending = -1, keys;

void VoiceLock()
{
    assert(!locked);
    if (ending >= 0) { // Last mixer update just before the writer gets the lock.
        MikuPan_SdSetVoiceEnd(ending);
        ending = -1;
    }
    locked = true;
}

void VoiceUnlock()
{
    assert(locked);
    locked = false;
}

void VoiceSetKeySwitchLocked(int core, u_int mask, int on)
{
    assert(locked && core == keys / 2 && on == !(keys % 2));
    assert(mask == (on ? 1u << 23 : 1u));
    ++keys;
}

static void registers()
{
    constexpr int params[] = {SD_VP_VOLL, SD_VP_VOLR, SD_VP_PITCH, SD_VP_ADSR1,
                              SD_VP_ADSR2, SD_VP_ENVX, SD_VP_VOLXL, SD_VP_VOLXR};
    constexpr int master[] = {SD_P_MVOLL, SD_P_MVOLR, SD_P_EVOLL, SD_P_EVOLR};
    for (int reg : params)
        for (int channel = 0; channel < VOICE_NUM; ++channel) {
            assert(sceSdGetParam(reg | channel) == 0);
            sceSdSetParam(reg | channel, (reg | channel) + 1);
        }
    for (int reg : master)
        for (int core : {0, 1})
            sceSdSetParam(reg | core, reg | core);

    // Neither reserved voice numbers nor holes between banks may alias valid entries.
    for (int entry : {SD_VOICE(24), SD_VP_VOLXR | 0x40, SD_P_MVOLL | 2, 0xffff}) {
        sceSdSetParam(entry, 0xffff);
        assert(sceSdGetParam(entry) == 0);
    }
    MikuPan_SdSetVoicePosition(SD_VOICE(24), 1, 2, 3);

    for (int core : {0, 1}) {
        for (int reg : master)
            assert(sceSdGetParam(reg | core) == (reg | core));
        assert(mVolL[core] == 2 * (SD_P_MVOLL | core));
        assert(mVolR[core] == 2 * (SD_P_MVOLR | core));
        for (int v = 0; v < 24; ++v) {
            const int channel = SD_VOICE(v) | core;
            const VOICE &voice = voices[core * 24 + v];
            for (int reg : params)
                assert(sceSdGetParam(reg | channel) == (reg | channel) + 1);
            assert(voice.adsr1 == (SD_VP_ADSR1 | channel) + 1);
            assert(voice.adsr2 == (SD_VP_ADSR2 | channel) + 1);
            assert(!voice.pitch && !voice.volL && !voice.volR);
        }
    }

    const int last = SD_VOICE(23) | SD_CORE_1;
    MikuPan_SdSetVoicePosition(last, 0x4000, 0x1234, 0x1000);
    sceSdSetParam(SD_VP_PITCH | last, 0x2000);
    assert(sceSdGetParam(SD_VP_VOLL | last) == 0x4000);
    assert(sceSdGetParam(SD_VP_VOLR | last) == 0x1234);
    assert(sceSdGetParam(SD_VP_PITCH | last) == 0x2000);
    assert(voices[47].pitch == 0);
    VoiceLock();
    MikuPan_SdLatchVoiceControls();
    VoiceUnlock();
    for (int i = 0; i < 47; ++i) {
        const int channel = SD_VOICE(i % 24) | (i / 24);
        assert(voices[i].volL == 2 * (channel + 1));
        assert(voices[i].volR == 2 * (SD_VP_VOLR + channel + 1));
        assert(voices[i].pitch == SD_VP_PITCH + channel + 1);
    }
    assert(voices[47].volL == -32768 && voices[47].volR == 0x2468 && voices[47].pitch == 0x2000);
    sceSdSetAddr(SD_VA_SSA | last, 0x100);
    sceSdSetAddr(SD_VA_LSAX | last, 0x222);
    sceSdSetAddr(SD_VA_NAX | last, 0x444);
    assert(voices[47].ssa == 0x80 && voices[47].lsa == 0x111 && voices[47].nax == 0x222);
}

static void switches()
{
    constexpr int mix[] = {SD_S_PMON, SD_S_NON, SD_S_VMIXL, SD_S_VMIXEL, SD_S_VMIXR, SD_S_VMIXER};
    for (int reg : mix)
        for (int core : {0, 1})
            sceSdSetSwitch(reg | core, 0xf0000000u | reg | core);
    for (int entry : {0, SD_S_KON | 2, SD_S_VMIXER | 0x80, 0xffff}) {
        sceSdSetSwitch(entry, 1);
        assert(sceSdGetSwitch(entry) == 0);
    }
    for (int core : {0, 1}) {
        sceSdSetSwitch(SD_S_ENDX | core, 3);
        ending = core * 24 + 23;
        sceSdSetSwitch(SD_S_KON | core, 1u << 23);
        assert(sceSdGetSwitch(SD_S_ENDX | core) == 3);
        sceSdSetSwitch(SD_S_KOFF | core, 1);
        assert(sceSdGetSwitch(SD_S_ENDX | core) == 2);
        assert(sceSdGetSwitch(SD_S_KON | core) == 1u << 23);
        assert(sceSdGetSwitch(SD_S_KOFF | core) == 1);
        for (int reg : mix)
            assert(sceSdGetSwitch(reg | core) == (0xf0000000u | reg | core));
    }
    MikuPan_SdSetVoiceEnd(47);
    assert(sceSdGetSwitch(SD_S_ENDX) == 2 && sceSdGetSwitch(SD_S_ENDX | 1) == 0x800002);
    assert(keys == 4 && !locked);
}

static void transfers()
{
    unsigned char data[] = {1, 2, 3, 4};
    auto *ram = reinterpret_cast<unsigned char *>(spuRam);
    int calls[2] = {};
    for (int core : {0, 1}) {
        sceSdSetTransIntrHandler(core, [](int channel, void *ctx) {
            assert(!locked);
            *static_cast<int *>(ctx) += channel + 1;
            return 0;
        }, &calls[core]);
    }
    assert(sceSdVoiceTrans(0, 0, data, 3, 4) == 4 && !memcmp(ram + 3, data, 4));
    assert(sceSdVoiceTrans(1, 0, data, sizeof(spuRam) - 2, 4) == 4);
    assert(!memcmp(ram + sizeof(spuRam) - 2, data, 2));
    // The requested length plus the byte offset would wrap a 32-bit sum.
    sceSdVoiceTrans(1, 0, data, sizeof(spuRam) - 1, UINT32_MAX);
    assert(ram[sizeof(spuRam) - 1] == data[0]);
    assert(sceSdVoiceTrans(0, 0, nullptr, 3, 4) == -1);
    assert(sceSdVoiceTransStatus(1, SD_TRANS_STATUS_WAIT) == 1);
    assert(calls[0] == 1 && calls[1] == 4);
    for (int core : {0, 1}) sceSdSetTransIntrHandler(core, nullptr, nullptr);

    int irq = 0;
    sceSdSetSpu2IntrHandler([](int mask, void *ctx) {
        *static_cast<int *>(ctx) |= mask;
        return 0;
    }, &irq);
    for (int core : {0, 1}) {
        sceSdSetAddr(SD_A_IRQA | core, 0x100 + 2 * core);
        sceSdSetCoreAttr(SD_C_IRQ_ENABLE | core, 1);
    }
    MikuPan_SdVoiceReachedAddress(0, 0x81);
    MikuPan_SdVoiceReachedAddress(47, 0x80);
    assert(irq == 0);
    MikuPan_SdVoiceReachedAddress(0, 0x80);
    assert(irq == 1);
    MikuPan_SdVoiceReachedAddress(47, 0x81);
    assert(irq == 3);
    sceSdSetSpu2IntrHandler(nullptr, nullptr);
}

int main()
{
    assert(sceSdInit(0) == 0);
    registers();
    switches();
    transfers();
    MikuPan_SdShutdown();
}
