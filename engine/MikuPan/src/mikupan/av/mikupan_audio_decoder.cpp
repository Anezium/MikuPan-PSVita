#include "mikupan/mikupan_region.h"
#include "mikupan_audio_decoder.h"

#include "mikupan/debug/mikupan_logging.h"
#include "mikupan/io/mikupan_file.h"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_iostream.h>

#include <algorithm>
#include <cstring>


MIKUPAN_NAMESPACE_BEGIN

static constexpr uint8_t START_CODE[3] = {0x00, 0x00, 0x01};
static constexpr uint8_t PRIVATE_STREAM1 = 0xBD;

MikupanAudioDecoder::MikupanAudioDecoder(const char* path)
{
    file_ = MikuPan_OpenStream(path);
    if (!file_)
    {
        info_log("[AUDIO] Cannot open %s: %s", path, SDL_GetError());
        eof_ = true;
    }
}

MikupanAudioDecoder::~MikupanAudioDecoder()
{
    if (file_)
    {
        SDL_CloseIO(file_);
    }
}

bool MikupanAudioDecoder::readN(uint8_t* dst, size_t n)
{
    while (n > 0)
    {
        const size_t got = SDL_ReadIO(file_, dst, n);
        if (got == 0)
        {
            eof_ = true;
            return false;
        }

        dst += got;
        n -= got;
    }

    return true;
}

bool MikupanAudioDecoder::findStartCode(uint8_t sid)
{
    constexpr size_t READ_CHUNK = 16 * 1024;
    uint8_t buffer[READ_CHUNK + 3];
    size_t carry = 0;

    while (!eof_)
    {
        size_t n = SDL_ReadIO(file_, buffer + carry, READ_CHUNK);
        if (n == 0)
        {
            eof_ = true;
            return false;
        }

        size_t total = carry + n;

        for (size_t i = 0; i + 4 <= total; i++)
        {
            if (!std::memcmp(buffer + i, START_CODE, 3)
                && buffer[i + 3] == sid)
            {
                size_t unread = total - (i + 4);

                if (unread != 0
                    && SDL_SeekIO(file_, -(Sint64) unread, SDL_IO_SEEK_CUR) < 0)
                {
                    eof_ = true;
                    return false;
                }

                return true;
            }
        }

        carry = total < 3 ? total : 3;
        if (carry != 0)
        {
            std::memmove(buffer, buffer + total - carry, carry);
        }
    }

    return false;
}

static size_t findSig(const MikupanByteQueue& b, const char sig[4])
{
    if (b.Size() < 4)
    {
        return SIZE_MAX;
    }

    const uint8_t* data = b.Data();
    const size_t size = b.Size();
    for (size_t i = 0; i + 4 <= size; i++)
    {
        if (!memcmp(data + i, sig, 4))
        {
            return i;
        }
    }

    return SIZE_MAX;
}

bool MikupanAudioDecoder::readNextPrivateStream1PES()
{
    if (!findStartCode(PRIVATE_STREAM1))
    {
        return false;
    }

    uint8_t lenbe[2];
    if (!readN(lenbe, 2))
    {
        return false;
    }

    uint16_t pesLen = rd_be16(lenbe);
    if (!pesLen)
    {
        return false;
    }

    uint8_t hdr[3];
    if (!readN(hdr, 3))
    {
        return false;
    }

    uint8_t hdrLen = hdr[2];

    if (hdrLen)
    {
        if (SDL_SeekIO(file_, hdrLen, SDL_IO_SEEK_CUR) < 0)
        {
            return false;
        }
    }

    int payloadLen = pesLen - 3 - hdrLen;
    if (payloadLen <= 0)
    {
        return true;
    }

    // Reused across packet reads so decoding a movie does not allocate per PES.
    payloadScratch_.resize(static_cast<size_t>(payloadLen));

    if (!readN(payloadScratch_.data(), static_cast<size_t>(payloadLen)))
    {
        return false;
    }

    /* saltar prefijo FF A0 00 00 */
    size_t skip = 0;
    const uint8_t* payload = payloadScratch_.data();
    if (payloadLen >= 4 && payload[0] == 0xFF && payload[1] == 0xA0
        && payload[2] == 0x00 && payload[3] == 0x00)
    {
        skip = 4;
    }

    payloadAcc_.Append(payload + skip, static_cast<size_t>(payloadLen) - skip);

    return true;
}

