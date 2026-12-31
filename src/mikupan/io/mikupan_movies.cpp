#include "mikupan_compact.h"

#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_stdinc.h>
#include <algorithm>
#include <bitset>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <zlib.h>
#include <zstd.h>

MIKUPAN_NAMESPACE_BEGIN
namespace MikuPanCompact
{
namespace
{
constexpr uint32_t Chunk = 65536, External = 1u << 31, MaxMovie = 256u << 20;
using Stream = std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)>;

struct Header
{
    char magic[8];
    uint32_t version, chunk, count, physical, base_size, base_crc, dir_crc, crc;
};
struct Entry
{
    char name[32];
    uint32_t size, length[3], index, crc;
};
struct Block
{
    uint32_t start[3], crc;
};
struct Piece
{
    uint32_t offset, stored, crc;
};
static_assert(sizeof(Header) == 40 && sizeof(Entry) == 56 &&
              sizeof(Block) == 16 && sizeof(Piece) == 12);

uint32_t Count(uint32_t n) { return (n + Chunk - 1) / Chunk; }
uint32_t Pieces(const Entry& e)
{
    return Count(e.length[0]) + Count(e.length[1]) + Count(e.length[2]);
}

uint32_t Crc(const void* ptr, size_t n, uint32_t seed = 0)
{
    return crc32(seed, static_cast<const Bytef*>(ptr), n);
}

bool ReadAt(SDL_IOStream* io, uint32_t at, void* ptr, size_t n)
{
    if (SDL_SeekIO(io, at, SDL_IO_SEEK_SET) != at) return false;
    auto* out = static_cast<uint8_t*>(ptr);
    while (n)
    {
        const auto got = SDL_ReadIO(io, out, n);
        if (!got) return false;
        n -= got;
        out += got;
    }
    return true;
}

struct Container
{
    Stream io{nullptr, SDL_CloseIO};
    std::string path;
    Header h{};
    std::unique_ptr<Entry[]> entries;

    uint32_t First() const { return sizeof(Header) + h.count * sizeof(Entry); }

    bool Open(const std::string& filename, bool overlay)
    {
        path = filename;
        io.reset(SDL_IOFromFile(path.c_str(), "rb"));
        if (!io || !ReadAt(io.get(), 0, &h, sizeof(h)) ||
            std::memcmp(h.magic, "MPVMOVIE", 8) || h.version != 1 || h.chunk != Chunk ||
            !h.count || h.count > 90 || h.physical != SDL_GetIOSize(io.get()) ||
            bool(h.base_size) != overlay || (!overlay && h.base_crc) ||
            Crc(&h, offsetof(Header, crc)) != h.crc)
            return false;
        entries.reset(new (std::nothrow) Entry[h.count]);
        const uint32_t bytes = sizeof(Entry) * h.count;
        if (!entries || !ReadAt(io.get(), sizeof(h), entries.get(), bytes) ||
            Crc(entries.get(), bytes) != h.dir_crc) return false;

        uint64_t end = First();
        for (uint32_t i = 0; i < h.count; ++i)
        {
            const Entry& e = entries[i];
            if (e.name[31] || !e.name[0] || !e.size || e.size > MaxMovie ||
                e.length[0] + uint64_t(e.length[1]) > e.size ||
                !e.length[2] || e.length[2] > MaxMovie || e.index < end)
                return false;
            for (uint32_t j = 0; j < i; ++j)
                if (!SDL_strcasecmp(e.name, entries[j].name)) return false;
            end = uint64_t(e.index) + Count(e.size) * sizeof(Block) + Pieces(e) * sizeof(Piece);
            if (end > h.physical) return false;
        }
        return end == h.physical;
    }

    const Entry* Find(const char* name) const
    {
        for (uint32_t i = 0; i < h.count; ++i)
            if (!SDL_strcasecmp(entries[i].name, name)) return &entries[i];
        return nullptr;
    }
};

// All paths here are ordinary data paths. The two decoders independently
// own their cursors, including both physical streams for a JP overlay.
struct Files
{
    Container local, base;

