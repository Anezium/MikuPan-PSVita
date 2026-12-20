// Deterministic SPU fixture. Compile twice with tools/test_vita_audio.sh.
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>
#include <SDL3/SDL.h>

#ifdef MIKUPAN_VITA_AUDIO
// Simulate partial allocation and device bind failures. Streams that are
// actually created always use SDL's normal queue and resampler.
static int allocationsLeft = -1;
static bool allowBinding = true;
static SDL_AudioStream *createTestStream(const SDL_AudioSpec *src, const SDL_AudioSpec *dst)
{
    if (allocationsLeft == 0) return nullptr;
    if (allocationsLeft > 0) --allocationsLeft;
    return SDL_CreateAudioStream(src, dst);
}
static bool bindTestStreams(SDL_AudioDeviceID dev, SDL_AudioStream *const *streams, int n)
{
    return allowBinding && SDL_BindAudioStreams(dev, streams, n);
}
#define SDL_CreateAudioStream createTestStream
#define SDL_BindAudioStreams bindTestStreams
#endif

// Use the same block decoder, state machine, mixer and stream calls as the game.
#undef NULL // Redefined by the engine's compatibility headers.
#define MikuPan_SdVoiceReachedAddress CaptureAddress
#define MikuPan_SdSetVoiceEnd CaptureEnd
#include "iop/se/voice.cpp"
#ifdef MIKUPAN_VITA_AUDIO
#undef SDL_CreateAudioStream
#undef SDL_BindAudioStreams
#endif
#undef MikuPan_SdVoiceReachedAddress
#undef MikuPan_SdSetVoiceEnd
#include "sce/libsd.cpp"

struct Capture {
    std::vector<short> pcm;
    std::vector<unsigned> events;
    std::vector<int64_t> state;
    int refills = 0;
};

MIKUPAN_NAMESPACE_BEGIN

IOP_STAT iop_stat;
float MikuPan_AudioGetMasterScale() { return 1.0f; }
u_int MikuPan_AudioGetRevision() { return 0; }
void info_log(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vfprintf(stderr, format, ap);
    va_end(ap);
    std::abort();
}

static Capture *active;
static bool immediate;
static bool consumeAtRefill;
static int deferred;

void CaptureEnd(int voice)
{
    active->events.push_back(0x80000000u | voice);
}

// Each stereo channel spans two 2 KiB halves. A notification from the left
// channel can cause both halves just consumed to be overwritten immediately.
static void refill(int half)
{
    ++active->refills;
    for (int channel = 0; channel < 2; ++channel)
        for (int i = 0; i < 128; ++i)
        {
            s16 *block = spuRam + channel * 2048 + half * 1024 + i * 8;
            block[0] = (block[0] & 0xff00) | 4;
            for (int j = 1; j < 8; ++j)
                block[j] = s16(0x5ad9u * (active->refills + i * 8 + j + channel));
        }
}

void CaptureAddress(int voice, u_int address)
{
    active->events.push_back((voice << 24) | address);
    if (voice == 0 && (address == 1024 || address == 0))
    {
        assert(deferred == -1);
        // Model one device pull while the refill notification is in flight.
        // Comparing only after FillOutput returns misses a late submission.
        if (consumeAtRefill)
        {
            std::array<s16, 2048> tmp;
            auto *stream = voices[0].stream;
            const int queued = SDL_GetAudioStreamQueued(stream);
            const int got = SDL_GetAudioStreamData(stream, tmp.data(), sizeof(tmp));
            assert(got >= 0 && got % 4 == 0);
            active->state.insert(active->state.end(), {queued, got});
            active->pcm.insert(active->pcm.end(), tmp.begin(), tmp.begin() + got / 2);
            consumeAtRefill = false;
        }
        if (immediate) refill(address == 0);
        else deferred = address == 0;
    }
    else if (voice == 1 && deferred >= 0)
    {
        refill(deferred);
        deferred = -1;
    }
}