void MikupanAudioDecoder::parseAccumulatedPayload()
{
    while (true)
    {
        if (!haveHeader_)
        {
            size_t p = findSig(payloadAcc_, "SShd");
            if (p == SIZE_MAX || p + 32 > payloadAcc_.Size())
            {
                return;
            }

            const uint8_t* acc = payloadAcc_.Data();
            size_t o = p + 8;

            header_.type = rd_le32(acc + o);
            o += 4;
            header_.rate = rd_le32(acc + o);
            o += 4;
            header_.channels = rd_le32(acc + o);
            o += 4;
            header_.interleave = rd_le32(acc + o);

            haveHeader_ = true;

            payloadAcc_.Consume(o + 12);

            info_log("[AUDIO] type=%u rate=%u ch=%u interleave=%u",
                     header_.type, header_.rate, header_.channels,
                     header_.interleave);

            continue;
        }

        if (!haveBody_)
        {
            size_t p = findSig(payloadAcc_, "SSbd");
            if (p == SIZE_MAX || p + 8 > payloadAcc_.Size())
            {
                return;
            }

            bodyRemaining_ = rd_le32(payloadAcc_.Data() + p + 4);
            haveBody_ = true;

            payloadAcc_.Consume(p + 8);

            info_log("[AUDIO] audio bytes: %u", bodyRemaining_);

            continue;
        }

        if (!bodyRemaining_ || payloadAcc_.Empty())
        {
            return;
        }

        size_t take = std::min((size_t) bodyRemaining_, payloadAcc_.Size());

        rawAudio_.Append(payloadAcc_.Data(), take);

        payloadAcc_.Consume(take);

        bodyRemaining_ -= take;

        convertRawToPCM();
    }
}

void MikupanAudioDecoder::convertRawToPCM()
{
    if (header_.channels != 2 || header_.type == 2)
    {
        return;
    }

    size_t inter = header_.interleave;
    if (!inter || inter % 2)
    {
        return;
    }

    size_t frame = inter * 2;
    size_t usable = (rawAudio_.Size() / frame) * frame;

    if (!usable)
    {
        return;
    }

    const uint8_t* raw = rawAudio_.Data();
    uint8_t* dst = pcmOut_.AppendUninitialised(usable);

    for (size_t b = 0; b < usable; b += frame)
    {
        const uint8_t* L = raw + b;
        const uint8_t* R = raw + b + inter;

        for (size_t i = 0; i < inter; i += 2)
        {
            *dst++ = L[i];
            *dst++ = L[i + 1];
            *dst++ = R[i];
            *dst++ = R[i + 1];
        }
    }

    rawAudio_.Consume(usable);
}

bool MikupanAudioDecoder::pump(size_t minBytes)
{
    if (!file_ || eof_)
    {
        return false;
    }
    if (haveHeader_ && header_.type == 2)
    {
        return false;
    }

    while (pcmOut_.Size() < minBytes && !eof_)
    {
        if (!readNextPrivateStream1PES())
        {
            break;
        }

        parseAccumulatedPayload();
    }

    return !pcmOut_.Empty();
}

size_t MikupanAudioDecoder::pop(uint8_t* dst, size_t maxBytes)
{
    size_t n = std::min(maxBytes, pcmOut_.Size());

    pcmOut_.Read(dst, n);

    return n;
}

MIKUPAN_NAMESPACE_END
