#include "mikupan_compact.h"
#include "mikupan/bake/mikupan_bake_format.h"

#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_stdinc.h>
#include <algorithm>
#include <bitset>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <memory>
#include <new>
#include <zlib.h>
#include <zstd.h>

MIKUPAN_NAMESPACE_BEGIN
namespace MikuPanCompact
{
namespace
{
using namespace MikuPanBake;
using Stream = std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)>;
constexpr uint32_t kChunk = 65536;
enum Codec : uint32_t { Zero, Raw, Zstd, Palette, Base, Delta };

// Little endian. The header checksum covers the optional outer MPTX header
// followed by every byte up to (but excluding) header_crc.
struct Header
{
    char magic[8];
    uint32_t version, logical, limit, count, physical, table_crc;
    uint32_t base_size, base_crc, pad, header_crc;
};
struct Record
{
    uint32_t start, codec, offset, stored, reference, checksum;
};
static_assert(sizeof(Header) == 48 && sizeof(Record) == 24);

bool ReadAt(SDL_IOStream* file, uint32_t pos, void* dst, size_t size)
{
    if (SDL_SeekIO(file, pos, SDL_IO_SEEK_SET) != pos) return false;
    auto* out = static_cast<uint8_t*>(dst);
    while (size)
    {
        const size_t got = SDL_ReadIO(file, out, size);
        if (!got) return false;
        size -= got;
        out += got;
    }
    return true;
}

uint32_t Checksum(const void* data, size_t size, uint32_t seed = 0)
{
    return crc32(seed, static_cast<const Bytef*>(data), size);
}

SDL_IOStream* Open(const char* path, bool texture, const char* base_path, PackHeader* identity = nullptr);

struct Decoder
{
    struct Slot
    {
        uint64_t age = 0;
        uint32_t id = UINT32_MAX;
        uint8_t bytes[kChunk];
    };
    Slot cache[8];
    std::bitset<65536> reported;
    uint64_t age = 0;
    uint8_t input[kChunk];
    uint8_t palette[2 + 256 * 4 + kChunk / 4];
    std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> context{ZSTD_createDCtx(), ZSTD_freeDCtx};
};

struct Reader
{
    Stream file{nullptr, SDL_CloseIO};
    Stream base{nullptr, SDL_CloseIO};
    PackHeader pack{};
    Header h{};
    std::unique_ptr<Record[]> table;
    std::unique_ptr<Decoder> decoder;
    std::string path;
    std::mutex mutex;
    bool failed = false;
    bool warned = false;
    Sint64 position = 0;

    uint32_t Length(uint32_t i) const
    {
        return (i + 1 == h.count ? h.logical : table[i + 1].start) - table[i].start;
    }

    bool InitHeader(bool texture, const char* base_path, uint32_t physical)
    {
        const uint32_t prefix = texture ? sizeof(pack) : 0;
        if ((texture && !ReadAt(file.get(), prefix, &h, sizeof(h))) ||
            std::memcmp(h.magic, texture ? "MPTXIDX5" : "MPBDZSTD", 8) ||
            h.version != 1 || h.limit != kChunk || !h.count || h.count > 65536 ||
            h.logical <= prefix || h.logical > 0x80000000u || h.physical != physical ||
            h.pad > 1 || (texture ? h.pad != 0 : (h.logical % 2048 || !(physical % 2048))) ||
            Checksum(&h, offsetof(Header, header_crc), Checksum(&pack, prefix)) != h.header_crc)
            return false;

        if (prefix + sizeof(h) + h.count * sizeof(Record) + h.pad > physical) return false;
        if (texture)
        {
            pack.version = kPackVersion;
            pack.pack_size = h.logical;
        }
        if (h.base_size)
        {
            if (!texture || !base_path) return false;
            // Take the reconstructed v4 identity directly. Reading even one
            // logical byte here would force the base index and decoder in.
            PackHeader identity;
            base.reset(Open(base_path, true, nullptr, &identity));
            if (!base || identity.pack_size != h.base_size ||
                Checksum(&identity, sizeof(identity)) != h.base_crc)
            {
                std::fprintf(stderr, "%s: invalid texture base %s\n", path.c_str(), base_path);
                return false;
            }
        }
        else if (h.base_crc) return false;
        return true;
    }

    bool FailIndex(const char* reason, uint32_t id = UINT32_MAX)
    {
        failed = true;
        if (id == UINT32_MAX)
            std::fprintf(stderr, "%s: compact index: %s\n", path.c_str(), reason);
        else
            std::fprintf(stderr, "%s: record %u codec %u: %s\n",
                         path.c_str(), unsigned(id), unsigned(table[id].codec), reason);
        table.reset();
        decoder.reset();
        return false;
    }

    bool RetryIndex(const char* reason)
    {
        if (!warned)
        {
            std::fprintf(stderr, "%s: compact index: %s\n", path.c_str(), reason);
            warned = true;
        }
        table.reset();
        decoder.reset();
        return false;
    }

