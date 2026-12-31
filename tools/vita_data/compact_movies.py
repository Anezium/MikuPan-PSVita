"""Lossless MPEG program stream separation and MOVIES.MPV v1 writer."""
from hashlib import sha256
import struct
from zlib import crc32

NAME = "MOVIES.MPV"
MAGIC = b"MPVMOVIE"
CHUNK = 65536
MAX_MOVIE = 256 << 20
HEADER = struct.Struct("<8s8I")
ENTRY = struct.Struct("<32s6I")
BLOCK = struct.Struct("<4I")
PIECE = struct.Struct("<3I")
RUN = struct.Struct("<I")
EXTERNAL = 1 << 31


def payloads(data):
    """Yield elementary spans, leaving PS/PES headers, padding and tails literal."""
    pos = 0
    while pos + 6 <= len(data) and data[pos:pos+3] == b"\0\0\1":
        sid = data[pos+3]
        if sid == 0xba:
            if pos + 14 > len(data):
                break
            pos += 14 + (data[pos+13] & 7)
            continue
        if sid == 0xb9:
            break
        end = pos + 6 + int.from_bytes(data[pos+4:pos+6], "big")
        if end > len(data):
            break
        if sid in (0xe0, 0xbd) and pos + 9 <= end:
            # The private stream carries a four-byte substream prefix per PES.
            start = pos + 9 + data[pos+8] + (4 if sid == 0xbd else 0)
            if start < end:
                yield start, end, int(sid == 0xbd)
        pos = end


def separate(data):
    tracks = [bytearray() for _ in range(3)]
    frames = tracks[2]
    blocks = bytearray()

    def emit(start, end, kind):
        while start < end:
            if start % CHUNK == 0:
                blocks.extend(BLOCK.pack(*map(len, tracks), crc32(data[start:start+CHUNK])))
            stop = min(end, start + CHUNK - start % CHUNK)
            frames.extend(RUN.pack((kind << 30) | (stop - start)))
            tracks[kind].extend(data[start:stop])
            start = stop

    cursor = 0
    for start, end, kind in payloads(data):
        emit(cursor, start, 2)
        emit(start, end, kind)
        cursor = end
    emit(cursor, len(data), 2)
    if len(frames) > MAX_MOVIE:
        raise ValueError("movie framing too large")
    return tracks, blocks


def write_movies(source, output, names, compress, base=None):
    """Return a base identity and chunk map for an optional separate overlay."""
    base_size, base_crc, shared = base or (0, 0, {})
    pool = {}
    directory = bytearray()
    with output.open("xb") as out:
        out.seek(HEADER.size + len(names) * ENTRY.size)
        for name in names:
            path = source / name
            if not 0 < path.stat().st_size <= MAX_MOVIE:
                raise ValueError(f"invalid movie size: {path}")
            data = path.read_bytes()
            tracks, index = separate(data)
            for kind, track in enumerate(tracks):
                for start in range(0, len(track), CHUNK):
                    raw = bytes(track[start:start+CHUNK])
                    key = kind, sha256(raw).digest()
                    if key in shared:
                        offset, stored, checksum = shared[key]
                        stored |= EXTERNAL
                    elif key in pool:
                        offset, stored, checksum = pool[key]
                    else:
                        payload = compress(raw) if kind else raw
                        if len(payload) >= len(raw):
                            payload = raw
                        offset, stored, checksum = out.tell(), len(payload), crc32(raw)
                        out.write(payload)
                        pool[key] = offset, stored, checksum
                    index.extend(PIECE.pack(offset, stored, checksum))
            directory.extend(ENTRY.pack(name.encode("ascii"), len(data), *map(len, tracks),
                                        out.tell(), crc32(index)))
            out.write(index)
            del data, tracks, track
        physical = out.tell()
        header = HEADER.pack(MAGIC, 1, CHUNK, len(names), physical,
                             base_size, base_crc, crc32(directory), 0)
        identity = crc32(header[:-4])
        out.seek(0)
        out.write(header[:-4] + struct.pack("<I", identity))
        out.write(directory)
    output.chmod(0o644)
    print(f"{output.name} ({len(names)} movies): {physical} bytes", flush=True)
    return physical, identity, pool
