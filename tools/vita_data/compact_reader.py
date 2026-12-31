"""Read-only validation of Vita compact containers. No extraction to disk."""
from bisect import bisect_right
from contextlib import ExitStack
import mmap
from zlib import crc32

if __package__:
    from . import compact as c, compact_movies as m
    from .compact_zstd import decompressor
else:
    import compact as c
    import compact_movies as m
    from compact_zstd import decompressor


class InvalidData(ValueError):
    """The supplied data cannot be validated for a standard installation."""


def require(condition, detail):
    if not condition:
        raise InvalidData(detail)


def mapped(stack, path):
    f = stack.enter_context(path.open("rb"))
    require(path.stat().st_size, f"{path} is incomplete.")
    return stack.enter_context(mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ))


class Logical:
    """Expose raw slices for message bank, pack directories and BD probes."""
    def __init__(self, stack, path, *, texture=False, base=None, verify=False):
        self.data = d = mapped(stack, path)
        self.size = len(d)
        self.compact = False
        prefix = c.PACK.size if texture else 0
        if texture:
            require(len(d) >= prefix, f"Incomplete {path}")
            header = list(c.PACK.unpack_from(d))
            require(header[0] == b"MPTX" and header[11] == len(d), f"Invalid MPTX size in {path}")
            if header[1] == 4:
                return
            require(header[1] == 5, f"Unknown MPTX version in {path}")
        elif d[:8] != b"MPBDZSTD":
            require(len(d) % 2048 == 0, f"Invalid raw archive size in {path}")
            return

        self.compact = True
        self.decode = decompressor()
        start = prefix + c.HEADER.size
        require(len(d) >= start, f"Truncated {path}")
        magic, version, n, limit, count, physical, crc, base_size, identity, pad, check = c.HEADER.unpack_from(d, prefix)
        require(magic == (b"MPTXIDX5" if texture else b"MPBDZSTD") and version == 1
                and prefix < n <= 2**31 and limit == c.CHUNK and 0 < count <= 65536
                and physical == len(d) and crc32(d[:start-4]) == check
                and (pad == 0 if texture else n % 2048 == 0 and physical % 2048 and pad <= 1),
                f"Invalid compact header in {path}")
        self.size = n
        self.outer = b""
        if texture:
            header[1], header[11] = 4, n
            self.outer = c.PACK.pack(*header)
        if base_size:
            require(texture and base, f"Missing base for {path}")
            self.base = Logical(stack, base, texture=True)
            require(self.base.size == base_size and crc32(self.base[:prefix]) == identity,
                    f"Wrong texture base for {path}")
        else:
            require(not identity, f"Unexpected base CRC in {path}")
        end = start + count * c.RECORD.size
        table = d[start:end]
        require(end <= physical - pad and crc32(table) == crc, f"Invalid compact index in {path}")
        self.records = list(c.RECORD.iter_unpack(table))
        self.starts = [r[0] for r in self.records] + [n]
        require(self.starts[0] == prefix, f"Incorrect first chunk in {path}")
        self.cached = None
        for i, (pos, kind, off, stored, ref, _) in enumerate(self.records):
            length = self.starts[i+1] - pos
            require(0 < length <= limit and kind <= c.XOR and (texture or (kind <= c.ZSTD and length % 2048 == 0)),
                    f"Invalid compact range {i} in {path}")
            if kind in (c.BASE, c.XOR):
                require(prefix <= ref and ref + length <= base_size, f"Invalid base range in {path}")
            else:
                require(not ref, f"Unexpected reference in {path}")
            if kind in (c.ZERO, c.BASE):
                require(not off and not stored, f"Unexpected payload in {path}")
            else:
                require(start + len(table) <= off <= end and 0 < stored <= limit and
                        off + stored <= (physical - pad if off == end else end) and
                        (kind != c.RAW or stored == length) and
                        (kind not in (c.ZSTD, c.XOR) or stored < length) and
                        (kind != c.P8 or length % 4 == 0), f"Invalid chunk {i} in {path}")
                if off == end:
                    end += stored
            if verify:
                self.chunk(i)
        require(end == physical - pad, f"Invalid payload end in {path}")

    def chunk(self, i):
        if self.cached == i:
            return self.raw
        pos, kind, off, stored, ref, checksum = self.records[i]
        n = self.starts[i+1] - pos
        raw = self.data[off:off+stored]
        if kind == c.ZERO:
            raw = bytes(n)
        elif kind == c.BASE:
            raw = self.base[ref:ref+n]
        elif kind == c.P8:
            pixels = self.decode(raw, 1026 + n // 4)
            count = int.from_bytes(pixels[:2], "little")
            start = 2 + count * 4
            require(1 <= count <= 256 and len(pixels) == start + n // 4 and max(pixels[start:]) < count,
                    "Invalid P8 palette")
            palette = [pixels[j:j+4] for j in range(2, start, 4)]
            raw = b"".join(map(palette.__getitem__, pixels[start:]))
        elif kind in (c.ZSTD, c.XOR):
            raw = self.decode(raw, n)
            if kind == c.XOR:
                require(len(raw) == n, "Invalid texture delta size")
                raw = (int.from_bytes(raw, "little") ^ int.from_bytes(self.base[ref:ref+n], "little")).to_bytes(n, "little")
        require(len(raw) == n and crc32(raw) == checksum, f"Invalid compact chunk CRC at {pos}")
        self.cached, self.raw = i, raw
        return raw

    def __getitem__(self, key):
        if not self.compact:
            return self.data[key]
        start, stop, _ = key.indices(self.size)
        data = bytearray(self.outer[start:stop])
        start += len(data)
        while start < stop:
            i = bisect_right(self.starts, start) - 1
            data.extend(self.chunk(i)[start-self.starts[i]:stop-self.starts[i]])
            start = self.starts[i+1]
        return bytes(data)


def directory(data, base=None):
    require(len(data) >= m.HEADER.size, "Truncated MOVIES.MPV")
    magic, version, chunk, count, size, base_size, identity, crc, check = m.HEADER.unpack_from(data)
    end = m.HEADER.size + count * m.ENTRY.size
    require(magic == m.MAGIC and version == 1 and chunk == m.CHUNK and 0 < count <= 90 and
            size == len(data) and end <= size and crc32(data[:m.HEADER.size-4]) == check and
            crc32(data[m.HEADER.size:end]) == crc, "Invalid MOVIES.MPV header or directory")
    require((base_size, identity) == (base or (0, 0)), "Wrong EU MOVIES.MPV for Japanese overlay")
    entries = {}
    for raw, n, v, a, f, at, checksum in m.ENTRY.iter_unpack(data[m.HEADER.size:end]):
        name = raw.rstrip(b"\0").decode("ascii")
        require(name not in entries and 0 < n <= m.MAX_MOVIE and v+a <= n and 0 < f <= m.MAX_MOVIE
                and at >= end, "Invalid MOVIES.MPV entry")
        blocks = (n + m.CHUNK - 1) // m.CHUNK
        pieces = sum((x + m.CHUNK - 1) // m.CHUNK for x in (v, a, f))
        mid = at + blocks * m.BLOCK.size
        end = mid + pieces * m.PIECE.size
        require(end <= size and crc32(data[at:end]) == checksum, f"Invalid movie index for {name}")
        entries[name] = n, (v, a, f), at, mid, end
    require(end == size, "Invalid MOVIES.MPV length")
    return (size, check), entries


def check_movies(path, base_path=None):
    with ExitStack() as stack:
        base = mapped(stack, base_path) if base_path else None
        data = mapped(stack, path)
        _, entries = directory(data, directory(base)[0] if base else None)
        decode = decompressor()
        for name, (size, lengths, at, mid, end) in entries.items():
            tracks = [bytearray() for _ in lengths]
            pieces = m.PIECE.iter_unpack(data[mid:end])
            for kind, length in enumerate(lengths):
                for start in range(0, length, m.CHUNK):
                    off, stored, checksum = next(pieces)
                    external = stored & m.EXTERNAL
                    stored &= ~m.EXTERNAL
                    src = base if external else data
                    n = min(m.CHUNK, length - start)
                    require(src and m.HEADER.size + m.HEADER.unpack_from(src)[3] * m.ENTRY.size <= off
                            and off + stored <= (len(src) if external else at)
                            and 0 < stored <= n and (kind or stored == n), f"Invalid movie range in {name}")
                    raw = src[off:off+stored]
                    if stored < n:
                        raw = decode(raw, n)
                    require(len(raw) == n and crc32(raw) == checksum, f"Invalid movie chunk in {name}")
                    tracks[kind].extend(raw)
            pos = [0, 0, 0]
            for i, (*starts, crc) in enumerate(m.BLOCK.iter_unpack(data[at:mid])):
                require(pos == starts, f"Invalid movie seek point in {name}")
                block = bytearray()
                n = min(m.CHUNK, size - i * m.CHUNK)
                while len(block) < n:
                    require(pos[2] + 4 <= lengths[2], f"Missing movie run in {name}")
                    run, = m.RUN.unpack_from(tracks[2], pos[2])
                    pos[2] += 4
                    k, count = divmod(run, 1 << 30)
                    require(k < 3 and 0 < count <= n - len(block) and pos[k] + count <= lengths[k],
                            f"Invalid movie run in {name}")
                    block.extend(tracks[k][pos[k]:pos[k]+count])
                    pos[k] += count
                require(crc32(block) == crc, f"Invalid reconstructed movie CRC in {name}")
            require(tuple(pos) == lengths, f"Unexpected movie tail in {name}")
        return set(entries)
