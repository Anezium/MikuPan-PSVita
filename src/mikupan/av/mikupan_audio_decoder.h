#include "mikupan/mikupan_region.h"
#ifndef MIKUPAN_AUDIO_DECODER_H
#define MIKUPAN_AUDIO_DECODER_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

struct SDL_IOStream;

MIKUPAN_NAMESPACE_BEGIN

/// Byte FIFO consumed from the front. A read cursor keeps `pop()` from moving
/// the remaining bytes on every call; the buffer is compacted only once the
/// consumed prefix is large enough to be worth the move, which keeps the
/// per-byte cost constant while the queue is drained packet after packet.
class MikupanByteQueue
{
public:
    size_t Size() const { return bytes_.size() - read_; }
    bool Empty() const { return Size() == 0; }
    const uint8_t *Data() const { return bytes_.data() + read_; }

    /// `source` must not point into this queue.
    void Append(const void *source, size_t count)
    {
        if (count == 0)
        {
            return;
        }

        std::memcpy(AppendUninitialised(count), source, count);
    }

    /// Grows the queue by `count` bytes and hands back the writable tail.
    uint8_t *AppendUninitialised(size_t count)
    {
        if (count == 0)
        {
            return bytes_.data() + bytes_.size();
        }

        if (read_ != 0 && bytes_.size() + count > bytes_.capacity())
        {
            // Growing would reallocate anyway, so reclaim the consumed prefix.
            bytes_.erase(bytes_.begin(), bytes_.begin() + read_);
            read_ = 0;
        }

        const size_t offset = bytes_.size();
        bytes_.resize(offset + count);
        return bytes_.data() + offset;
    }

    void Consume(size_t count)
    {
        read_ += std::min(count, Size());
        Compact();
    }

    void Read(void *destination, size_t count)
    {
        count = std::min(count, Size());
        if (count != 0)
        {
            std::memcpy(destination, bytes_.data() + read_, count);
        }

        Consume(count);
    }

private:
    static constexpr size_t CompactThreshold = 4096;

    void Compact()
    {
        if (read_ == bytes_.size())
        {
            bytes_.clear();
            read_ = 0;
        }
        else if (read_ >= CompactThreshold || read_ * 2 >= bytes_.size())
        {
            bytes_.erase(bytes_.begin(), bytes_.begin() + read_);
            read_ = 0;
        }
    }

    std::vector<uint8_t> bytes_;
    size_t read_ = 0;
};

class MikupanAudioDecoder {
public:
    explicit MikupanAudioDecoder(const char* path);
    ~MikupanAudioDecoder();

    bool pump(size_t minBytes);
    size_t pop(uint8_t* dst, size_t maxBytes);
    
    int get_rate() const { return haveHeader_ ? (int)header_.rate : 0; }
    int get_channels() const { return haveHeader_ ? (int)header_.channels : 0; }

private:
    struct SS2Header {
        uint32_t type       = 0;
        uint32_t rate       = 0;
        uint32_t channels   = 0;
        uint32_t interleave = 0;
    };

    static uint16_t rd_be16(const uint8_t* p) {
        return (uint16_t(p[0]) << 8) | uint16_t(p[1]);
    }

    static uint32_t rd_le32(const uint8_t* p) {
        return (uint32_t(p[0])      ) |
               (uint32_t(p[1]) <<  8) |
               (uint32_t(p[2]) << 16) |
               (uint32_t(p[3]) << 24);
    }

    bool readN(uint8_t* dst, size_t n);
    bool findStartCode(uint8_t sid);
    bool readNextPrivateStream1PES();

    void parseAccumulatedPayload();
    void convertRawToPCM();

private:
    SDL_IOStream* file_ = nullptr;
    bool eof_ = false;

    bool haveHeader_ = false;
    bool haveBody_   = false;

    SS2Header header_{};
    uint32_t bodyRemaining_ = 0;

    MikupanByteQueue payloadAcc_;
    MikupanByteQueue rawAudio_;
    MikupanByteQueue pcmOut_;
    std::vector<uint8_t> payloadScratch_;
};


MIKUPAN_NAMESPACE_END
#endif // MIKUPAN_AUDIO_DECODER_H