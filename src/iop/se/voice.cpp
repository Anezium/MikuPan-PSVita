#include "mikupan/mikupan_region.h"
#include "voice.h"
#include "iop/iopmain.h"
#include "mikupan/mikupan_audio.h"
#include "mikupan/mikupan_audio_bus.h"
#include "mikupan/io/mikupan_file_c.h"
#include "mikupan/debug/mikupan_logging_c.h"
#include "sce/libsd.h"
#include <SDL3/SDL_mutex.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(__vita__) || defined(MIKUPAN_VITA_AUDIO)
#define MIKUPAN_BATCH_VOICES 1
#if defined(__ARM_NEON__) || defined(__ARM_NEON)
#include <arm_neon.h>
#define MIKUPAN_VOICE_NEON 1
#endif
#endif


MIKUPAN_NAMESPACE_BEGIN

bool loopEnd;
bool loopRepeat;
VOICE voices[VOICE_NUM];
static SDL_Mutex *voice_mutex;
static u_int voice_audio_revision;

#define VOICE_BUFFER_BYTES 8192
#define ADPCM_BLOCK_WORDS 8
#define ADPCM_BLOCK_SAMPLES 28
/* Keep roughly this much PCM queued per voice. Decoding is paced against the
   SDL stream so a voice's playback position (nax) advances in real time —
   the ADPCM music streamer depends on that for its IRQA-paced uploads. */
#define VOICE_TARGET_QUEUE_BYTES 8192
/* One SPU buffer half (128 blocks) per fill keeps at most one IRQA crossing
   per call, so the streamer's IRQ -> upload -> re-arm handshake stays ordered. */
#define VOICE_MAX_BLOCKS_PER_FILL 128
static constexpr int kVoiceBatchLimit = 8;
static constexpr u_int kLastBlockStart = sizeof(spuRam) / sizeof(spuRam[0]) - ADPCM_BLOCK_WORDS;
static_assert(kVoiceBatchLimit * ADPCM_BLOCK_SAMPLES * 2 * sizeof(s16) <= VOICE_BUFFER_BYTES);
static_assert(VOICE_TARGET_QUEUE_BYTES <= VOICE_BUFFER_BYTES);
#define ADSR_LEVEL_BITS 15
#define ADSR_LEVEL_MAX ((1 << ADSR_LEVEL_BITS) - 1)

static s32 GetVoiceLeftVolume(const VOICE *v);
static s32 GetVoiceRightVolume(const VOICE *v);
static s32 GetVoiceAdsrLevel(VOICE *v);
static s32 ApplyEnvelopeToVolume(s32 volume, s32 envelope);
static void ApplyVoiceStreamGain(VOICE *v);
static void RefreshVoiceStreamGains(void);

static void LockVoices(void)
{
    if (voice_mutex != NULL)
    {
        SDL_LockMutex(voice_mutex);
    }
}

static void UnlockVoices(void)
{
    if (voice_mutex != NULL)
    {
        SDL_UnlockMutex(voice_mutex);
    }
}

void VoiceLock(void)
{
    LockVoices();
}

void VoiceUnlock(void)
{
    UnlockVoices();
}

static SDL_AudioStream *CreatePlaybackStream()
{
    SDL_AudioSpec spec{SDL_AUDIO_S16, 2, 48000};
    return SDL_CreateAudioStream(&spec, &spec);
}

#if defined(__vita__) || defined(MIKUPAN_VITA_AUDIO)
// SeGetFreeVoice takes the lowest free SE slot first. Binding a new stream
// during KEY ON can wait a full audio period for the physical device. Bind
// the common voices together before the IOP threads start. Leave allocation
// failures and less common slots to the normal lazy path.
static void PrepareEffectStreams()
{
    if (!audio_dev)
        return;

    constexpr int first = 24;
    constexpr int count = 8;
    static_assert(first + count <= VOICE_NUM);
    SDL_AudioStream *streams[count];
    int made = 0;
    for (; made < count; ++made)
    {
        streams[made] = CreatePlaybackStream();
        if (!streams[made])
            break;
    }
    if (!made)
        return;
    if (!SDL_BindAudioStreams(audio_dev, streams, made))
    {
        for (int i = 0; i < made; ++i)
            SDL_DestroyAudioStream(streams[i]);
        return;
    }
    for (int i = 0; i < made; ++i)
    {
        voices[first + i].stream = streams[i];
        ApplyVoiceStreamGain(&voices[first + i]);
    }
}
#endif