    // Under the cursor lock. Only malformed indexes fail permanently.
    bool InitIndex()
    {
        if (failed) return false;
        if (decoder) return true;
        const bool texture = pack.version == kPackVersion;
        const uint32_t prefix = texture ? sizeof(pack) : 0;
        const uint32_t physical = h.physical;
        const uint32_t bytes = h.count * sizeof(Record);
        const uint32_t payload = prefix + sizeof(h) + bytes;
        table.reset(new (std::nothrow) Record[h.count]);
        if (!table) return RetryIndex("allocation failed");
        if (!ReadAt(file.get(), prefix + sizeof(h), table.get(), bytes))
            return RetryIndex("short read");
        if (Checksum(table.get(), bytes) != h.table_crc) return FailIndex("CRC mismatch");
        if (table[0].start != prefix) return FailIndex("invalid first offset", 0);

        uint32_t end = payload;
        for (uint32_t i = 0; i < h.count; ++i)
        {
            const Record& r = table[i];
            const uint32_t n = Length(i);
            if (r.start >= h.logical || !n || n > kChunk ||
                (!texture && (n % 2048 || r.codec > Zstd)) || r.codec > Delta)
                return FailIndex("invalid length or codec", i);
            if (r.codec == Base || r.codec == Delta)
            {
                if (!base || r.reference < sizeof(pack) ||
                    uint64_t(r.reference) + n > h.base_size) return FailIndex("invalid base reference", i);
            }
            else if (r.reference) return FailIndex("unexpected reference", i);
            if (r.codec == Zero || r.codec == Base)
            {
                if (r.offset || r.stored) return FailIndex("unexpected payload", i);
                continue;
            }
            // A tiny P8 image may need more bytes for its frame and
            // palette than its decoded pixels. The input buffer still caps it.
            if (r.offset < payload || r.offset > end || !r.stored || r.stored > kChunk ||
                (r.codec == Raw && r.stored != n) ||
                ((r.codec == Zstd || r.codec == Delta) && r.stored >= n) ||
                (r.codec == Palette && n % 4) ||
                uint64_t(r.offset) + r.stored > physical - h.pad)
                return FailIndex("invalid payload bounds", i);
            if (r.offset == end) end += r.stored;
            else if (r.offset + r.stored > end) return FailIndex("partial overlap", i);
        }
        if (end != physical - h.pad) return FailIndex("invalid payload end");
        decoder.reset(new (std::nothrow) Decoder);
        if (!decoder || !decoder->context) return RetryIndex("decoder allocation failed");
        return true;
    }

    const char* Decode(const Record& r, uint8_t* dst, uint32_t size)
    {
        auto& d = *decoder;
        if (r.codec == Zero)
        {
            std::memset(dst, 0, size);
            return nullptr;
        }
        if (r.codec == Base) return ReadAt(base.get(), r.reference, dst, size) ? nullptr : "base read failed";
        if (r.codec == Raw) return ReadAt(file.get(), r.offset, dst, size) ? nullptr : "short read";
        if (!ReadAt(file.get(), r.offset, d.input, r.stored)) return "short read";
        if (r.codec == Palette)
        {
            const size_t got = ZSTD_decompressDCtx(d.context.get(), d.palette,
                                                   sizeof(d.palette), d.input, r.stored);
            if (ZSTD_isError(got)) return ZSTD_getErrorName(got);
            if (got < 2) return "short Zstd palette";
            const unsigned count = d.palette[0] | (unsigned(d.palette[1]) << 8);
            if (!count || count > 256 || got != 2 + count * 4 + size / 4) return "invalid palette length";
            const auto* indices = d.palette + 2 + count * 4;
            for (unsigned j = 0; j < size / 4; ++j)
            {
                if (indices[j] >= count) return "invalid palette index";
                std::memcpy(dst + j * 4, d.palette + 2 + indices[j] * 4, 4);
            }
            return nullptr;
        }
        const auto got = ZSTD_decompressDCtx(d.context.get(), dst, size, d.input, r.stored);
        if (ZSTD_isError(got)) return ZSTD_getErrorName(got);
        if (got != size) return "Zstd size mismatch";
        if (r.codec == Delta)
        {
            if (!ReadAt(base.get(), r.reference, d.input, size)) return "base read failed";
            for (unsigned j = 0; j < size; ++j) dst[j] ^= d.input[j];
        }
        return nullptr;
    }