    bool Open(std::string folder)
    {
        std::replace(folder.begin(), folder.end(), '\\', '/');
        const auto parent = folder.size() > 1 ? folder.rfind('/', folder.size() - 2) : std::string::npos;
        const auto leaf = folder.substr(parent + 1);
        const bool jp = !SDL_strcasecmp(leaf.c_str(), "undub/") || !SDL_strcasecmp(leaf.c_str(), "jp/");
        if (!local.Open(folder + "MOVIES.MPV", jp)) return false;
        if (!jp) return true;
        return base.Open(DataPath(folder.substr(0, parent + 1), "MOVIES.MPV"), false) &&
               base.h.physical == local.h.base_size && base.h.crc == local.h.base_crc;
    }
};

struct Cache
{
    uint32_t id = UINT32_MAX;
    uint8_t bytes[Chunk];
};

struct Movie
{
    Files files;
    Entry entry{};
    std::unique_ptr<Block[]> blocks;
    std::unique_ptr<Piece[]> pieces;
    const Piece* track[3]{};
    // The audio scanner looks ahead 16 KiB, then seeks back to the PES.
    Cache output[2], decoded[3];
    uint8_t input[Chunk];
    std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> context{ZSTD_createDCtx(), ZSTD_freeDCtx};
    std::bitset<MaxMovie / Chunk> reported;
    Sint64 position = 0;

    const uint32_t* Starts(uint32_t i) const
    {
        return i == Count(entry.size) ? entry.length : blocks[i].start;
    }

    bool Init(const Entry& e)
    {
        entry = e;
        const uint32_t count = Count(e.size), total = Pieces(e);
        const uint32_t a = count * sizeof(Block), b = total * sizeof(Piece);
        blocks.reset(new (std::nothrow) Block[count]);
        pieces.reset(new (std::nothrow) Piece[total]);
        auto* io = files.local.io.get();
        if (!context || !blocks || !pieces || !ReadAt(io, e.index, blocks.get(), a) ||
            !ReadAt(io, e.index + a, pieces.get(), b) ||
            Crc(pieces.get(), b, Crc(blocks.get(), a)) != e.crc) return false;

        uint32_t index = 0;
        for (unsigned k = 0; k < 3; ++k)
        {
            if (blocks[0].start[k]) return false;
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint32_t start = blocks[i].start[k], end = Starts(i + 1)[k];
                if (start > end || end > e.length[k] ||
                    (k == 2 ? end - start < 4 : end - start > Chunk)) return false;
            }
            track[k] = pieces.get() + index;
            for (uint32_t pos = 0; pos < e.length[k]; pos += Chunk)
            {
                const Piece& p = pieces[index++];
                const bool external = p.stored & External;
                const auto& file = external ? files.base : files.local;
                const uint32_t n = std::min(Chunk, e.length[k] - pos);
                const uint32_t stored = p.stored & ~External;
                if (!file.io || !stored || stored > n || (!k && stored != n) ||
                    p.offset < file.First() ||
                    uint64_t(p.offset) + stored > (external ? file.h.physical : e.index))
                    return false;
            }
        }
        return true;
    }

    void Report(uint32_t block, const char* reason, const Container& file,
                const char* codec, uint32_t id)
    {
        if (reported[block]) return;
        reported[block] = true;
        std::fprintf(stderr, "%s: %s block %u chunk %u codec %s: %s\n",
                     file.path.c_str(), entry.name, unsigned(block), unsigned(id), codec, reason);
    }

    bool Copy(uint32_t block, unsigned k, uint32_t& pos, uint32_t end, void* dst, uint32_t n)
    {
        if (n > end - pos)
        {
            Report(block, "track overrun", files.local, "framing", block);
            return false;
        }
        auto& slot = decoded[k];
        auto* out = static_cast<uint8_t*>(dst);
        while (n)
        {
            const uint32_t id = pos / Chunk;
            if (slot.id != id)
            {
                slot.id = UINT32_MAX;
                const auto& p = track[k][id];
                auto& file = (p.stored & External) ? files.base : files.local;
                const uint32_t stored = p.stored & ~External;
                const uint32_t size = std::min(Chunk, entry.length[k] - id * Chunk);
                const char* error = nullptr;
                if (!ReadAt(file.io.get(), p.offset, stored == size ? slot.bytes : input, stored))
                    error = (p.stored & External) ? "base short read" : "short read";
                else if (stored != size)
                {
                    const auto got = ZSTD_decompressDCtx(context.get(), slot.bytes, size, input, stored);
                    if (ZSTD_isError(got)) error = ZSTD_getErrorName(got);
                    else if (got != size) error = "Zstd size mismatch";
                }
                if (!error && Crc(slot.bytes, size) != p.crc) error = "CRC mismatch";
                if (error)
                {
                    Report(block, error, file, stored == size ? "raw" : "Zstd", id);
                    return false;
                }
                slot.id = id;
            }
            const uint32_t take = std::min(n, Chunk - pos % Chunk);
            std::memcpy(out, slot.bytes + pos % Chunk, take);
            pos += take;
            out += take;
            n -= take;
        }
        return true;
    }