void VoicesInit()
{
    if (voice_mutex == NULL)
    {
        voice_mutex = SDL_CreateMutex();
        if (voice_mutex == NULL)
        {
            info_log("Failed to create voice mutex: %s", SDL_GetError());
        }
    }

    // SPU2 has 24 voices per core.
    for (int i = 0; i < VOICE_NUM; i++)
    {
        VOICE *v = &voices[i];

        voices[i].vNo = i;
        voices[i].size = 0;
        voices[i].isPlaying = false;
        voices[i].endPending = false;
        voices[i].buffer = (s16 *)malloc(VOICE_BUFFER_BYTES);
        voices[i].header = 0;
        voices[i].ssa = 0;
        voices[i].lsa = 0;
        voices[i].nax = 0;
        voices[i].histL[0] = 0;
        voices[i].histL[1] = 0;
        voices[i].histR[0] = 0;
        voices[i].histR[1] = 0;
        voices[i].volL = 0;
        voices[i].volR = 0;
        voices[i].pitch = 0x1000;
        voices[i].adsr1 = 0;
        voices[i].adsr2 = 0;
        voices[i].adsr_level = 0;
        voices[i].adsr_phase = VOICE_ADSR_OFF;
        voices[i].frequency_ratio = 0.0f;
        voices[i].resampler = NULL;
        voices[i].resampler_channels = 0;
        voices[i].resampler_flushed = false;
        voices[i].adsr_counter = 0;
        voices[i].stream = NULL;
        if (v->buffer != NULL)
        {
            memset(v->buffer, 0, VOICE_BUFFER_BYTES);
        }
    }
    memset(iop_stat.sev_stat, 0, sizeof(iop_stat.sev_stat));
#if defined(__vita__) || defined(MIKUPAN_VITA_AUDIO)
    PrepareEffectStreams();
#endif
}

static void ApplyVoiceStreamGain(VOICE *v)
{
    if (v == NULL || v->stream == NULL)
    {
        return;
    }

    if (!SDL_SetAudioStreamGain(v->stream, MikuPan_AudioGetMasterScale()))
    {
        info_log("Failed to set audio stream gain: %s", SDL_GetError());
    }
}

static void RefreshVoiceStreamGains(void)
{
    const u_int revision = MikuPan_AudioGetRevision();

    if (voice_audio_revision == revision)
    {
        return;
    }

    for (int i = 0; i < VOICE_NUM; i++)
    {
        ApplyVoiceStreamGain(&voices[i]);
    }

    voice_audio_revision = revision;
}

static bool EnsureVoiceStream(VOICE *v)
{
    if (v->stream != NULL)
    {
        return true;
    }

    if (audio_dev == 0)
    {
        return false;
    }

    v->stream = CreatePlaybackStream();
    if (v->stream == NULL)
    {
        info_log("Failed to create audio stream: %s", SDL_GetError());
        return false;
    }

    if (!SDL_BindAudioStream(audio_dev, v->stream))
    {
        info_log("Failed to bind audio stream: %s", SDL_GetError());
        SDL_DestroyAudioStream(v->stream);
        v->stream = NULL;
        return false;
    }

    v->frequency_ratio = 0.0f;
    ApplyVoiceStreamGain(v);
    return true;
}