    const uint8_t* Load(uint32_t id)
    {
        auto* slot = &decoder->cache[0];
        for (auto& s : decoder->cache)
        {
            if (s.id == id)
            {
                s.age = ++decoder->age;
                return s.bytes;
            }
            if (s.age < slot->age) slot = &s;
        }
        slot->id = UINT32_MAX;
        const Record& r = table[id];
        const uint32_t n = Length(id);
        const char* error = Decode(r, slot->bytes, n);
        if (!error && Checksum(slot->bytes, n) != r.checksum) error = "CRC mismatch";
        if (error)
        {
            if (!decoder->reported[id])
            {
                decoder->reported[id] = true;
                std::fprintf(stderr, "%s: chunk %u codec %u: %s\n",
                             path.c_str(), unsigned(id), unsigned(r.codec), error);
            }
            return nullptr;
        }
        slot->id = id;
        slot->age = ++decoder->age;
        return slot->bytes;
    }
};

Sint64 SDLCALL Size(void* ctx)
{
    return static_cast<Reader*>(ctx)->h.logical;
}

Sint64 SDLCALL Seek(void* ctx, Sint64 offset, SDL_IOWhence whence)
{
    auto& r = *static_cast<Reader*>(ctx);
    std::lock_guard<std::mutex> lock(r.mutex);
    Sint64 start = 0;
    if (whence == SDL_IO_SEEK_CUR) start = r.position;
    else if (whence == SDL_IO_SEEK_END) start = r.h.logical;
    else if (whence != SDL_IO_SEEK_SET) return -1;
    if (offset < -start || offset > INT64_MAX - start) return -1;
    return r.position = start + offset;
}

size_t SDLCALL Read(void* ctx, void* dst, size_t size, SDL_IOStatus* status)
{
    auto& r = *static_cast<Reader*>(ctx);
    std::lock_guard<std::mutex> lock(r.mutex);
    if (size && r.position < r.h.logical && !r.InitIndex())
    {
        *status = SDL_IO_STATUS_ERROR;
        return 0;
    }
    size_t done = 0;
    while (done < size && r.position < r.h.logical)
    {
        const uint32_t pos = r.position;
        const uint8_t* data;
        size_t available;
        if (pos < r.table[0].start)
        {
            data = reinterpret_cast<const uint8_t*>(&r.pack) + pos;
            available = sizeof(r.pack) - pos;
        }
        else
        {
            const Record* first = r.table.get();
            const auto* next = std::upper_bound(first, first + r.h.count, pos,
                [](uint32_t value, const Record& rec) { return value < rec.start; });
            const uint32_t id = next - first - 1;
            data = r.Load(id);
            if (!data)
            {
                *status = SDL_IO_STATUS_ERROR;
                return done;
            }
            const uint32_t skip = pos - first[id].start;
            data += skip;
            available = r.Length(id) - skip;
        }
        const size_t take = std::min(size - done, available);
        std::memcpy(static_cast<uint8_t*>(dst) + done, data, take);
        done += take;
        r.position += take;
    }
    if (done < size) *status = SDL_IO_STATUS_EOF;
    return done;
}

bool SDLCALL Close(void* ctx)
{
    delete static_cast<Reader*>(ctx);
    return true;
}

SDL_IOStream* Open(const char* path, bool texture, const char* base_path, PackHeader* identity)
{
    std::unique_ptr<Reader> r(new (std::nothrow) Reader);
    if (!r || !path || !*path) return nullptr;
    r->file.reset(SDL_IOFromFile(path, "rb"));
    if (!r->file) return nullptr;
    const Sint64 size = SDL_GetIOSize(r->file.get());
    if (size <= 0 || size > UINT32_MAX) return nullptr;
    bool legacy;
    if (texture)
    {
        const auto& p = r->pack;
        if (!ReadAt(r->file.get(), 0, &r->pack, sizeof(p)) ||
            std::memcmp(p.magic, kPackMagic, 4) || p.pack_size != uint64_t(size) ||
            (p.version != kPackVersion && p.version != kCompactPackVersion))
            return nullptr;
        legacy = p.version == kPackVersion;
    }
    else
    {
        if (!ReadAt(r->file.get(), 0, &r->h, sizeof(r->h))) return nullptr;
        legacy = std::memcmp(r->h.magic, "MPBDZSTD", 8) != 0;
        if (legacy && size % 2048) return nullptr;
    }
    if (!legacy)
    {
        r->path = path;
        if (!r->InitHeader(texture, base_path, size)) return nullptr;
    }
    if (identity) *identity = r->pack;
    if (legacy)
    {
        if (SDL_SeekIO(r->file.get(), 0, SDL_IO_SEEK_SET) != 0) return nullptr;
        return r->file.release();
    }
    SDL_IOStreamInterface iface;
    SDL_INIT_INTERFACE(&iface);
    iface.size = Size;
    iface.seek = Seek;
    iface.read = Read;
    iface.close = Close;
    auto* io = SDL_OpenIO(&iface, r.get());
    if (io) r.release();
    return io;
}
}

bool IsArchive(const char* path)
{
    if (!path) return false;
    const char* name = path;
    for (; *path; ++path)
        if (*path == '/' || *path == '\\') name = path + 1;
    return SDL_strcasecmp(name, "IMG_BD.BIN") == 0;
}

SDL_IOStream* OpenArchive(const char* path)
{
    return Open(path, false, nullptr);
}

SDL_IOStream* OpenTexture(const char* path, const char* base_path)
{
    return Open(path, true, base_path);
}
}
MIKUPAN_NAMESPACE_END