    const uint8_t* Load(uint32_t id)
    {
        auto& slot = output[id % 2];
        if (slot.id == id) return slot.bytes;
        slot.id = UINT32_MAX;
        uint32_t pos[3];
        std::memcpy(pos, blocks[id].start, sizeof(pos));
        const auto* end = Starts(id + 1);
        const uint32_t size = std::min(Chunk, entry.size - id * Chunk);
        for (uint32_t done = 0; done < size;)
        {
            uint32_t run;
            if (!Copy(id, 2, pos[2], end[2], &run, sizeof(run))) return nullptr;
            const uint32_t k = run >> 30, n = run & 0x3fffffff;
            if (k >= 3 || !n || n > size - done)
            {
                Report(id, "invalid run", files.local, "framing", id);
                return nullptr;
            }
            if (!Copy(id, k, pos[k], end[k], slot.bytes + done, n)) return nullptr;
            done += n;
        }
        const bool incomplete = std::memcmp(pos, end, sizeof(pos)) != 0;
        if (incomplete || Crc(slot.bytes, size) != blocks[id].crc)
        {
            Report(id, incomplete ? "track size mismatch" : "CRC mismatch", files.local, "framing", id);
            return nullptr;
        }
        slot.id = id;
        return slot.bytes;
    }
};

Sint64 SDLCALL Size(void* ctx) { return static_cast<Movie*>(ctx)->entry.size; }

Sint64 SDLCALL Seek(void* ctx, Sint64 offset, SDL_IOWhence whence)
{
    auto& m = *static_cast<Movie*>(ctx);
    Sint64 start = 0;
    if (whence == SDL_IO_SEEK_CUR) start = m.position;
    else if (whence == SDL_IO_SEEK_END) start = m.entry.size;
    else if (whence != SDL_IO_SEEK_SET) return -1;
    if (offset < -start || offset > INT64_MAX - start) return -1;
    return m.position = start + offset;
}

size_t SDLCALL Read(void* ctx, void* dst, size_t size, SDL_IOStatus* status)
{
    auto& m = *static_cast<Movie*>(ctx);
    size_t done = 0;
    while (done < size && m.position < m.entry.size)
    {
        const uint32_t pos = m.position;
        const auto* bytes = m.Load(pos / Chunk);
        if (!bytes)
        {
            *status = SDL_IO_STATUS_ERROR;
            return done;
        }
        const auto n = std::min<size_t>(size - done, std::min(Chunk - pos % Chunk, m.entry.size - pos));
        std::memcpy(static_cast<uint8_t*>(dst) + done, bytes + pos % Chunk, n);
        m.position += n;
        done += n;
    }
    if (done < size) *status = SDL_IO_STATUS_EOF;
    return done;
}

bool SDLCALL Close(void* ctx)
{
    delete static_cast<Movie*>(ctx);
    return true;
}

bool Locate(const char* path, Files& files, const Entry*& entry)
{
    if (!path || !*path) return false;
    std::string name(path);
    std::replace(name.begin(), name.end(), '\\', '/');
    const auto slash = name.rfind('/');
    if (slash == std::string::npos || !slash) return false;
    const auto start = name.rfind('/', slash - 1) + 1;
    if (!files.Open(name.substr(0, start))) return false;
    entry = files.local.Find(name.c_str() + start);
    return entry != nullptr;
}
}

bool IsMovie(const char* path)
{
    const size_t n = path ? std::strlen(path) : 0;
    return n >= 4 && !SDL_strcasecmp(path + n - 4, ".PSS");
}

bool HasMovie(const char* path)
{
    Files files;
    const Entry* entry;
    return Locate(path, files, entry);
}

bool CheckMovieOverlay(const char* folder)
{
    if (!folder || !*folder) return false;
    Files files;
    if (!files.Open(folder) || !files.base.io || files.local.h.count != 40) return false;
    for (unsigned i = 0; i < files.local.h.count; ++i)
    {
        const auto* name = files.local.entries[i].name;
        if ((std::strncmp(name, "MOVIE/", 6) && std::strncmp(name, "MOVIE2/", 7)) ||
            !files.base.Find(name)) return false;
    }
    return true;
}

SDL_IOStream* OpenMovie(const char* path)
{
    if (!path || !*path) return nullptr;
    if (auto* loose = SDL_IOFromFile(path, "rb")) return loose;
    std::unique_ptr<Movie> movie(new (std::nothrow) Movie);
    const Entry* entry;
    if (!movie || !Locate(path, movie->files, entry) || !movie->Init(*entry)) return nullptr;
    SDL_IOStreamInterface iface;
    SDL_INIT_INTERFACE(&iface);
    iface.size = Size;
    iface.seek = Seek;
    iface.read = Read;
    iface.close = Close;
    auto* io = SDL_OpenIO(&iface, movie.get());
    if (io) movie.release();
    return io;
}
}
MIKUPAN_NAMESPACE_END
