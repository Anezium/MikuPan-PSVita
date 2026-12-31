# Seekable Vita data / Données Vita compactes

## Conversion

```sh
python3 tools/vita_data/compact.py ORIGINAL OUTPUT
python3 tools/vita_data/check_data.py OUTPUT --japanese --require-movies
```

Use a prepared v2.3.0 EU folder and a new destination. The writer stages and
checks the entire installation before publishing it. On Windows use `py -3`.
Omit `--japanese` from the check for EU only. From disc use
`prepare_data.py DISC --compact --out OUTPUT`. Both writers accept
`--keep-pal`. See [README](README.md) for the transfer commands.

Choisis une source EU v2.3.0 et un dossier de sortie neuf. Le kit vérifie
l’ensemble avant de le publier. Sous Windows, utilise `py -3`. Retire
`--japanese` du contrôle pour l’Europe seule. Depuis le disque, utilise
`prepare_data.py DISQUE --compact --out SORTIE`. Les deux commandes
acceptent `--keep-pal`. Voir le [guide](README.md) pour le transfert.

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
convention throughout. Opening checks the headers and base identity.
The first read validates the record table and allocates the decoder and
cache. Invalid tables fail all subsequent reads on that handle. Payloads
are checked before entering the cache.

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

## MOVIES.MPV v1

The same little-endian layout handles EU and JP. CRC32 follows zlib with
seed zero. Offsets and lengths are unsigned 32-bit byte counts. A movie
is at most 256 MiB. A container may exceed 2 GiB with PAL copies.

| Structure | Ordered fields |
| --- | --- |
| Header, 40 bytes | Eight ASCII bytes `MPVMOVIE`, version 1, chunk size 65536, entry count 1–90, physical size, EU physical size, EU header CRC, directory CRC, CRC of the preceding 36 bytes |
| Directory entry, 56 bytes | 32-byte zero-padded ASCII path with slash, original PSS size, video length, audio length, framing length, absolute index offset, index CRC |
| Logical block, 16 bytes | Start in each of the three tracks in that order, CRC of reconstructed PSS bytes |
| Track piece, 12 bytes | Absolute payload offset, stored size with bit 31 selecting the EU file, decoded CRC |

The directory immediately follows the header. Each movie writes new payloads
then its index. The index contains one logical block per 64 KiB of original
PSS followed by each track’s piece table in order, rounding counts up.
The last piece of each track ends at its declared length. Identical pieces
can share an earlier payload. Only the JP file can set bit 31. Its EU size
and header CRC bind the directory and all referenced indexes to one base.
Both fields are zero for the standalone EU file.

Video contains raw MPEG-2 PES payloads. Audio contains the private stream
after the four-byte substream prefix, including SShd and SSbd. Framing
preserves all other bytes, including padding. Audio and framing use one
independent Zstandard frame per piece when shorter than raw. Each logical
block starts at a framing instruction. A little-endian uint32 encodes a
positive length in bits 0–29 and source in bits 30–31. Copy from video (0),
audio (1) or literal bytes directly following this instruction (2). Advance
only the consumed cursors. No run crosses a logical block boundary. All
three final positions must match the next block or track ends.

Chaque film conserve trois pistes, vidéo MPEG-2 brute, audio PCM et
structure MPEG-PS. Les pistes audio et de structure sont compressées par
blocs indépendants de 64 Kio dès que cela réduit la taille. L’index donne
les trois positions et le CRC32 pour chaque bloc du PSS reconstruit.
Chaque instruction indique la piste dans les deux bits de poids fort et
la longueur dans les trente autres. La valeur 2 désigne les octets qui
suivent l’instruction. Le bit 31 de la taille stockée d’un bloc de piste
désigne une référence à la base EU. Le fichier japonais exige la taille
et le CRC de l’en-tête EU correspondant. Une base absente ou incompatible
empêche l’activation du complément compact. Les fichiers PSS séparés
restent prioritaires et fonctionnent avec les archives compactes.

Each SDL handle owns two output blocks, three track blocks, one input block,
one Zstandard context and the selected index. Seeks update a cursor only.
All physical streams use the Vita resume backend. Loose movies override
matching compact entries. The JP add-on requires the matching EU movie
container. A loose JP add-on works with either EU layout.

## Verification and movie selection

On Linux with SDL3, zlib, libzstd and a sanitizer-enabled C++20 compiler,
run `MIKUPAN_SANITIZE=address,undefined python3 tools/test_vita_compact.py`.
Use `--prepared ORIGINAL OUTPUT` with a full EU + JP kit for exhaustive
comparisons and source validation. Set SDL3_PREFIX and LD_LIBRARY_PATH
for a private SDL installation. Run `tools/test_vita_undub.py` for the
90 EU movie names and the JP resolver. Run `python3 tools/test_vita_libcdvd.py`
to check concurrent sector and audio reads, error recovery and the switch
to Japanese data through the production CD and file APIs.

For a 60 Hz kit, retain MOVIE and MOVIE2 plus the five non-P staff movies
in MOVIE5. The runtime tries the requested name first, preserving the
existing Japanese voice selection. Missing PAL scenes map from MOVIE3
to MOVIE and MOVIE4 to MOVIE2. Missing PAL staff rolls stay in MOVIE5.
Only the final P before .PSS is removed. The original source stays intact.

Run `python3 tools/test_vita_movies.py --prepared ORIGINAL OUTPUT` to
compare all 85 selected PSS files byte for byte and test seeks, PCM,
reopen and Search. If pkg-config locates libavformat, libavcodec,
libswscale and libavutil, it also compares YUV frames and timestamps.
Omit `--prepared` for the synthetic sanitizer tests alone.