Capture run(unsigned seed, bool stereo, bool immediateRefill, int irqPitch)
{
    Capture result;
    active = &result;
    mVolL[0] = 30642;
    mVolR[0] = 32766;
    immediate = immediateRefill || !stereo;
    consumeAtRefill = irqPitch != 0;
    deferred = -1;
    std::mt19937 rng(seed);
    constexpr int pitches[] = {0, 164, 777, 1024, 2052, 3829, 4095, 4096, 4097, 8192, 22050, 65535};
    const int style = seed % 8;
    const bool loop = seed & 8;
    const int length = loop ? 256 : 5 + rng() % 240;
    for (int i = 0; i <= int(stereo); ++i)
    {
        VOICE &v = voices[i];
        v = VOICE{};
        v.vNo = i;
        v.isPlaying = true;
        v.buffer = static_cast<s16 *>(std::malloc(VOICE_BUFFER_BYTES));
        assert(v.buffer);
        v.nax = v.ssa = v.lsa = i * 2048;
        v.volL = int(rng() % 65536) - 32768;
        v.volR = int(rng() % 65536) - 32768;
        v.pitch = irqPitch ? irqPitch : pitches[(seed / 16) % std::size(pitches)];
        v.adsr1 = style == 0 ? 0 : style == 1 ? 0x000f : 0x80ff;
        v.adsr2 = style == 0 ? 0 : style == 1 ? 0x1fc0 : 0xdfeb;
        v.adsr_phase = VOICE_ADSR_ATTACK;
        if (style >= 3)
        {
            v.adsr_phase = VOICE_ADSR_SUSTAIN;
            v.adsr_level = 1 + rng() % 32767;
            v.adsr_counter = style == 4 ? 32767 : rng() % 32768;
            if (style == 5) v.adsr2 = rng();
        }
        for (int j = 0; j < length; ++j)
        {
            auto *block = spuRam + v.ssa + j * 8;
            block[0] = (rng() % 5) * 16 + rng() % 16;
            if (!j) block[0] |= 0x400;
            if (j == length - 1) block[0] |= loop ? 0x300 : 0x100;
            for (int k = 1; k < 8; ++k) block[k] = s16(rng());
        }
        FillAdpcmHeader(i);
    }

    SDL_AudioSpec format{SDL_AUDIO_S16, 2, 48000};
    VOICE &left = voices[0];
    left.stream = SDL_CreateAudioStream(&format, &format);
    assert(left.stream);
    for (int n = 0; n < (irqPitch ? 2 : 24) && (left.isPlaying || left.endPending); ++n)
    {
        if (style == 6) left.pitch = pitches[rng() % std::size(pitches)];
        if (style == 7 && n == 4)
        {
            left.adsr_counter = 0;
            left.adsr_phase = VOICE_ADSR_RELEASE;
        }
        FillOutput(0, stereo ? 1 : -1);
        for (int i = 0; i <= int(stereo); ++i)
        {
            const VOICE &v = voices[i];
            result.state.insert(result.state.end(),
                {v.isPlaying, v.endPending, v.nax, v.lsa, v.header, v.histL[0], v.histR[0],
                 v.adsr_level, v.adsr_counter, v.adsr_phase, v.resampler_flushed, v.pitch});
        }
        result.state.insert(result.state.end(), {SDL_GetAudioStreamQueued(left.stream),
            SDL_GetAudioStreamAvailable(left.resampler), SDL_GetAudioStreamQueued(left.resampler)});
        std::array<s16, 4096> tmp{};
        int wanted = irqPitch ? 2048 : (seed & 1) ? 1024 : rng() % 2049;
        int got = SDL_GetAudioStreamData(left.stream, tmp.data(), wanted * 4);
        assert(got >= 0 && got % 4 == 0);
        result.pcm.insert(result.pcm.end(), tmp.begin(), tmp.begin() + got / 2);
    }
    assert(!consumeAtRefill);
    for (int i = 0; i <= int(stereo); ++i) CloseVoice(i);
    active = nullptr;
    return result;
}