static void StopVoicePlayback(int vNo)
{
    VOICE *v = &voices[vNo];
    v->isPlaying = v->endPending = false;
    v->adsr_level = 0;
    v->adsr_phase = VOICE_ADSR_OFF;
    if (v->stream) SDL_ClearAudioStream(v->stream);
    if (v->resampler) SDL_ClearAudioStream(v->resampler);
    MikuPan_SdSetVoiceEnd(vNo);
    if (vNo >= 24) iop_stat.sev_stat[vNo - 24].status = VOICE_FREE;
}
static void FinishVoicePlayback(int vNo)
{
    voices[vNo].isPlaying = voices[vNo].endPending = false;
    if (vNo >= 24) iop_stat.sev_stat[vNo - 24].status = VOICE_FREE;
}
static void BeginVoiceEnd(int vNo)
{
    VOICE *v = &voices[vNo];
    if (!v->isPlaying) return;
    v->isPlaying = false;
    v->endPending = true;
    MikuPan_SdSetVoiceEnd(vNo);
}
static bool VoiceAdsrConfigured(const VOICE *v) { return v->adsr1 || v->adsr2; }
static void AdvanceVoiceAdsr(VOICE *v)
{
    int shift, step;
    int target = 0;
    bool decreasing = false;
    bool exponential = false;

    switch (v->adsr_phase)
    {
    case VOICE_ADSR_ATTACK:
        shift = (v->adsr1 >> 10) & 31;
        step = 7 - ((v->adsr1 >> 8) & 3);
        exponential = (v->adsr1 & 0x8000) != 0;
        target = ADSR_LEVEL_MAX;
        break;
    case VOICE_ADSR_DECAY:
        shift = (v->adsr1 >> 4) & 15;
        step = -8;
        decreasing = exponential = true;
        target = ((v->adsr1 & 15) + 1) * 2048;
        break;
    case VOICE_ADSR_SUSTAIN:
        shift = (v->adsr2 >> 8) & 31;
        decreasing = (v->adsr2 & 0x4000) != 0;
        step = 7 - ((v->adsr2 >> 6) & 3);
        if (decreasing)
            step = -step - 1;
        exponential = (v->adsr2 & 0x8000) != 0;
        break;
    case VOICE_ADSR_RELEASE:
        shift = v->adsr2 & 31;
        step = -8;
        decreasing = true;
        exponential = (v->adsr2 & 0x20) != 0;
        break;
    case VOICE_ADSR_OFF:
    default:
        v->adsr_level = 0;
        return;
    }

    u_int increment = 0x8000u >> (shift > 11 ? shift - 11 : 0);
    step *= 1 << (shift < 11 ? 11 - shift : 0);
    if (exponential)
    {
        if (decreasing)
            step = (step * v->adsr_level) >> 15;
        else if (v->adsr_level > 0x6000)
            increment >>= 2;
    }
    // Very slow rates still advance the counter by one, matching the SPU2 reference.
    v->adsr_counter += increment != 0 ? increment : 1;
    if (v->adsr_counter >= 0x8000)
    {
        v->adsr_counter = 0;
        int level = v->adsr_level + step;
        v->adsr_level = level < 0 ? 0 : (level > ADSR_LEVEL_MAX ? ADSR_LEVEL_MAX : level);
    }

    if (v->adsr_phase == VOICE_ADSR_SUSTAIN)
    {
        if (v->adsr_level != 0)
            return;
    }
    else if (!(decreasing ? v->adsr_level <= target : v->adsr_level >= target))
    {
        return;
    }
    else if (v->adsr_phase != VOICE_ADSR_RELEASE)
    {
        v->adsr_phase = (VOICE_ADSR_PHASE)(v->adsr_phase + 1);
        return;
    }

    v->adsr_phase = VOICE_ADSR_OFF;
    BeginVoiceEnd(v->vNo);
}
static s32 GetVoiceAdsrLevel(VOICE *v)
{
    if (!VoiceAdsrConfigured(v)) return ADSR_LEVEL_MAX;
    AdvanceVoiceAdsr(v);
    return v->adsr_level;
}
static s32 ApplyEnvelopeToVolume(s32 volume, s32 envelope)
{ return s32((int64_t(volume) * envelope) >> 15); }
static s32 GetVoiceLeftVolume(const VOICE *v)
{
    return (s32)(((int64_t)mVolL[v->vNo / 24] * (int64_t)v->volL) / INT16_MAX);
}
static s32 GetVoiceRightVolume(const VOICE *v)
{
    return (s32)(((int64_t)mVolR[v->vNo / 24] * (int64_t)v->volR) / INT16_MAX);
}
static s16 ClampS32ToS16(s32 value)
{
    if (value > INT16_MAX)
    {
        return INT16_MAX;
    }

    if (value < INT16_MIN)
    {
        return INT16_MIN;
    }

    return (s16)value;
}
static bool DecodeVoiceBlock(int vNo, s16 *out, const s16 *saved = nullptr)
{
    VOICE *v = &voices[vNo];

    if (v->nax > kLastBlockStart)
    {
        info_log("Voice %d decode exceeded SPU RAM", vNo);
        StopVoicePlayback(vNo);
        return false;
    }

    const s16 *src = saved ? saved : &spuRam[v->nax];

    MikuPan_DecodeAdpcmBlock(out, src, v->histL, v->histR);
    v->nax += ADPCM_BLOCK_WORDS;

    loopEnd = (v->header & (1 << 8)) != 0;
    loopRepeat = (v->header & (1 << 9)) != 0;

    if (loopEnd)
    {
        v->nax = v->lsa;

        if (!loopRepeat)
        {
            BeginVoiceEnd(vNo);
        }
    }

    FillAdpcmHeader(vNo);
    MikuPan_SdVoiceReachedAddress(vNo, v->nax);
    return true;
}
static int StereoPairRightVoice(int vNo)
{
    if (vNo == 0)
    {
        return 1;
    }

    return -1;
}
static int StereoPairLeftVoice(int vNo)
{
    if (vNo == 1)
    {
        return 0;
    }

    return -1;
}
// Resample first, then apply register-clock envelopes to 48 kHz output frames.
// SDL keeps its band-limited resampler; pitch never changes the envelope clock.
static bool EnsureResampler(VOICE *v, int channels)
{
    if (v->resampler && v->resampler_channels != channels)
    {
        SDL_DestroyAudioStream(v->resampler);
        v->resampler = NULL;
    }
    if (!v->resampler)
    {
        SDL_AudioSpec spec{};
        spec.channels = channels;
        spec.format = SDL_AUDIO_S16;
        spec.freq = 48000;
        v->resampler = SDL_CreateAudioStream(&spec, &spec);
        v->resampler_channels = channels;
        v->resampler_flushed = false;
        v->frequency_ratio = 0;
    }
    if (!v->resampler) return false;
    float ratio = v->pitch / float(0x1000);
    if (ratio <= 0) ratio = 1.0f;
    if (ratio != v->frequency_ratio)
    {
        if (!SDL_SetAudioStreamFrequencyRatio(v->resampler, ratio)) return false;
        v->frequency_ratio = ratio;
    }
    return true;
}
#ifdef MIKUPAN_VOICE_NEON
// For a constant sustain, only the sample clock changes. The scalar path
// still handles every phase transition and every counter rollover.
static bool VoicePlateau(const VOICE *v, int frames, s32 &level, u_int &counter)
{
    counter = v->adsr_counter;
    level = ADSR_LEVEL_MAX;
    if (!VoiceAdsrConfigured(v))
        return true;
    if (v->adsr_phase != VOICE_ADSR_SUSTAIN || v->adsr_level <= 0)
        return false;
    level = v->adsr_level;
    const unsigned shift = (v->adsr2 >> 8) & 31;
    unsigned inc = 0x8000u >> (shift > 11 ? shift - 11 : 0);
    if ((v->adsr2 & 0xc000) == 0x8000 && level > 0x6000)
        inc >>= 2;
    counter += (inc ? inc : 1u) * frames;
    return counter < 0x8000u;
}

