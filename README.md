# Fatal Frame / Project Zero — Native PS Vita Port

**Fatal Frame** (known as **Project Zero** in Europe, *Zero* in Japan) is a 2001
survival-horror game by Tecmo, originally released for the PlayStation 2.

This project runs the game **natively on PS Vita hardware** — no emulation, no
streaming — as a dedicated PS Vita SELF (`PZEROEU01`). Rendering goes through a
custom, **direct `sceGxm` backend** written for the Vita GPU; there is no VitaGL
or OpenGL translation layer in the rendering path.

The port is built on top of:

- **[Mikompilation/MikuPan](https://github.com/Mikompilation/MikuPan)** — the
  native PC/Android port of the game that this repository forks for PS Vita
  (pinned as a submodule at `engine/MikuPan`).
- **[Mikompilation/Himuro](https://github.com/Mikompilation/Himuro)** — the
  100% matching PS2 decompilation of the original game, which MikuPan ports.
  Every byte of the original executable matches.

**This is the foundation of the entire port and is used with full credit and
gratitude to the Mikompilation team.**

Further reading:

- [docs/00-audit-mikupan.md](docs/00-audit-mikupan.md) — initial technical
  audit of MikuPan for PS Vita feasibility.
- [docs/01-architecture.md](docs/01-architecture.md) — frozen PS Vita
  architecture and the spike roadmap.
- [DECISIONS.md](DECISIONS.md) — architecture and spike decision log.

## Current Status

**Work in progress / pre-release.** The game boots, runs and is fully playable
in-engine on real hardware from the title screen through the in-game chapters,
with real-hardware benchmarks measured on a PS Vita at **444 / 222 MHz**:

| Scenario (`672×384` internal scene, `960×544` output) | Result |
| --- | --- |
| Title screen (live 3D room, 401 draws) | **53.8 – 55.0 FPS** |
| Pause menu (`Triangle`) | **59.7 FPS** (locked 60 FPS, 4.3 ms) |
| FMV cutscenes (`.pss` MPEG-2, 3 slice threads) | **59.7 FPS** (13.6 ms) |
| RmlUi menus (Load / Options) | **48.5 – 59.8 FPS** |
| Prologue (`R000`) | **47.2 FPS** steady (max **57.2 FPS**, 9.0 ms CPU) |
| Night 1 Entrance Hall (`R000`) | **48.1 FPS** steady (max **55.7 FPS**) |
| Himuro Courtyard (`R016`) | **42.8 FPS** steady (max **55.9 FPS**) |
| Camera Obscura viewfinder + hardware depth visibility (`sceGxm` visibility buffer) | **Verified on hardware** (`vis=1, occ=0`, **36.0 FPS** steady w/ finder raised, **33.5 FPS** photo review, **38.8 FPS** Night 1 steady) |
| Battle Mode (570 draws/frame, ghost deform + aura) | **32.1 FPS** (`30.6 ms` CPU) |
| Static `.bss` footprint | **44.14 MiB** (within the 45 MiB gate, `ATTRIBUTE2=12` extended memory) |

### Remaining work

- End-to-end save/load round-trip QA at save lanterns on `ux0:`.
- Full playthrough QA pass over all chapters, puzzles, mirrors, and endings.
- PAL/EU (`SLES-50821`) SELF build (US ships first).

## Installation

> **No copyrighted game files or Sony proprietary binaries are included or
> distributed with this project.** You must provide your own legally dumped
> copy of the game.

1. Install `MikuPanVita.vpk` on your console with VitaShell.
2. Copy your legally dumped **NTSC-U** (*Fatal Frame*, SLUS-20388) game data
   to `ux0:data/MikuPan/`:
   - `IMG_HD.BIN` and `IMG_BD.BIN` from the disc;
   - the optional `MOVIE/` folder (beside the two files) to play cutscenes;
   - `IMG_TEX_EU.BIN` (EU) or `IMG_TEX.BIN` (US), pre-baked once by the
     desktop MikuPan build from the same game data.
3. Run the game. Files from older installs are moved automatically on first
   launch. If a file already exists in the new folder, it is kept and the
   old copy is left in place.

Where the game looks for its files:

| File | Location |
| --- | --- |
| `IMG_HD.BIN` + `IMG_BD.BIN` | The first folder holding both: `ux0:data/MikuPan/`, then `ux0:data/MikuPan/game/`. Paths set in `mikupan.ini` (`iso_path`, `img_hd_path` / `img_bd_path`, `data_folder`) are checked first. |
| `MOVIE/` | Beside the `IMG_HD.BIN` / `IMG_BD.BIN` that were found. |
| `IMG_TEX_EU.BIN` (EU) or `IMG_TEX.BIN` (US) | `ux0:data/MikuPan/`, then `ux0:data/MikuPan/game/`. Undub packs use the same locations. |
| `mikupan.ini` (settings) | `ux0:data/MikuPan/mikupan.ini` |
| Saves | `ux0:data/MikuPan/BASLES-50821zero0/` (EU) or `ux0:data/MikuPan/BASLUS-20388zero0/` (US). `BESLES-50821zero0` is the EU PS2 save-transfer name. |
| Logs | `ux0:data/MikuPan/logs/boot.log`, plus `watchdog.txt` when `run_diag.flag` exists |

Saves are written with atomic `.tmp` / `.bak` crash-safe writes, and PS2
save transfer (memory card, PSU/MAX/XPS/SPS/CBS) is supported through the
same codec as upstream MikuPan.

Normal boots skip the self-tests (ILP32 contract tests, FFmpeg MPEG-2 probe,
16 MiB storage read benchmark). Create an empty
`ux0:data/MikuPan/run_diag.flag` to run them and log the results to
`boot.log`.

### Japanese voices (undub)

The undub plays the voices, sound effects and movies of the Japanese
release, *Zero* (SLPS-25074), and Miku's original model, over your US or EU
game data. You need your own dump of the Japanese disc.

1. Make a slim copy and bake its texture pack offline with
   [sgdstitch](engine/MikuPan/tools/sgdstitch/README.md):

   ```sh
   python3 tools/make_undub_pack.py /path/to/Zero.iso /path/to/undub \
     --bake /path/to/EU-or-US-game-data --sgdstitch /path/to/sgdstitch \
     --pack-out /path/to/packs
   ```

   The Japanese and EU or US inputs can each be an ISO or a folder of
   extracted files. The slim copy keeps only the archive entries the undub
   reads (about 1.3 GiB, or 256 MiB with `--no-movies`). If `sgdstitch` is in
   PATH, omit `--sgdstitch`. If you omit `--pack-out`, the pack goes next to
   the slim folder. Both output locations must be outside the Git checkout.
2. Copy the slim folder to `ux0:data/MikuPan/undub/` and the resulting
   `IMG_TEX_UNDUB.BIN` (US) or `IMG_TEX_EU_UNDUB.BIN` (EU) to
   `ux0:data/MikuPan/`. The pack matches that slim folder and the EU or US
   game data it was baked from.
3. On the Vita, open Options > Special, press **Search** under Japanese Disc,
   and restart the game. Setting `enabled = 1` in the `[undub]` section of
   `mikupan.ini` does the same.

To use the full Japanese disc instead, copy its ISO or its extracted archive
and movie folders to `ux0:data/MikuPan/undub/`. Bake a matching pack by
enabling the undub with that data in desktop MikuPan and starting the game
once. Packs baked for the full disc and the slim folder are not interchangeable.

If the pack is missing or stale, the game starts without the undub and
Options > Special says why.

English subtitles for the undub come with the EU build only: the US release
has no subtitle track. The EU VPK carries the complete English subtitle bank
(`resources/text/english_subtitles.po`); choose English in the game's
language menu.

## Controls

| Input | Action |
| --- | --- |
| Left Stick / D-Pad | Move |
| Right Stick | Look / aim |
| R Button | Raise Camera Obscura viewfinder |
| Cross | Shutter — take photo / confirm |
| Circle | Cancel / lower viewfinder |
| Triangle | Pause menu |
| Start | Skip cutscene / pause |

## Technical Highlights

- **Direct `sceGxm` backend** (`vita/gpu_gxm/`): no VitaGL, no GL-to-GXM
  translation. All 30 shaders are offline-compiled `.gxp` **FP16** shaders.
- **Hardware Morton-swizzled power-of-two textures** and **32×32 tiled
  render targets**, matching the Vita GPU's preferred memory layouts.
- **HSR-friendly opaque/cutout shader split**: opaque geometry avoids
  `discard` so the hidden-surface-removal (double-speed depth-only) path
  stays effective.
- **18 MiB bounded `MeshCache`** with retired GPU buffer block reuse — the
  streaming mesh pool never grows past a fixed budget.
- **64-bit `sceIoPread`-backed `SDL_IOStream`** for game data, with
  suspend/resume recovery (`scePower` callbacks re-open stalled I/O).
- **ILP32-safe atomic saves**: PS2 save codec hardened for 32-bit ARMv7
  (`size_t`/pointer width), with `.tmp` + `.bak` + `sceIoSync` write ordering.
- **Built-in FPS counter**: optional top-left 7-segment overlay toggleable in
  `Options -> Display -> Show FPS` (single GXM draw call, zero overhead when
  disabled).
- **Native PS Vita gyroscope aiming** (`SceMotion`): optional 6-axis Camera
  Obscura motion aiming toggleable in `Options -> Controls -> Gyro Aim` with
  sensitivity, axis mode (Yaw/Roll), invert X/Y, and live auto-calibration.

## Building from Source

Requirements: [VitaSDK](https://vitasdk.org/) with `VITASDK` set in your
environment, CMake 3.25+, Ninja, and Python 3.

1. **Cross-build FFmpeg for Vita** (MPEG-1/2 video, MPEG-PS demuxing only):

   ```sh
   tools/build-ffmpeg-vita.sh
   ```

2. **Compile the `.gxp` shaders** (offline, via the shadertool VPK):

   ```sh
   tools/compile_shaders_gxp.py
   ```

3. **Configure and build** the Vita SELF and VPK:

   ```sh
   cmake -S vita -B build-vita -G Ninja -DCMAKE_BUILD_TYPE=Release \
       -DMIKUPAN_PLATFORM=vita -DMIKUPAN_REGION=US -DMIKUPAN_GPU_BACKEND=gxm
   cmake --build build-vita
   ```

   The output is `build-vita/MikuPanVita.vpk`.

4. **Sanity-check the image** before installing:

   ```sh
   python3 tools/check_vita_image.py --region US \
       --elf build-vita/MikuPanVita \
       --velf build-vita/MikuPanVita.velf \
       --vpk build-vita/MikuPanVita.vpk \
       --toolchain-prefix "$VITASDK/bin/arm-vita-eabi-"
   ```

## Repository Layout

```text
vita/               PS Vita port: sceGxm backend, platform layer, shaders,
                    Vita CMake build (MikuPanVita.vpk)
engine/MikuPan/     Pinned PS Vita fork of Mikompilation/MikuPan (submodule)
tools/              Build & QA tooling (FFmpeg cross-build, .gxp shader
                    compiler, image checker, autotest harness)
docs/               Technical audit and frozen architecture documents
DECISIONS.md        Architecture and spike decision log
```

## Credits & Acknowledgments

- **Mikompilation team** — for **[MikuPan](https://github.com/Mikompilation/MikuPan)**
  and **[Himuro](https://github.com/Mikompilation/Himuro)**, the foundation of
  this entire port. Without their PS2 decompilation and native engine work,
  none of this would exist.
- **prinsep** for the MikuPan logo.
- **[VitaSDK](https://vitasdk.org/)** and the **vitasdk** toolchain maintainers.
- **[SDL3](https://github.com/libsdl-org/SDL)**, **[RmlUi](https://github.com/mikke89/RmlUi)**,
  **[FFmpeg](https://ffmpeg.org/)**, **[cglm](https://github.com/recp/cglm)** and
  **[spdlog](https://github.com/gabime/spdlog)** — the libraries this port and
  MikuPan are built with.
- **Tecmo / Koei Tecmo** — for creating *Fatal Frame / Project Zero* (2001).

## License

**GNU AGPL-3.0**, matching upstream MikuPan.

Per section 13 of the AGPL: any distributed `MikuPanVita.vpk` must be
accompanied by the **exact matching source** of both this repository and the
pinned `engine/MikuPan` fork it was built from. No game assets or Sony
proprietary binaries are ever distributed.
