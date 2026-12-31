# Seekable Vita data

Run `python3 tools/vita_data/compact.py ORIGINAL OUTPUT` (or `py -3` on
Windows) on a prepared v2.3.0 EU data directory. Use a separate output
directory. The tool writes only the replacement archives and texture packs,
including both JP files when present. Keep the original HD tables, movies
and optional files. Use the compact-aware runtime before installing any
replacement. The existing kit commands still expect their original inputs.

Python 3.14 supplies Zstandard. Earlier versions can use the `zstandard`
package, shared libzstd or the `zstd` executable. The default level is 9.
For a staged kit, call `compact_file(source, output, hd=original_hd)` for
each archive, `compact_file(eu_v4, eu_out)` for the base and
`compact_file(jp_v4, jp_out, base=eu_v4)` for the overlay. Each file is
replaced atomically. Stage and verify the whole set before publishing it.

## Format

All fields are little endian. MPBD v1 starts at byte zero. MPTX v5 starts
with the 128-byte v4 PackHeader, with version 5 and physical pack_size.
Its index follows at byte 128. All other offsets remain logical. The stream
reconstructs the v4 header, so every directory, stamp, probe and byte range
is available through the existing v4 read path.

The 48-byte index header contains an eight-byte magic (`MPBDZSTD` or
`MPTXIDX5`) and ten uint32 values in this order.

1. Index version 1
2. Logical size, at most 2 GiB per physical source
3. Maximum decoded chunk size of 65536
4. Record count from 1 to 65536
5. Physical file size
6. CRC32 of all records
7. Base logical size or zero
8. CRC32 of the base logical PackHeader or zero
9. Trailing padding length, one byte only when needed to prevent a compact
   archive from having the whole-sector length of a raw archive
10. CRC32 of all preceding bytes including the outer PackHeader, if any

Each 24-byte record contains six uint32 values in order. These give the
logical start, codec, absolute payload offset, stored length, logical
reference in the base and CRC32 of the final decoded bytes. Logical starts
increase strictly from byte 0 (archive) or 128 (pack). The next start or
logical EOF determines length. Physical payloads follow the table in order
of first use and identical chunks can share a payload. CRC32 uses zlib's
convention throughout. Metadata is checked on open and payloads before
entering the cache.

| Codec | Data |
| --- | --- |
| 0 | All zeros, no payload |
| 1 | Original bytes |
| 2 | One independent Zstandard frame |
| 3 | One Zstandard frame containing a uint16 color count, 1 to 256 RGBA8 colors and one byte per pixel indexing that palette |
| 4 | Identical bytes from the base, no payload |
| 5 | Zstandard frame of the bytewise XOR with the referenced base range |

Only textures use codecs 3 to 5. An overlay accepts a standalone v4 or v5
base from the same bake. Each reference is checked against its logical
bounds and the reconstructed chunk CRC. The virtual undub still starts JP
sectors at 2 GiB. The runtime keeps separate main and IOP streams, with
eight 64 KiB cache slots per compressed stream. The IOP serializes its
shared seek/read pairs. Physical reads use the normal Vita resume backend.

## Verification and movie selection

On Linux with SDL3, zlib, libzstd and a sanitizer-enabled C++20 compiler,
run `MIKUPAN_SANITIZE=address,undefined python3 tools/test_vita_compact.py`.
Use `--prepared ORIGINAL OUTPUT` with a full EU + JP kit for exhaustive
comparisons and source validation. Set SDL3_PREFIX and LD_LIBRARY_PATH
for a private SDL installation. Run `tools/test_vita_undub.py` for the
90 EU movie names and the JP resolver.

For a 60 Hz kit, retain MOVIE and MOVIE2 plus the five non-P staff movies
in MOVIE5. The runtime tries the requested name first, preserving the
existing Japanese voice selection. Missing PAL scenes map from MOVIE3
to MOVIE and MOVIE4 to MOVIE2. Missing PAL staff rolls stay in MOVIE5.
Only the final P before .PSS is removed. No movie files are changed by
the compact writer.