static bool MixVoicePlateau(int frames, VOICE *left, VOICE *right,
                            s32 ll, s32 lr, s32 rl, s32 rr)
{
    u_int lc, rc = 0;
    s32 le, re = 0;
    if (frames < 8 || !VoicePlateau(left, frames, le, lc) ||
        (right && !VoicePlateau(right, frames, re, rc)))
        return false;
    ll = ApplyEnvelopeToVolume(ll, le);
    lr = ApplyEnvelopeToVolume(lr, le);
    rl = ApplyEnvelopeToVolume(rl, re);
    rr = ApplyEnvelopeToVolume(rr, re);
    // VQDMULH is the signed Q15 product except for -32768 * -32768.
    // Preserve ApplyVolume's narrowing before the final saturating mix.
    if (ll < -32767 || ll > 32767 || lr < -32767 || lr > 32767 ||
        rl < -32767 || rl > 32767 || rr < -32767 || rr > 32767)
        return false;
    left->adsr_counter = lc;
    if (right)
        right->adsr_counter = rc;
    s16 *pcm = left->buffer;
    // Mono samples already occupy the upper half of the scratch buffer.
    int i = 0;
    for (; i + 8 <= frames; i += 8)
    {
        int16x8x2_t out;
        if (right)
        {
            const int16x8x2_t in = vld2q_s16(pcm + 2 * i);
            out.val[0] = vqaddq_s16(vqdmulhq_n_s16(in.val[0], ll), vqdmulhq_n_s16(in.val[1], rl));
            out.val[1] = vqaddq_s16(vqdmulhq_n_s16(in.val[0], lr), vqdmulhq_n_s16(in.val[1], rr));
        }
        else
        {
            const int16x8_t in = vld1q_s16(pcm + frames + i);
            out.val[0] = vqdmulhq_n_s16(in, ll);
            out.val[1] = vqdmulhq_n_s16(in, lr);
        }
        vst2q_s16(pcm + 2 * i, out);
    }
    for (; i < frames; ++i)
    {
        const s16 l = right ? pcm[2 * i] : pcm[frames + i];
        const s16 r = right ? pcm[2 * i + 1] : 0;
        pcm[2 * i] = ClampS32ToS16(ApplyVolume(l, ll) + ApplyVolume(r, rl));
        pcm[2 * i + 1] = ClampS32ToS16(ApplyVolume(l, lr) + ApplyVolume(r, rr));
    }
    return true;
}
#endif

