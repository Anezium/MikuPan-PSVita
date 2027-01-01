# Rebuild Project Zero EU with the in-game updater

Run the commands below from the repository root. The engine sources, Vita
platform code and build tools live together in this checkout. Third-party
libraries are fetched separately into `$FFV_DEPS_DIR`.

The Vita engine includes the room item fix from [MikuPan 043e69c3](https://github.com/Mikompilation/MikuPan/commit/043e69c3a918ce73eb340efadb945f50bddecaab),
adapted around the Vita effect counters. It also clears the unused sparkle
history and avoids rebuilding an already absent room. All other upstream
changes since the recorded base need a separate integration review.

## Build

The Vita target builds only **Project Zero EU** (`PZEROEU01`) from
`MikuPanEU`. CMake defaults to `MIKUPAN_REGION=EU` and rejects any other
value, including a stale value in an existing build directory. Use a fresh
directory or pass `-DMIKUPAN_REGION=EU` when reconfiguring.

The tested host was macOS on Apple silicon. Install VitaSDK with SDL3, zlib,
zstd, JsonCpp and FreeType, CMake 3.25+, Ninja, Git, Bash, curl, tar and
Python 3.10+. The dependency scripts pin the library revisions. The
[Vita workflow](.github/workflows/vita-ci.yml) lists the toolchain setup.
The first three scripts fetch external dependencies. The updater script checks
SHA-256 hashes and puts a matching hard-float curl, Mbed TLS and libzip in
`$FFV_DEPS_DIR/vita-updater` (override with `FFV_UPDATE_PREFIX`). The checked-in GXM programs make a
shader compilation step unnecessary for unmodified builds.

```sh
export VITASDK="$HOME/vitasdk"
export PATH="$VITASDK/bin:$PATH"
bash tools/fetch-vita-deps.sh
bash tools/build-ffmpeg-vita.sh
bash tools/build-vita-updater-deps.sh
bash tools/build-vita-release.sh EU build-vita
```

The result is `build-vita/MikuPanVita.vpk`. A Git checkout generates the
build label from its revision. Source archives can provide `vita/source-version.h`.
The wrapper preserves signed characters and the floating-point options and
requests 960 × 544 scene allocation. The release
has no per-draw instrumentation enabled. It keeps runtime tracing available
for diagnostics. Do not copy test configs into a player installation.

## Japanese text in the EU release

The source archive excludes the disc payload. A build from source without
an explicit input produces an executable with the reader only. To reproduce
the single EU release VPK for 1.2.1 through 1.2.3, use the approved
LiveArea files described below and your complete SLPS-25074 disc.
Keep the extracted data and the generated include outside Git.

```sh
python3 -B tools/make_japanese_text.py "Zero (Japan).iso" --out ../MikuPan
MIKUPAN_VITA_JP_SEED="$PWD/../MikuPan/JapaneseText.bin" bash tools/build-vita-release.sh EU ../build-vita-transition
mkdir -p ../release
cp ../build-vita-transition/MikuPanVita.vpk ../release/Project-Zero-EU-25th.vpk
python3 -B tools/audit_vita_release.py --root . --release-dir ../release
```

The release audit requires one VPK named `Project-Zero-EU-25th.vpk`. It
checks the title, version, inventory, artwork, shaders and the actual
decompressed bytes embedded in the executable. A second VPK, a missing
installer during the transition or an unexpected payload after it fails
the audit. To inspect an individual transition build, use `--eu BUILD`
with `--with-japanese-text`.

The in-game updater continues to use the normal VPK file list. The installer
checks the pack again after writing a temporary file and leaves any existing
`ux0:data/MikuPan/JapaneseText.bin` untouched. It never enables Japanese Text
on the user's behalf. Choose **Settings → Special → Japanese Text**, leave
Settings and restart the game.

Run `python3 -B tools/test_vita_release_folder.py ../release`
to verify the single `Project-Zero-EU-25th.vpk` release contract, rejection of
extra/stale VPKs, and version-gated installer policy (pass
`--transition /path/to/1.2.1.vpk` to also verify the retired `01.21`–`01.23`
embedded text-pack rejection/acceptance paths).

The planned transition covers SFO versions `01.21` through `01.23`.
Unset `MIKUPAN_VITA_JP_SEED` to omit the installer. The wrapper clears the
cached CMake path on the next build. From `01.24` CMake refuses the installer
option. The reader and setting remain available. Users who skip the
transition can copy the file from the data kit or its text-only ZIP.

Run `ZERO_JP_PACK=/path/to/JapaneseText.bin python3 -B tools/test_vita_japanese_seed.py`
to include the complete installation and persistence test on the host.

## Simplified Chinese text in the `02.30` EU transition release

The same temporary out-of-tree seed mechanism can deliver `ChineseText.bin`
on first launch for the `02.30` (`v2.3.0`) EU release while keeping the source
repository free of disc text and preserving the exact 102-entry VPK inventory:

```sh
python3 -B tools/make_chinese_text.py "Zero_Feigao_CN.iso" --out ../MikuPan
MIKUPAN_VITA_CN_SEED="$PWD/../MikuPan/ChineseText.bin" bash tools/build-vita-release.sh EU ../build-vita-cn-transition
python3 -B tools/audit_vita_release.py --root . --eu ../build-vita-cn-transition --with-chinese-text
```

The installer verifies the unpacked readback via `Pack::LoadChinese`, leaves
any existing `ux0:data/MikuPan/ChineseText.bin` untouched, and never enables
Simplified Chinese automatically. Unset `MIKUPAN_VITA_CN_SEED` to omit the
installer; from `02.31` CMake refuses the option. Run
`ZERO_CN_PACK=/path/to/ChineseText.bin python3 -B tools/test_vita_chinese_seed.py`
for the full host install/persistence test.

## Simplified Chinese subtitles from v2.4.1

The EU executable includes the timed subtitle text. The existing
`ChineseText.bin` supplies the font after restart. To edit captions, update
`tools/data/chinese_subtitles.tsv` and the character map in
`tools/data/feigao_glyphs.tsv`, then run `python3 -B tools/gen_chinese_subtitles.py`.
Commit the generated `src/data_eu/subtitles_zh_hans.h` with the TSV changes.
Use a literal `\n` between lines. Keep the final tab on an intentionally
empty row. No game files are required to regenerate the header.

```sh
python3 -B tools/gen_chinese_subtitles.py --check
python3 -B tools/test_chinese_subtitles.py
# With a Git checkout and a local pack, compare European draw calls to v2.4.0
# and verify each Chinese glyph against the decoded font.
python3 -B tools/test_chinese_subtitles.py --base b594572f --pack /path/to/ChineseText.bin
```

## Check the Japanese audio and movie selection

On a host with SDL3 development files, run the undub test to exercise the
Vita folder search, startup state, virtual archive and both EU movie tables.
This test generates temporary dummy sectors. It uses no game files. Set
`SDL3_PREFIX` to the host SDL3 installation if pkg-config cannot find it.

```sh
MIKUPAN_SANITIZE=address,undefined python3 tools/test_vita_undub.py
bash tools/test_jp_subtitle_timing.sh
```

## Match the bubble artwork

The art lives outside the source tree. With no art directory, the build uses a
system bubble. To reproduce the beta presentation, set `MIKUPAN_VITA_LIVEAREA_DIR`
before building and extract only the following files from the EU VPK using the
script below. Use an empty target directory. The inventory checker verifies
the file digests against the approved art.

```sh
export MIKUPAN_VITA_LIVEAREA_DIR="$PWD/release-art"
python3 - /path/to/Project-Zero-EU-25th.vpk <<'PY'
import os, sys, zipfile
from pathlib import Path
art = Path(os.environ["MIKUPAN_VITA_LIVEAREA_DIR"]) / "eu"
with zipfile.ZipFile(sys.argv[1]) as archive:
    for name in ("icon0.png", "livearea/contents/bg.png", "livearea/contents/startup.png", "livearea/contents/template.xml"):
        out = art / name
        out.parent.mkdir(parents=True, exist_ok=True)
        with out.open("xb") as f:
            f.write(archive.read("sce_sys/" + name))
PY
bash tools/build-vita-release.sh EU build-art
python3 tools/audit_vita_release.py --eu build-art
```

A fresh build can have a different ZIP digest due to file timestamps.
Compare unpacked SHA-256 digests, including `eboot.bin`, in the JSON report.
For a build without the LiveArea files, the four missing art files are expected differences.
The [LiveArea guide](vita/LIVEAREA.md) describes the startup check and
the host test (`python3 -B tools/test_vita_livearea.py`).

## Selected host checks

Install a C++20 compiler, SDL3 development files, zlib and pkg-config. Fetch
the same headers used by CI for the save, audio and renderer tests. The
undub and data kit tests need a temporary directory outside Git checkouts
because they exercise the tools' output protection.

```sh
export FFV_DEPS_DIR="${FFV_DEPS_DIR:-$HOME/vita-j0/fatal-frame/deps}"
bash tools/fetch-vita-deps.sh --host-tests
export MIKUPAN_SANITIZE=address,undefined
```

For the updater tests, install host development packages for libcurl, libzip,
JsonCpp and libavutil. The runner uses pkg-config or `UPDATER_TEST_FLAGS`
for include and link options. With no flags the tests are offline. Use
`--live` to also read the public feed, and `--sanitize` for ASan and UBSan.
Use `--upgrade` with two complete EU VPKs to verify the candidate offline.
The test simulates a failure on the final executable swap, checks rollback,
then installs the candidate and compares every file in a temporary folder.
It leaves the supplied VPKs untouched. See [Vita updater](docs/VITA-UPDATER.md)
for the release checks.

```sh
python3 -B tools/test_vita_updater.py --sanitize
# Optional pre-release check with both packages, including the approved artwork
python3 -B tools/test_vita_updater.py --sanitize --upgrade previous.vpk candidate.vpk
python3 -B -m unittest discover -s tools -p 'test_*.py'
python3 -B tools/vita_data/test_data.py
python3 -B tools/test_vita_saves.py
python3 -B tools/test_vita_saves.py --qa
python3 -B tools/test_vita_items.py
python3 -B tools/test_vita_undub.py
bash tools/test_vita_light.sh --scene-only  # Omit the flag for the NEON test on ARM
bash tools/test_jp_subtitle_timing.sh
c++ -O2 -pthread -std=c++17 -I vita/gpu_gxm tools/test_vita_adaptive.cpp -o test-adaptive
./test-adaptive
```

## Rebuild the optional Windows texture baker

This uses the same sources as the standalone PC kit. The kit wraps that tool
to prepare the European game with or without the Japanese voice pack.

```sh
cmake -S tools/sgdstitch -B build-baker -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++ \
  "-DCMAKE_EXE_LINKER_FLAGS=-static -static-libstdc++ -static-libgcc -Wl,--no-insert-timestamp -s"
cmake --build build-baker --parallel 3
```

Use `build-baker/sgdstitch.exe` as `VitaDataKit/bin/sgdstitch-win64.exe`.
Include `tools/vita_data/compact*.py` and `tools/vita_data/COMPACT.md` alongside
`prepare_data.py`. The release directory audit checks these files whenever a
`VitaDataKit*.zip` is staged alongside the VPK.
Third-party notices are under `licenses/` and `resources/fonts/`.