MIKUPAN_NAMESPACE_END

#ifdef MIKUPAN_VITA_AUDIO
namespace Scalar { Capture run(unsigned, bool, bool, int); }

static void checkPreparedStreams()
{
    using namespace Vita;
    assert(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE));
    assert(SDL_InitSubSystem(SDL_INIT_AUDIO));
    assert(std::strcmp(SDL_GetCurrentAudioDriver(), "dummy") == 0);
    for (int attempt = 0; attempt < 20; ++attempt)
    {
        SDL_AudioSpec format{SDL_AUDIO_S16, 2, 48000};
        audio_dev = attempt ? SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &format) : 0;
        assert(!attempt || audio_dev);
        allowBinding = attempt > 1;
        allocationsLeft = allowBinding ? (attempt - 2) % 9 : 8;
        const int expected = allowBinding ? allocationsLeft : 0;
        VoicesInit();
        allocationsLeft = -1;
        allowBinding = true;
        for (int i = 0; i < VOICE_NUM; ++i)
        {
            auto &v = voices[i];
            assert(v.buffer && !v.isPlaying && !v.endPending);
            assert(bool(v.stream) == (i >= 24 && i < 24 + expected));
            if (!audio_dev) continue;
            auto *previous = v.stream;
            assert(EnsureVoiceStream(&v));
            assert(!previous || previous == v.stream);
            assert(SDL_GetAudioStreamDevice(v.stream) == audio_dev);
            assert(!SDL_GetAudioStreamQueued(v.stream));
        }
        CloseVoices();
        for (auto &v : voices) assert(!v.buffer && !v.stream && !v.resampler);
        if (audio_dev) SDL_CloseAudioDevice(audio_dev);
        audio_dev = 0;
    }
    SDL_DestroyMutex(voice_mutex);
    voice_mutex = nullptr;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

static void checkControls()
{
    using namespace Vita;
    voice_mutex = SDL_CreateMutex();
    assert(voice_mutex);
    for (int i = 0; i < VOICE_NUM; ++i)
    {
        const unsigned voice = (i % 24) * 2 + i / 24;
        MikuPan_SdSetVoicePosition(voice, i + 1, i + 2, i + 3);
        sceSdSetParam(voice | SD_VP_PITCH, 0x1000 + i);
        assert(sceSdGetParam(voice | SD_VP_VOLL) == i + 1);
        assert(sceSdGetParam(voice | SD_VP_VOLR) == i + 2);
        assert(sceSdGetParam(voice | SD_VP_PITCH) == 0x1000 + i);
    }
    VoiceRun();
    for (int i = 0; i < VOICE_NUM; ++i)
    {
        assert(voices[i].volL == (i + 1) * 2);
        assert(voices[i].volR == (i + 2) * 2);
        assert(voices[i].pitch == 0x1000 + i);
    }
    // Interleaved writes to individual registers must keep the untouched
    // values, take the most recent write, and leave the other core alone.
    constexpr u_short slot = 2 * 23 + SD_CORE_1;
    sceSdSetParam(slot | SD_VP_VOLL, 0x1234);
    sceSdSetParam(slot | SD_VP_VOLL, 0x4000);
    sceSdSetParam(slot | SD_VP_VOLR, 0x8001);
    assert(sceSdGetParam(slot | SD_VP_VOLL) == 0x4000);
    assert(sceSdGetParam(slot | SD_VP_VOLR) == 0x8001);
    assert(voices[47].volL == 96 && voices[47].volR == 98);
    VoiceRun();
    assert(voices[47].volL == -32768 && voices[47].volR == 0);
    assert(voices[47].pitch == 0x1000 + 47);
    assert(voices[23].volL == 48 && voices[23].volR == 50);
    sceSdSetParam(slot | SD_VP_PITCH, 0);
    VoiceRun();
    assert(voices[47].pitch == 0 && voices[47].volL == -32768);
    assert(voices[47].volR == 0 && voices[23].pitch == 0x1000 + 23);
    // The writer must complete even while the mixer is inside a long refill.
    // A render snapshot must see all three registers from a single update.
    std::atomic<bool> done{false};
    VoiceLock();
    MikuPan_SdSetVoicePosition(1, 0, 0, 0);
    std::thread writer([&]() {
        for (int i = 1; i <= 16000; ++i)
            MikuPan_SdSetVoicePosition(1, i, i / 2, i);
        done = true;
    });
    const Uint64 until = SDL_GetTicks() + 5000;
    do
    {
        MikuPan_SdLatchVoiceControls();
        const auto &v = voices[24];
        assert(v.volL == v.pitch * 2 && v.volR == (v.pitch / 2) * 2);
        assert(SDL_GetTicks() < until);
    } while (!done);
    VoiceUnlock();
    writer.join();
    VoiceRun();
    assert(voices[24].pitch == 16000);
    SDL_DestroyMutex(voice_mutex);
    voice_mutex = nullptr;
}