static void MixOutput(int frames, VOICE *left, VOICE *right)
{
    s16 *pcm = left->buffer;
    const s32 ll = GetVoiceLeftVolume(left), lr = GetVoiceRightVolume(left);
    const s32 rl = right ? GetVoiceLeftVolume(right) : 0;
    const s32 rr = right ? GetVoiceRightVolume(right) : 0;
    if (!right) memmove(pcm + frames, pcm, frames * sizeof(s16));
#ifdef MIKUPAN_VOICE_NEON
    if (MixVoicePlateau(frames, left, right, ll, lr, rl, rr))
        return;
#endif
    for (int i = 0; i < frames; ++i)
    {
        const s16 l = right ? pcm[i * 2] : pcm[frames + i];
        const s16 r = right ? pcm[i * 2 + 1] : 0;
        const s32 le = GetVoiceAdsrLevel(left);
        const s32 re = right ? GetVoiceAdsrLevel(right) : 0;
        pcm[i * 2] = ClampS32ToS16(ApplyVolume(l, ApplyEnvelopeToVolume(ll, le))
            + ApplyVolume(r, ApplyEnvelopeToVolume(rl, re)));
        pcm[i * 2 + 1] = ClampS32ToS16(ApplyVolume(l, ApplyEnvelopeToVolume(lr, le))
            + ApplyVolume(r, ApplyEnvelopeToVolume(rr, re)));
    }
}
#ifdef MIKUPAN_BATCH_VOICES
// Decoding advances NAX and may raise IRQA. Never decode past an envelope
// that could stop a voice before the next block would have been requested.
static bool CanBatchVoice(const VOICE *v, int frames)
{
    if (!VoiceAdsrConfigured(v))
        return true;
    if (v->adsr_phase != VOICE_ADSR_SUSTAIN || v->adsr_level <= 0)
        return false;
    if (!(v->adsr2 & 0x4000))
        return true;
    const unsigned shift = (v->adsr2 >> 8) & 31;
    const unsigned inc = 0x8000u >> (shift > 11 ? shift - 11 : 0);
    return v->adsr_counter + (inc ? inc : 1u) * frames < 0x8000u;
}

