# Project Zero — Native PS Vita Port

**Project Zero** (*Fatal Frame* in North America, *Zero* in Japan) is a 2001
survival-horror game by Tecmo, originally released for the PlayStation 2.

This project runs the European release (SLES-50821) **natively on PS Vita
hardware**, with no emulation and no streaming, as a dedicated PS Vita SELF
(title ID `PZEROEU01`). Rendering goes through a custom, **direct `sceGxm`
backend** written for the Vita GPU; there is no VitaGL or OpenGL translation
layer in the rendering path.

The port is built on top of:

- **[Mikompilation/MikuPan](https://github.com/Mikompilation/MikuPan)**, the
  native PC/Android port of the game that this repository forks for PS Vita
  (pinned as a submodule at `engine/MikuPan`).
- **[Mikompilation/Himuro](https://github.com/Mikompilation/Himuro)**, the
  100% matching PS2 decompilation of the original game, which MikuPan ports.
  Every byte of the original executable matches.

**This is the foundation of the entire port and is used with full credit and
gratitude to the Mikompilation team.**

Further reading:

- [docs/00-audit-mikupan.md](docs/00-audit-mikupan.md): initial technical
  audit of MikuPan for PS Vita feasibility.
- [docs/01-architecture.md](docs/01-architecture.md): frozen PS Vita
  architecture and the spike roadmap.
- [DECISIONS.md](DECISIONS.md): architecture and spike decision log.

## Current Status

**Work in progress / pre-release.** The game boots, runs and is playable from
the title screen through the in-game chapters on real hardware at
**444 / 222 MHz**.

The figures below were measured with v26, before the 30 FPS mode existed: the
game ran one logic tick per displayed frame, so it slowed down whenever the
frame rate dropped below 60.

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

### Frame Rate option

`Options > Display > Frame Rate` chooses between:

- **Uncapped (Variable Speed)**, the default: one game tick per displayed
  frame, as above.
- **30 FPS (Full Speed)**: in 3D gameplay the game runs two ticks per
  displayed frame and draws only the second, so it keeps the PS2's speed at a
  steady 30 FPS. Menus, the pause screen, FMVs and the title screen stay at
  60 FPS. When a heavy fight cannot hold 30 FPS, the game falls back to
  variable speed for a few seconds and then tries again.

The 30 FPS mode has not been measured on hardware yet.

### Remaining work

- Hardware validation of the 30 FPS mode (timing, input, gyro, photos,
  Battle Mode fallback).
- End-to-end save/load round-trip QA at save lanterns on `ux0:`.
- Full playthrough QA pass over all chapters, puzzles, mirrors, and endings.

## Installation

> **No copyrighted game files or Sony proprietary binaries are included or
> distributed with this project.** You must provide your own legally dumped
> copy of the game.

1. Install `MikuPanVita.vpk` with VitaShell. The bubble is named
   **Project Zero**.
2. Copy the data of your own **Project Zero** disc (SLES-50821) to
   `ux0:data/MikuPan/`:
   - `IMG_HD.BIN` and `IMG_BD.BIN`;
   - the `MOVIE/` to `MOVIE5/` folders, beside the two files, to play the
     cutscenes;
   - `IMG_TEX_EU.BIN`, the texture pack baked from the same `IMG_HD.BIN` and
     `IMG_BD.BIN` (see below).
3. Run the game. If something is missing or comes from another release, the
   game says which file to copy and exits when you press X or START.

The PS Vita cannot bake the texture pack itself. Bake it once on a PC, either
by starting desktop MikuPan (EU build) with the same game data, or offline
with [sgdstitch](engine/MikuPan/tools/sgdstitch/README.md):

```sh
sgdstitch bake IMG_HD.BIN IMG_BD.BIN \
  --names engine/MikuPan/src/os/eeiop/cdvd/fnameee.h --out out/
mv out/IMG_TEX.BIN out/IMG_TEX_EU.BIN
```

Where the game looks for its files:

| File | Location |
| --- | --- |
| `IMG_HD.BIN` + `IMG_BD.BIN` | The first folder holding both: `ux0:data/MikuPan/`, then `ux0:data/MikuPan/game/`. Paths set in `mikupan.ini` (`iso_path`, `img_hd_path` / `img_bd_path`, `data_folder`) are checked first. |
| `MOVIE/` to `MOVIE5/` | Beside the `IMG_HD.BIN` / `IMG_BD.BIN` that were found. |
| `IMG_TEX_EU.BIN` | `ux0:data/MikuPan/`, then `ux0:data/MikuPan/game/`. The undub pack uses the same locations. |
| `mikupan.ini` (settings) | `ux0:data/MikuPan/mikupan.ini` |
| Saves | `ux0:data/MikuPan/BASLES-50821zero0/` |
| Logs | `ux0:data/MikuPan/logs/boot.log`, plus `watchdog.txt` when `run_diag.flag` exists |

Older installs kept the settings and saves in
`ux0:data/Mikompilation/MikuPan/`. They are moved to `ux0:data/MikuPan/` on
the first launch. A file that already exists in the new folder is kept, and
the old copy is left in place.

Saves are written with atomic `.tmp` / `.bak` crash-safe writes. The Vita
build cannot read PS2 memory cards or save exports itself: import them with
desktop MikuPan (EU build), which uses the same save codec, then copy its
`BASLES-50821zero0/` folder to `ux0:data/MikuPan/`.

Normal boots skip the self-tests (ILP32 contract tests, FFmpeg MPEG-2 probe,
16 MiB storage read benchmark). Create an empty
`ux0:data/MikuPan/run_diag.flag` to run them and log the results to
`boot.log`.

Frame tracing is off by default. Enable it with that same flag, with
`frame_trace=1` in `ux0:data/MikuPan/config/startup.txt`, or with a positive
`trace_done_after_frames` in `autotest.cfg`. On a tracing run, create
`ux0:data/MikuPan/trace_dump.flag` to request an on-demand dump. On-demand
dumps and autotest checkpoints use `logs/frametrace.bin`. Clean exits use
`logs/frametrace-exit.bin`. Read either with `tools/parse_frametrace.py`.

### Japanese voices (undub)

The undub plays the voices, sound effects and movies of the Japanese
release, *Zero* (SLPS-25074), and Miku's original model, over your EU game
data. You need your own dump of the Japanese disc.

1. Make a slim copy and bake its texture pack offline with
   [sgdstitch](engine/MikuPan/tools/sgdstitch/README.md):

   ```sh
   python3 tools/make_undub_pack.py /path/to/Zero.iso /path/to/undub \
     --bake /path/to/EU-game-data --sgdstitch /path/to/sgdstitch \
     --pack-out /path/to/packs
   ```

   Both inputs can be an ISO or a folder of extracted files. The slim copy
   keeps only the archive entries the undub reads (about 1.3 GiB, or 256 MiB
   with `--no-movies`). If `sgdstitch` is in PATH, omit `--sgdstitch`. If you
   omit `--pack-out`, the pack goes next to the slim folder. Both output
   locations must be outside the Git checkout.
2. Copy the slim folder to `ux0:data/MikuPan/undub/` and
   `IMG_TEX_EU_UNDUB.BIN` to `ux0:data/MikuPan/`. The pack only matches that
   slim folder and the EU game data it was baked from.
3. On the Vita, open Options > Special, press **Search** under Japanese Disc,
   and restart the game. Setting `enabled = 1` in the `[undub]` section of
   `mikupan.ini` does the same.

To use the full Japanese disc instead, copy its ISO or its extracted archive
and movie folders to `ux0:data/MikuPan/undub/`. Bake a matching pack by
enabling the undub with that data in desktop MikuPan and starting the game
once. Packs baked for the full disc and the slim folder are not
interchangeable.

If the pack is missing or stale, the game starts without the undub and
Options > Special says why.

The VPK carries the complete English subtitle bank
(`resources/text/english_subtitles.po`) for the Japanese voices: choose
English in the game's language menu.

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
- **Full-speed 30 FPS mode**: two game ticks per displayed frame in 3D
  gameplay, the first one run without GPU work, with display pacing on every
  second vblank and an automatic fallback for scenes that cannot hold it.
- **Hardware Morton-swizzled power-of-two textures** and **32×32 tiled
  render targets**, matching the Vita GPU's preferred memory layouts.
- **HSR-friendly opaque/cutout shader split**: opaque geometry avoids
  `discard` so the hidden-surface-removal (double-speed depth-only) path
  stays effective.
- **18 MiB bounded `MeshCache`** with retired GPU buffer block reuse: the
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
- **Self-contained VPK**: the RmlUi screens, translations, subtitles and fonts
  ship in `app0:/resources`; only the game data goes on the memory card.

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
       -DMIKUPAN_PLATFORM=vita -DMIKUPAN_REGION=EU -DMIKUPAN_GPU_BACKEND=gxm
   cmake --build build-vita
   ```

   The output is `build-vita/MikuPanVita.vpk`. LiveArea art is not part of
   the repository: point `-DMIKUPAN_VITA_LIVEAREA_DIR=<folder>` at a folder
   holding `eu/icon0.png` and `eu/livearea/contents/{bg.png,startup.png,template.xml}`
   (8-bit indexed PNGs), or the VPK gets the default bubble. Release builds
   can turn the per-draw timers off with `-DMIKUPAN_VITA_PERF_PROFILE=OFF`.

4. **Sanity-check the image** before installing:

   ```sh
   python3 tools/check_vita_image.py --region EU \
       --elf build-vita/MikuPanVita \
       --engine-lib build-vita/libMikuPanEU.a \
       --velf build-vita/MikuPanVita.velf \
       --vpk build-vita/MikuPanVita.vpk \
       --toolchain-prefix "$VITASDK/bin/arm-vita-eabi-"
   ```

The US build (`-DMIKUPAN_REGION=US`, *Fatal Frame*, SLUS-20388) still
compiles and passes the same checks, but it is not released.

## Repository Layout

```text
vita/               PS Vita port: sceGxm backend, platform layer, shaders,
                    Vita CMake build (MikuPanVita.vpk)
engine/MikuPan/     Pinned PS Vita fork of Mikompilation/MikuPan (submodule)
tools/              Build & QA tooling (FFmpeg cross-build, .gxp shader
                    compiler, image checker, undub pack tool, autotest harness)
docs/               Technical audit and frozen architecture documents
DECISIONS.md        Architecture and spike decision log
```

## Credits & Acknowledgments

- **Anezium**, for the [original PS Vita port](https://github.com/Anezium/MikuPan-PSVita).
- **[Mikompilation team](https://github.com/Mikompilation)**, for **[MikuPan](https://github.com/Mikompilation/MikuPan)**
  and **[Himuro](https://github.com/Mikompilation/Himuro)**, the foundation of
  this entire port. Without their PS2 decompilation and native engine work,
  none of this would exist.
- **prinsep** for the MikuPan logo.
- **[VitaSDK](https://vitasdk.org/)** and the **vitasdk** toolchain maintainers.
- **[SDL3](https://github.com/libsdl-org/SDL)**, **[RmlUi](https://github.com/mikke89/RmlUi)**,
  **[FFmpeg](https://ffmpeg.org/)**, **[cglm](https://github.com/recp/cglm)** and
  **[spdlog](https://github.com/gabime/spdlog)**, the libraries this port and
  MikuPan are built with.
- **URW++** for the C059 Roman and URW Chancery L fonts (notices in
  `engine/MikuPan/resources/fonts/`).
- **Tecmo / Koei Tecmo**, for creating *Project Zero / Fatal Frame* (2001).

## License

**GNU AGPL-3.0**, matching upstream MikuPan.

[NOTICE](NOTICE) sets out the section 7(b) attribution requirement for new
PS Vita contributions by Anezium. The VPK includes both NOTICE and [LICENSE](LICENSE).

When distributing a VPK, provide its Corresponding Source under section 6,
including the matching engine sources and build scripts. No game assets or Sony
proprietary binaries are ever distributed.