// Independent signed-nibble reference, including all predictors and shifts.
static void checkDecoder()
{
    std::mt19937 rng(597);
    for (int header = 0; header < 256; ++header)
    {
        short src[8], out[28];
        src[0] = short(header);
        int a = short(rng()), b = short(rng());
        int last = a, prev = b;
        const auto *factor = Vita::tbl_adpcm_filter[header >> 4];
        for (int block = 0; block < 32; ++block)
        {
            for (int j = 1; j < 8; ++j) src[j] = short(rng());
            Vita::MikuPan_DecodeAdpcmBlock(out, src, &a, &b);
            auto bytes = reinterpret_cast<const unsigned char *>(src + 1);
            for (int j = 0; j < 28; ++j)
            {
                const int code = (bytes[j / 2] >> ((j & 1) * 4)) & 15;
                const int sample = ((code < 8 ? code : code - 16) * 4096) >> (header & 15);
                const int prediction = (last * factor[0] + prev * factor[1] + 32) >> 6;
                prev = last;
                last = std::clamp(sample + prediction, -32768, 32767);
                assert(out[j] == last);
            }
            assert(a == last && b == prev);
        }
    }
}

int main()
{
    assert(SDL_Init(0));
    checkPreparedStreams();
    checkControls();
    checkDecoder();
    size_t pcm = 0, events = 0, refills = 0;
    for (unsigned seed = 0; seed < 192; ++seed)
        for (bool stereo : {false, true})
        {
            auto ref = Scalar::run(seed, stereo, false, 0);
            auto actual = Vita::run(seed, stereo, true, 0);
            if (actual.pcm != ref.pcm || actual.state != ref.state ||
                actual.events != ref.events || actual.refills != ref.refills)
            {
                std::fprintf(stderr, "Audio mismatch at seed %u (stereo=%d)\n", seed, stereo);
                return 1;
            }
            pcm += ref.pcm.size();
            events += ref.events.size();
            if (stereo) refills += ref.refills;
        }
    assert(refills > 0);
    for (int pitch = 4095; pitch <= 4800; ++pitch)
    {
        // Seed 9 uses the game's attack/sustain settings and a stereo loop.
        auto ref = Scalar::run(9, true, false, pitch);
        auto actual = Vita::run(9, true, true, pitch);
        if (ref.pcm != actual.pcm || ref.state != actual.state || ref.events != actual.events)
        {
            std::fprintf(stderr, "Audio mismatch at stereo refill, pitch %d\n", pitch);
            return 1;
        }
    }
#ifdef MIKUPAN_VOICE_NEON
    const char *path = "NEON";
#else
    const char *path = "scalar";
#endif
    std::printf("SDL %d, %s, 384 cases, %zu samples, %zu events, %zu stereo refills + 706 IRQ pulls passed\n",
                SDL_GetVersion(), path, pcm, events, refills);
    SDL_Quit();
}
#endif