static int VoiceBatchSize(const VOICE *left, const VOICE *right, int room, int remaining)
{
    // Keep the first submission prompt. Finish tiny writes one block at a time.
    if (room > VOICE_TARGET_QUEUE_BYTES / 4 - 128 || room < 64 ||
        remaining < 2 || !CanBatchVoice(left, room) ||
        (right && !CanBatchVoice(right, room)))
        return 1;
    // The resampler is drained here, but may be retaining input for its
    // filter. Count all pending source frames against this conservative
    // bound. One pitch unit exceeds the SDL integer-Hz truncation error.
    const int pitch = left->pitch ? left->pitch : 0x1000;
    const int pending = SDL_GetAudioStreamQueued(left->resampler);
    if (pending < 0)
        return 1;
    const int budget = ((room - 1) * (pitch - 1) >> 12) - pending / (right ? 4 : 2);
    int count = budget / ADPCM_BLOCK_SAMPLES;
    if (count < 2)
        return 1;
    if (count > remaining)
        count = remaining;
    return count < kVoiceBatchLimit ? count : kVoiceBatchLimit;
}
#endif

static void FillOutput(int leftNo, int rightNo)
{
    VOICE *left = &voices[leftNo];
    VOICE *right = rightNo >= 0 ? &voices[rightNo] : NULL;
    const int channels = right ? 2 : 1;
    if (!left->stream || !left->buffer || !EnsureResampler(left, channels))
    {
        StopVoicePlayback(leftNo);
        if (right) StopVoicePlayback(rightNo);
        return;
    }
    int blocks = 0;
    bool failed = false;
    while (true)
    {
        const int queued = SDL_GetAudioStreamQueued(left->stream);
        if (queued < 0) { failed = true; break; }
        if (queued >= VOICE_TARGET_QUEUE_BYTES) break;
        const int available = SDL_GetAudioStreamAvailable(left->resampler);
        if (available < 0) { failed = true; break; }
        const int room = (VOICE_TARGET_QUEUE_BYTES - queued) / 4;
        const int frames = available / (channels * int(sizeof(s16))) < room
            ? available / (channels * int(sizeof(s16))) : room;
        if (frames > 0)
        {
            const int bytes = frames * channels * int(sizeof(s16));
            if (SDL_GetAudioStreamData(left->resampler, left->buffer, bytes) != bytes)
            { failed = true; break; }
            MixOutput(frames, left, right);
            if (!SDL_PutAudioStreamData(left->stream, left->buffer, frames * 4))
            { failed = true; break; }
            continue;
        }
        if (!left->isPlaying || (right && !right->isPlaying))
        {
            BeginVoiceEnd(leftNo);
            if (right) BeginVoiceEnd(rightNo);
            if (!left->resampler_flushed)
            {
                if (!SDL_FlushAudioStream(left->resampler)) { failed = true; break; }
                left->resampler_flushed = true;
                continue;
            }
            if (!SDL_FlushAudioStream(left->stream)) failed = true;
            break;
        }
        if (blocks >= VOICE_MAX_BLOCKS_PER_FILL) break;
        int batch = 1;
#ifdef MIKUPAN_BATCH_VOICES
        batch = VoiceBatchSize(left, right, room, VOICE_MAX_BLOCKS_PER_FILL - blocks);
        // The stereo stream alternates 2 KiB halves. Submit prior blocks to
        // SDL before the last block raises IRQA, and submit that block alone.
        if (right && batch > 1)
        {
            constexpr unsigned half = 2048 / (ADPCM_BLOCK_WORDS * sizeof(s16));
            const unsigned index = (left->nax - left->ssa) / ADPCM_BLOCK_WORDS;
            const int prior = int(half - 1 - index % half);
            if (batch > prior) batch = prior ? prior : 1;
        }
#endif
        // SDL copies the input before returning. Reuse the voice's scratch
        // buffer and keep the original per-block order of both channels.
        int count = 0;
        do
        {
            s16 *dst = left->buffer + count * ADPCM_BLOCK_SAMPLES * channels;
            s16 a[ADPCM_BLOCK_SAMPLES], b[ADPCM_BLOCK_SAMPLES];
            // The left address notification can wake the streamer, which
            // refills both halves without taking voice_mutex. Capture the
            // matching right block before that notification can recycle it.
            s16 saved[ADPCM_BLOCK_WORDS];
            if (right && right->nax <= kLastBlockStart)
                memcpy(saved, &spuRam[right->nax], sizeof(saved));
            if (!DecodeVoiceBlock(leftNo, right ? a : dst) ||
                (right && !DecodeVoiceBlock(rightNo, b, saved)))
            { failed = true; break; }
            if (right)
                for (int i = 0; i < ADPCM_BLOCK_SAMPLES; ++i)
                {
                    dst[i * 2] = a[i];
                    dst[i * 2 + 1] = b[i];
                }
            ++count;
            ++blocks;
        } while (count < batch && left->isPlaying && (!right || right->isPlaying) &&
                 !(left->header & 0x100) && (!right || !(right->header & 0x100)) &&
                 left->nax < kLastBlockStart && (!right || right->nax < kLastBlockStart));
        if (failed || !SDL_PutAudioStreamData(left->resampler, left->buffer,
                                             count * ADPCM_BLOCK_SAMPLES * channels * int(sizeof(s16))))
        { failed = true; break; }
    }
    if (failed)
    {
        info_log("Voice %d audio submission failed: %s", leftNo, SDL_GetError());
        StopVoicePlayback(leftNo);
        if (right) StopVoicePlayback(rightNo);
        return;
    }
    if (left->endPending && left->resampler_flushed
        && SDL_GetAudioStreamAvailable(left->resampler) == 0
        && SDL_GetAudioStreamQueued(left->stream) <= 0)
    {
        FinishVoicePlayback(leftNo);
        if (right) FinishVoicePlayback(rightNo);
    }
}
void VoiceRun()
{
    LockVoices();
#ifdef MIKUPAN_BATCH_VOICES
    MikuPan_SdLatchVoiceControls();
#endif
    RefreshVoiceStreamGains();
    for (int i = 0; i < VOICE_NUM; ++i)
    {
        VOICE *v = &voices[i];
        if (!v->isPlaying && !v->endPending) continue;
        const int partner = StereoPairLeftVoice(i);
        if (partner >= 0 && (voices[partner].isPlaying || voices[partner].endPending)) continue;
        const int right = StereoPairRightVoice(i);
        const bool paired = right >= 0 && ((voices[right].isPlaying && v->isPlaying)
            || (v->endPending && v->resampler_channels == 2));
        FillOutput(i, paired ? right : -1);
    }
    UnlockVoices();
}
static void KeyOnUnlocked(int vNo)
{
    if (vNo < 0 || vNo >= VOICE_NUM)
    {
        return;
    }

    VOICE *v = &voices[vNo];
    if (!EnsureVoiceStream(v))
    {
        StopVoicePlayback(vNo);
        return;
    }

    v->endPending = false;
    if (vNo >= 24 && vNo < 48)
    {
        iop_stat.sev_stat[vNo - 24].status = VOICE_USE;
    }

    v->histL[0] = 0;
    v->histL[1] = 0;
    v->histR[0] = 0;
    v->histR[1] = 0;
    v->nax = v->ssa;
    v->adsr_level = 0;
    v->adsr_counter = 0;
    v->adsr_phase = VOICE_ADSR_ATTACK;
    if (v->resampler) SDL_ClearAudioStream(v->resampler);
    v->resampler_flushed = false;
    v->frequency_ratio = 0.0f;
    SDL_ClearAudioStream(v->stream);
    if (v->buffer != NULL)
    {
        memset(v->buffer, 0, VOICE_BUFFER_BYTES);
    }

    v->isPlaying = true;
    FillAdpcmHeader(vNo);
}

