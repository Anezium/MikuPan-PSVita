# Project Zero (Fatal Frame) for PS Vita

**v2.0.0 · EU only · `PZEROEU01`**

Explore Himuro Mansion with the Camera Obscura. This unofficial port by
[Anezium](https://github.com/Anezium) runs natively on PS Vita at **960 × 544**.
It builds on [MikuPan](https://github.com/Mikompilation/MikuPan) (`v1.0.0+`,
`5a11cd66`) and [Himuro](https://github.com/Mikompilation/Himuro) by the
Mikompilation team.

[Download v2.0.0](https://github.com/Anezium/MikuPan-PSVita/releases/tag/v2.0.0) · [Changelog](https://github.com/Anezium/MikuPan-PSVita/blob/v2.0.0/CHANGELOG.md) · [Install](#installation) · [Graphics & performance](#graphics-performance-and-platform-choices) · [Japanese voices](#japanese-voices-and-movies) · [Controls](#controls) · [Report a problem](#reporting-a-problem)

<p>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/camera-obscura.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/camera-obscura.png" alt="A spirit caught in the blue ring of the Camera Obscura"></a>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/armor.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/armor.png" alt="Miku shines her flashlight between two suits of armor"></a>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/himuro.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/himuro.png" alt="Miku beside a torn screen in the Entrance Hall"></a>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/final-shot.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/final-shot.png" alt="The final hit in Mission 01 deals 120 damage"></a>
</p>

*Captured on a PS Vita. [View all eight screenshots](https://github.com/Anezium/MikuPan-PSVita/tree/media/screenshots).*

## What’s new in v2.0.0

- **Full MikuPan `v1.0.0+` visual & UX parity (`5a11cd66`).** Ports upstream
  flashlight starbursts and halos (`DrawStarRay` / `SetRenzFlare`), ghost glow,
  trails, and fade-out effects (`heat_ghost_f`), depth focus, cutscene fade
  fixes, pond clipping, enlarged 16:9 corner mini map, and the **Original Title
  Screen** toggle (**Settings → Game → Interface → Original Title Screen**).
- **Late-game stability & EU album overhaul.** Fixes critical Nights 2–4
  crashes and out-of-bounds bugs (including `PosInAreaJudge1`, Magatoki
  animation release, floating ghost tables, enemy light counters, door loops,
  and FMV soft-reset cleanup) plus multi-slot EU photo album loading/saving,
  32-bit album header reads, and safe directory repair even when exported PNG
  photos fill `ux0:data/MikuPan/`.
- **Native 960 × 544 `sceGxm` renderer (71 compiled shaders).** Runs 60
  packaged shaders in the VPK + 11 embedded shaders in `eboot.bin` with unified
  3D/2D LRU VRAM eviction, hardware GPU YUV420p FMV decoding, and runtime
  **3D Resolution** switching (**Settings → Display → 3D Resolution**: **Native
  960 × 544**, **Balanced 768 × 448**, **Performance 672 × 384**, **Compact
  576 × 320**) while keeping HUD and menus crisp at 960 × 544.
- **Five languages, optional Japanese audio & optional Japanese text.** Choose
  English, French, German, Italian, or Spanish at startup. Add optional
  Japanese voices/movies via `VitaDataKit` (**Settings → Special → Japanese
  Undub**) and optional original PS2 Japanese game text (**Settings → Special →
  Japanese Text**). Players upgrading from `v1.2.1 Beta` keep their existing
  `ux0:data/MikuPan/JapaneseText.bin`; fresh `v2.0.0` installs include it via
  `VitaDataKit` (or `Data-JP-Text.zip`).
- **Gyro aiming, exploration options & in-game auto-updater.** Includes gyro
  viewfinder aiming, mini map, improved movement collisions, numbered door
  puzzle overlay, PNG album photo export, borderless `ad0` LiveArea, and the
  native PlayStation auto-updater (**Settings → Special → Check for Updates**,
  [updater guide](https://github.com/Anezium/MikuPan-PSVita/blob/v2.0.0/docs/VITA-UPDATER.md)).

## Graphics, performance and platform choices

The Vita port is tuned around the **SGX543** tile-based GPU and 60 MiB CDRAM
budget while keeping the PS2 atmosphere and full lighting intact:

- **Why EU-only (`SLES-50821`)?** Project Zero EU includes full English (plus
  French, German, Italian, and Spanish) alongside optional Japanese undub and
  Japanese text. Because this is a native engine port rather than PS2
  emulation, it runs at full **60 Hz / 30 FPS** (or **60 FPS Experimental**) in
  16:9 with none of the original PAL 50 Hz drawbacks. Focusing on one region
  keeps the pre-baked texture packs, updater, and maintenance clean.
- **Full dynamic lighting & effects enabled by default.** Per-pixel spotlight
  lighting (flashlight + up to 3 dynamic spotlights with cone attenuation and
  specular), ambient/directional/point/ghost lights, dynamic mirror
  reflections, pond haze, flashlight starbursts, ghost glow/trails/fade-out,
  and depth focus all run at native **960 × 544**.
- **Frame rate (`30 FPS` default, `60 FPS Experimental` optional).**
  - **30 FPS (recommended default):** Runs 60 simulation ticks/s at normal
    speed. Hardware sweep across all **5 Story Chapters**, all **20 Battle Mode
    stages**, and all **26 playable Mansion rooms** held a locked **30.0 FPS**
    at native `960 × 544` (`7.6–13.7 ms` CPU `work_avg` inside the `33.3 ms`
    budget, peak CDRAM `30.9 / 60.0 MiB`).
  - **60 FPS (Experimental):** Holds **59.9 FPS** in Prologue Monochrome, Night
    1 Entrance Hall, Camera Obscura Finder, Night 1 Mirror Room, and Battle
    Stage 0 start (dipping to **47.7–55.5 FPS** during heavy ghost grabs with
    fullscreen distortion).
  - **Uncapped:** Ties game speed to frame rate in heavy scenes.
- **Dynamic Shadows (`Off` by default; opt-in `Player (Fast)` / `Player (Sharp)`).**
  Enable Miku’s projected cast shadow in **Settings → Display → Dynamic
  Shadows** (**Off** / **Player (Fast)** 128 px / **Player (Sharp)** 256 px).
  Miku’s shadow renders in a zero-split pre-scene pass (`+0.3–0.7 ms`, staying
  locked at 30.0 FPS). Projected **room-object/furniture** shadow casters are
  intentionally omitted on PS Vita: the PS2 engine redraws each caster mid-frame,
  which forces a full `960 × 544` colour+depth tile store and reload (~8.4 MiB)
  per caster on SGX543 and drops frame rate below 25 FPS. Baked PS2 environment
  shadows remain fully intact.
- **Disabled PC-only post-processing.** MSAA (`SCE_GXM_MULTISAMPLE_NONE`), HDR
  output, and the CRT filter are disabled on Vita to preserve native `960 × 544`
  bandwidth and CDRAM headroom. Dither filtering stays on crisp PS2 Native.
  See [docs/V30-PERFORMANCE.md](https://github.com/Anezium/MikuPan-PSVita/blob/v2.0.0/docs/V30-PERFORMANCE.md)
  for detailed hardware profiling.

## Installation

The Vita port supports only the European PS2 edition of **Project Zero**
(`SLES-50821`). Use your own disc to prepare the data for `PZEROEU01`.
Allow **5 GB** on the Vita, or **7 GB** with the optional Japanese pack.

**Already playing `v1.1.0`–`v1.2.1 Beta`?** Back up `ux0:data/MikuPan/` with
your saves, album, and settings, then update directly from the title screen via
the **in-game PlayStation auto-updater** (or install the new VPK over your
existing `PZEROEU01` bubble with VitaShell). Existing EU data, saves, settings,
and `JapaneseText.bin` are preserved automatically.

1. Download [Project-Zero-EU-25th.vpk](https://github.com/Anezium/MikuPan-PSVita/releases/download/v2.0.0/Project-Zero-EU-25th.vpk)
   for the Vita and [VitaDataKit-EU-25th.zip](https://github.com/Anezium/MikuPan-PSVita/releases/download/v2.0.0/VitaDataKit-EU-25th.zip)
   for your computer. The [installation guide](https://github.com/Anezium/MikuPan-PSVita/releases/download/v2.0.0/INSTALL.md)
   is available in English and French.
2. Extract the kit and install Python 3.10 or later. A texture tool is included
   for Windows x64. On macOS or Linux, install CMake 3.20+ and a C++17
   compiler and use `python3` in place of `py -3`.
3. Open a terminal in the `VitaDataKit` folder. Choose **one** command and
   substitute the paths to your uncompressed ISOs or extracted disc folders.
   Use a new output folder outside the source folders.

   **European game**

   ```sh
   py -3 prepare_data.py "Project Zero (Europe).iso" --out MikuPan
   ```

   **European game with Japanese audio** · also requires Zero Japan (`SLPS-25074`)

   ```sh
   py -3 prepare_data.py "Project Zero (Europe).iso" --japanese "Zero (Japan).iso" --out MikuPan
   ```

4. Copy the generated **MikuPan** folder into **`ux0:data/`**. Check for
   `ux0:data/MikuPan/IMG_HD.BIN`. If you see two nested `MikuPan` folders,
   move the contents up one level. Leave the ISO on your computer.
5. Install the VPK with VitaShell. Open **Project Zero**, choose your language
   and press **START** during the Wanadoo or Tecmo logo to skip both logos.

The kit checks the prepared files. Keep `IMG_HD.BIN`, `IMG_BD.BIN`,
`IMG_TEX_EU.BIN` and all five movie folders together.

## Japanese voices and movies

1. Prepare both discs with the second command above. If you already have
   the EU data, add only `undub/` and `IMG_TEX_EU_UNDUB.BIN` to
   `ux0:data/MikuPan/`. Keep the original `IMG_TEX_EU.BIN`.
2. From the title screen, open **Settings → Special → Japanese Disc**
   and select **Search**. A successful search enables **Japanese Undub**.
3. Leave Settings, close the game and start it again. Choose your usual
   language. To switch back, turn **Japanese Undub** off and restart.

One switch changes the voices, sound effects, movies and Miku’s model.
Movies without a Japanese replacement use the European version. The
credits stay in your chosen language.

## Controls

| Vita input | Action |
| --- | --- |
| Left stick or D-pad | Move |
| Circle | Raise or lower the Camera Obscura, cancel in menus |
| Right stick | Aim with the Modern layout |
| Cross | Search, confirm or take a photo |
| R | Take a photo with the finder raised |
| Triangle | Open the pause menu |
| START | Pause or skip a cutscene |

Use **Settings → Controls** to choose Hold or Toggle for the camera.
Classic uses the left stick for aiming. **D-Pad Film Swap** assigns up and
down to film changes. For gyro drift, use **Recalibrate Gyro** and rest the
Vita on a flat surface for a moment.

## Reporting a problem

When reporting a problem, include the game version, night, room, language,
Japanese audio/text setting, frame rate mode, 3D resolution, and what happened.
Attach `ux0:data/MikuPan/logs/boot.log` if available (do not include game data
or disc images).

## Source and credits

[Download the matching source](https://github.com/Anezium/MikuPan-PSVita/releases/download/v2.0.0/Project-Zero-EU-25th-Source.zip) or [browse the release tag](https://github.com/Anezium/MikuPan-PSVita/tree/v2.0.0).
The archive contains the Vita and engine sources, `REBUILD.md`, `CHANGELOG.md`
and the hardware test results in `docs/V30-PERFORMANCE.md`.

Thanks to **Mikompilation** for [Himuro](https://github.com/Mikompilation/Himuro),
the matching PS2 decompilation, and [MikuPan](https://github.com/Mikompilation/MikuPan),
the native engine that made this port possible. [PS Vita port by Anezium](https://github.com/Anezium/MikuPan-PSVita).

[GNU AGPL-3.0](https://github.com/Anezium/MikuPan-PSVita/blob/main/LICENSE) ·
[Attribution notice](https://github.com/Anezium/MikuPan-PSVita/blob/main/NOTICE).
When distributing the VPK, provide the corresponding source, including the
matching engine and build scripts. Game data comes from your own discs.