void Key_On(int vNo)
{
    LockVoices();
    KeyOnUnlocked(vNo);
    UnlockVoices();
}

static void KeyOffUnlocked(int vNo)
{
    if (vNo < 0 || vNo >= VOICE_NUM)
    {
        return;
    }

    info_log("Key_Off vNo=%d", vNo);
    VOICE *v = &voices[vNo];

    if (!v->isPlaying || !VoiceAdsrConfigured(v))
    {
        StopVoicePlayback(vNo);
        v->adsr_level = 0;
        v->adsr_phase = VOICE_ADSR_OFF;
        if (v->stream)
        {
            SDL_ClearAudioStream(v->stream);
        }
        if (v->buffer != NULL)
        {
            memset(v->buffer, 0, VOICE_BUFFER_BYTES);
        }
        return;
    }

    if (v->adsr_level <= 0 || v->adsr_level > ADSR_LEVEL_MAX)
    {
        v->adsr_level = ADSR_LEVEL_MAX;
    }

    v->adsr_counter = 0;
    v->adsr_phase = VOICE_ADSR_RELEASE;
}

void Key_Off(int vNo)
{
    LockVoices();
    KeyOffUnlocked(vNo);
    UnlockVoices();
}

void VoiceSetKeySwitchLocked(int core, u_int value, int key_on)
{
    for (int voice = 0; voice < 24; voice++)
    {
        if ((value & (1u << voice)) == 0)
        {
            continue;
        }

        int voice_index = core * 24 + voice;
        if (voice_index >= VOICE_NUM)
        {
            continue;
        }

        if (key_on)
        {
            KeyOnUnlocked(voice_index);
        }
        else
        {
            KeyOffUnlocked(voice_index);
        }
    }
}

static void CloseVoiceUnlocked(int vNo)
{
    if (vNo < 0 || vNo >= VOICE_NUM)
    {
        return;
    }

    VOICE *v = &voices[vNo];

    v->isPlaying = false;
    v->endPending = false;
    v->size = 0;
    v->adsr_level = 0;
    v->adsr_phase = VOICE_ADSR_OFF;

    if (v->stream != NULL)
    {
        SDL_DestroyAudioStream(v->stream);
        v->stream = NULL;
    }
    if (v->resampler) { SDL_DestroyAudioStream(v->resampler); v->resampler = NULL; }
    free(v->buffer);
    v->buffer = NULL;
    if (vNo >= 24 && vNo < 48)
    {
        iop_stat.sev_stat[vNo - 24].status = VOICE_FREE;
    }
}

void CloseVoice(int vNo)
{
    LockVoices();
    CloseVoiceUnlocked(vNo);
    UnlockVoices();
}

static void CloseVoicesUnlocked(void)
{
    for (int i = 0; i < VOICE_NUM; i++)
    {
        if (i < 24)
        {
            iop_stat.sev_stat[i].status = VOICE_FREE;
        }
        voices[i].isPlaying = false;
        voices[i].endPending = false;
        voices[i].size = 0;
        voices[i].adsr_level = 0;
        voices[i].adsr_phase = VOICE_ADSR_OFF;
        if (voices[i].stream != NULL)
        {
            SDL_DestroyAudioStream(voices[i].stream);
            voices[i].stream = NULL;
        }
        if (voices[i].resampler) { SDL_DestroyAudioStream(voices[i].resampler); voices[i].resampler = NULL; }
        free(voices[i].buffer);
        voices[i].buffer = NULL;
    }
    ClearAudioBuffer();
}

void CloseVoices()
{
    LockVoices();
    CloseVoicesUnlocked();
    UnlockVoices();
}

void FillAdpcmHeader(int vNo)
{
    VOICE *v = &voices[vNo];
    u16 *bytes = (u16 *) spuRam;
    if (v->nax >= sizeof(spuRam) / sizeof(spuRam[0]))
    {
        StopVoicePlayback(vNo);
        v->header = 0;
        return;
    }
    v->header = bytes[v->nax & ~0x7];

    if (v->header & (1 << 10))
    {
        v->lsa = v->nax & ~0x7;
    }
}

MIKUPAN_NAMESPACE_END
