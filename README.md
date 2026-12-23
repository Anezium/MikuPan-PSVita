# Project Zero (Fatal Frame) for PS Vita

**v2.1.0 · EU only · `PZEROEU01`**

<p>
  <a href="https://ko-fi.com/anezium" target="_blank">
    <img height="36" style="border:0px;height:36px;" src="https://storage.ko-fi.com/cdn/kofi4.png?v=6" border="0" alt="Buy Me a Coffee at ko-fi.com" />
  </a>
</p>

Explore Himuro Mansion with the Camera Obscura. This unofficial port by
[Anezium](https://github.com/Anezium) runs natively on PS Vita at **960 × 544**.
It builds on [MikuPan](https://github.com/Mikompilation/MikuPan) (`v1.0.0+`,
`5a11cd66`) and [Himuro](https://github.com/Mikompilation/Himuro) by the
Mikompilation team.

[Download v2.1.0](https://github.com/Anezium/MikuPan-PSVita/releases/tag/v2.1.0) · [Changelog](https://github.com/Anezium/MikuPan-PSVita/blob/v2.1.0/CHANGELOG.md) · [Install](#installation--updating) · [Japanese audio & text](#japanese-voices-movies--text) · [Controls](#controls) · [Performance & limitations](#what-to-expect-performance--limitations) · [Technical overview](#technical-overview)

<p>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/camera-obscura.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/camera-obscura.png" alt="A spirit caught in the blue ring of the Camera Obscura"></a>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/armor.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/armor.png" alt="Miku shines her flashlight between two suits of armor"></a>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/himuro.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/himuro.png" alt="Miku beside a torn screen in the Entrance Hall"></a>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/final-shot.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/final-shot.png" alt="The final hit in Mission 01 deals 120 damage"></a>
</p>

*Captured on a PS Vita. [View all eight screenshots](https://github.com/Anezium/MikuPan-PSVita/tree/media/screenshots).*

---

## What’s new in v2.1.0

- **Miku's Xbox costumes.** Import nine costumes from your own European Xbox
  copy, among them three kimonos with a paper lantern, the China dress, and
  the Japanese school uniform ([how to](#xbox-costumes)).
- **Cheats.** **Settings → Special** now has one-shot ghosts, infinite health,
  infinite film, a costume picker, an item refill, and all camera upgrades
  ([details](#cheats)).
- **Finer film grain.** The grain is again made of three fading layers of
  small grains, like on the PS2, in place of large, frozen blocks.
- **Undistorted photo effect.** Taking a photo no longer squeezes the negative
  image or leaves bands at the sides of the screen.

### Since v2.0.0

- **Full MikuPan `v1.0.0+` visual & gameplay parity.** Brings upstream
  flashlight starbursts and halos, ghost glow/trails/fade-out effects, depth
  focus, cutscene fade fixes, pond clipping, courtyard rope shadows, the
  enlarged 16:9 corner mini map, and the **Original Title Screen** toggle
  (**Settings → Game → Interface → Original Title Screen**).
- **Late-game stability & EU Photo Album fixes.** Resolves critical Nights 2–4
  crashes and memory bugs across maps, ghosts, cutscenes, and FMV soft-resets,
  and restores full multi-slot EU photo album loading and saving even when
  exported PNG photos are stored in `ux0:data/MikuPan/`.
- **Locked 30 FPS at native 960 × 544 + optional 60 FPS mode.** Runs the full
  game with full dynamic lighting, mirror reflections, and GPU-accelerated
  cutscenes, plus runtime **3D Resolution** switching (**Settings → Display →
  3D Resolution**) while keeping menus and HUD crisp at `960 × 544`.
- **Five European languages + optional Japanese audio & text.** Pick English,
  French, German, Italian, or Spanish on boot, with optional Japanese voices,
  movies, and original PS2 Japanese game text.
- **Vita-native extras.** Gyro viewfinder aiming, numbered door puzzle overlay,
  PNG album photo export, borderless `ad0` LiveArea, and an in-game PlayStation
  auto-updater (**Settings → Special → Check for Updates**,
  [updater guide](https://github.com/Anezium/MikuPan-PSVita/blob/v2.1.0/docs/VITA-UPDATER.md)).

## Installation & updating

The Vita port supports only the European PS2 edition of **Project Zero**
(`SLES-50821`). Use your own disc to prepare the data for `PZEROEU01`.
Allow **5 GB** on the Vita, or **7 GB** with the optional Japanese pack.

> **Already playing `v1.1.0`–`v2.0.0`?** Back up `ux0:data/MikuPan/` with
> your saves, album, and settings, then update directly from the title screen
> via the **in-game PlayStation auto-updater** (or install the new VPK over your
> existing `PZEROEU01` bubble with VitaShell). Your EU data, saves, settings,
> and existing `JapaneseText.bin` stay untouched. *(If you are on `v1.00 Beta`,
> install the VPK once over your existing bubble with VitaShell.)*

1. Download [Project-Zero-EU-25th.vpk](https://github.com/Anezium/MikuPan-PSVita/releases/download/v2.1.0/Project-Zero-EU-25th.vpk)
   for the Vita and [VitaDataKit-EU-v2.1.0.zip](https://github.com/Anezium/MikuPan-PSVita/releases/download/v2.1.0/VitaDataKit-EU-v2.1.0.zip)
   for your computer. The [installation guide](https://github.com/Anezium/MikuPan-PSVita/releases/download/v2.1.0/INSTALL.md)
   is available in English and French. *(The VPK keeps the filename
   `Project-Zero-EU-25th.vpk` so the built-in auto-updater in `v1.1.0`–`v1.2.1`
   can find and install `v2.1.0` automatically.)*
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

   **European game with Japanese audio & text** · also requires Zero Japan (`SLPS-25074`)

   ```sh
   py -3 prepare_data.py "Project Zero (Europe).iso" --japanese "Zero (Japan).iso" --out MikuPan
   ```

4. Copy the generated **MikuPan** folder into **`ux0:data/`**. Check for
   `ux0:data/MikuPan/IMG_HD.BIN`. If you see two nested `MikuPan` folders,
   move the contents up one level. Leave the ISO on your computer.
5. Install the VPK with VitaShell. Open **Project Zero**, choose your language,
   and press **START** during the Wanadoo or Tecmo logo to skip both logos.

Keep `IMG_HD.BIN`, `IMG_BD.BIN`, `IMG_TEX_EU.BIN`, and all five movie folders
together in `ux0:data/MikuPan/`.

## Japanese voices, movies & text

- **Japanese voices & movies (Undub):** Prepare both discs with the second
  command above (or add `undub/` and `IMG_TEX_EU_UNDUB.BIN` alongside your
  existing `IMG_TEX_EU.BIN`). From the title screen, open **Settings → Special
  → Japanese Disc → Search**, leave Settings, and restart. Movies without a
  Japanese replacement keep the European version; credits stay in your chosen
  language.
- **Japanese game text (independent of voices):** Enable **Settings → Special →
  Japanese Text**, leave Settings, and restart. Matching dialogue, documents,
  item descriptions, dates, map labels, and menu captions switch to the PS2
  Japanese originals while port settings and timed subtitles stay in your EU
  language. Players upgrading from `v1.2.1 Beta` keep their existing
  `ux0:data/MikuPan/JapaneseText.bin`; fresh `v2.0.0` installs generate it via
  `VitaDataKit` (or `Data-JP-Text.zip`).

## Xbox costumes

The Xbox version added costumes for Miku. The port can import them from **your own
Xbox copy** of the game; no Xbox file is included in the download, and your PS2
European data is still what the game runs on.

| Xbox disc | Costumes | Kimono light |
| --- | --- | --- |
| **European** (*Project Zero*, recommended) | All 9: China dress, red, blue and floral kimonos, school uniform, and the Xbox versions of Normal and Special 1–3 | Paper lantern |
| **American** (*Fatal Frame*) | 8: no school uniform | PS2 flashlight |

1. **Extract the disc image on your PC** with a tool that reads Xbox images, such
   as [extract-xiso](https://github.com/XboxDev/extract-xiso):
   `extract-xiso -x "game.iso"`. You get a folder with `default.xbe` and `Media`.
2. **Copy two folders to the Vita** (VitaShell, over USB or FTP), about 46 MB in
   all. Create the missing folders so that you end up with:

   ```text
   ux0:data/MikuPan/xbox/Media/3ddata/man/mdl/   (m000_miku.mpx, m000_miku.xpr, ...)
   ux0:data/MikuPan/xbox/Media/3ddata/man/anm/   (m000_miku.anm)
   ```

   Only the files whose names start with `m000_` are used (about 7 MB), so you can
   leave the others out. Copying the whole `Media` folder works too, but takes
   more than 1 GB.
3. **Import them:** in the game, open **Settings → Special → Xbox Costumes** and
   choose **Import**. The line below the list says how many were installed.
4. **Wear one:** pick it in the Story Mode menu, or in **Settings → Special →
   Miku's Costume**. That setting applies from the next chapter or save you load.

You can delete `ux0:data/MikuPan/xbox/Media` afterwards, but keep the rest of the
`xbox` folder: it holds the imported costumes. Battle Mode's own menu lists only the
PS2 costumes; to wear an Xbox one there, use **Miku's Costume**. A save made with an
Xbox costume loads as Normal if that costume is missing.

If the import finds nothing, check that both folders are at the paths above, and
that the files come from the Xbox version rather than the PS2 one.

## Cheats

**Settings → Special → Cheats** holds **One-Shot Ghosts**, **Infinite Health** and
**Infinite Film** (all off again when the game closes), **Miku's Costume** (any
costume without unlocking it, from the next chapter or save you load), and, while
playing the story, **Refill Items** and **Camera Upgrades**. If you save after using
those last two, the change stays in that save.

## Controls

| Vita input | Action |
| --- | --- |
| Left stick or D-pad | Move |
| Circle | Raise or lower the Camera Obscura, cancel in menus |
| Right stick | Aim with the Modern layout |
| Cross | Search, confirm, or take a photo |
| R | Take a photo with the finder raised |
| Triangle | Open the pause menu |
| START | Pause or skip a cutscene |

Use **Settings → Controls** to choose Hold or Toggle for the camera, Classic
left-stick aiming, **D-Pad Film Swap**, or **Recalibrate Gyro** (rest the Vita
flat for a moment).

## What to expect (performance & limitations)

- **Why EU-only (`SLES-50821`)?** Project Zero EU already includes full English
  alongside French, German, Italian, Spanish, and optional Japanese undub/text.
  Because this is a native engine port (not PS2 emulation), it runs at full
  **60 Hz / 30 FPS** (or **60 FPS Experimental**) in 16:9 with none of the
  original PAL 50 Hz drawbacks. There are no plans for an NTSC/US build.
- **30 FPS vs 60 FPS Experimental:** **30 FPS** is the recommended default — it
  runs the game at full speed (60 simulation ticks/s) and holds a locked
  **30.0 FPS** across all chapters, rooms, and Battle Mode stages at native
  `960 × 544`. **60 FPS (Experimental)** runs at ~60 FPS in most exploration
  rooms (including the Entrance Hall, Mirror Room, Finder, and Prologue) and
  dips to ~36–55 FPS during heavy ghost grabs and fullscreen distortion.
  **Uncapped** ties game speed to frame rate in heavy scenes.
- **Lighting & Dynamic Shadows:** All dynamic lighting (flashlight spotlight,
  up to 3 room spotlights, ghost/ambient/point lights, mirror reflections, pond
  haze, flashlight starbursts, and ghost glow/trails) is **enabled at full
  quality by default**. **Dynamic Shadows** default to **Off**; you can turn on
  Miku’s cast shadow (**Player Fast** or **Player Sharp**) in **Settings →
  Display → Dynamic Shadows** while staying at 30 FPS. Projected shadows from
  furniture/room props are disabled on PS Vita to keep performance locked, while
  the original baked PS2 environment shadows remain intact.
- **PC-only filters:** MSAA, HDR, and CRT filters are disabled on Vita.
- **Testing status:** All 5 Story Chapters, all 20 Battle Mode stages, all
  playable Mansion rooms, saves/albums, FMVs, and both title screens have been
  verified on real PS Vita hardware with zero crashes, alongside a hands-on
  level-by-level playtest. As with any full-game port, keeping backup copies of
  `ux0:data/MikuPan/` saves is always good practice.

## Reporting a problem

Include the game version (`v2.1.0`), night, room, language, Japanese audio/text
settings, frame rate mode, 3D resolution, and what happened. Attach
`ux0:data/MikuPan/logs/boot.log` if available (do not share game data or disc
images).

---

## Technical overview

This section documents what has been engineered for the PS Vita port up to
**v2.0.0**, how the `sceGxm` renderer works around the PowerVR SGX543 GPU, our
hardware measurements, and the current technical limitations.

### What we built & fixed

- **Native PS Vita `sceGxm` backend & NEON engine port (`v1.00` → `v1.2.1`):**
  - Replaced desktop OpenGL/SDL rendering with a custom `sceGxm` renderer
    running **71 precompiled `.gxp` shaders** (`60` packaged in the VPK + `11`
    embedded in `eboot.bin` to preserve the strict `102`-file updater contract
    for `v1.1.0`+ clients).
  - Implemented unified 3D/2D LRU VRAM eviction inside the 60 MiB CDRAM budget,
    runtime **3D Resolution** scaling (`960 × 544`, `768 × 448`, `672 × 384`,
    `576 × 320`) with crisp native UI compositing, hardware GPU YUV420p `.pss`
    FMV decoding (`movie_yuv_f`, shrinking the FMV ring from `5.47 MiB` to
    `2.05 MiB` at `59–60 FPS`), half-resolution tile-aligned mirror rendering
    (`480 × 288`, `-2.93 MiB` CDRAM), dedicated 3-spotlight (`spot3du/su`) and
    float32 grading shaders (`postprocess_grade_f`), NEON culling/skinning/matrix
    hotpaths, a multi-threaded monochrome lighting pool (`SgPreRender`), and an
    asynchronous hardware depth-query visibility ring for Camera Obscura ghost
    detection.
  - Added borderless `ad0` LiveArea promotion, optional Japanese undub virtual
    archive + Japanese text pack (`JapaneseText.bin`), PNG album photo export,
    and an HTTPS/SHA-256 native Vita auto-updater with atomic rollback.
- **Upstream MikuPan `v1.0.0+` (`5a11cd66`) port (`v2.0.0`):**
  - Ported flashlight lens flares/starbursts (`DrawStarRay` / `SetRenzFlare`),
    ghost glow/trails/fade-out (`heat_ghost_f` modes 6–7 + dedicated
    `(Cs − Cd) × As` GXM blend mode), `SubContrast3` untextured RGB scaling,
    per-vertex alpha depth focus, cutscene fade fixes (`fod.cpp`), homogeneous
    pond clipping, courtyard rope shadows, enlarged 16:9 corner mini map, and
    the **Original Title Screen** (`TITLE_E_PK2`) with Vita-safe input/BGM
    handling.
  - Caught and fixed an SGX543 hardware shader rounding bug where `SceShaccCg`
    lowered `(int)(mode + 0.5f)` to round-to-nearest-even `VPCK` (`5.5 → 6`),
    splitting ghost modes into embedded `heat_ghost_f` and adding a CI bytecode
    guard against float-to-int `VPCK` instructions.
- **Late-game stability & EU album overhaul (`v2.0.0`):**
  - Fixed `PosInAreaJudge1()` out-of-bounds read on sentinel `0xff` (reproduced
    and verified fixed on Night 4 `R023_IKESU`), `GetRoomArea(0xff)`,
    `GetPointHeight` zone mismatch, `MapCameraCdivideAB` double-offset/infinite
    loop, `DoorCtrlNoClose` loop-variable collision, and `AreaRoomAllLoad`
    uninitialized index.
  - Fixed Night 4 Magatoki raw PS2 pointer crash (`ap_zgost.cpp`), floating
    ghost `0xff` OOB reads (`ap_fgost.cpp`), enemy light counter underflow
    (`ene_ctl.cpp`), `move_ctl.cpp` `EWRK_AUTO` slot-3 bounds & dangling
    `ResetEffects` pointers, `PhotoEventOpenJudge` OOB read, `SetFirstDestination`
    sentinel handling, `InGameInit()` 60 Hz re-entry during opening FMV,
    `movie.cpp` soft-reset decoder/ADPCM cleanup (`AdpcmReturnFromMovie`), and
    `FodSetEffectParam` `fade_mdl[4]` bounds.
  - Fixed multi-slot EU photo album discovery (`BASLES-50821albm0..4`) in
    `MikuPan_GetListFiles()` (wildcard filtering before the 18-entry PS2 cap +
    guaranteed 32-byte `EntryName` NUL-termination), 32-bit 48-byte album header
    reads, and path-validated `sceMcDelete`.
  - Isolated the hardware depth-query selftest key (`0x70`) from flashlight lens
    flare (`kind = 5`), guarded `MikuPan_CaptureEnemyOutScreen` on hidden ticks,
    and restored local shadow-caster transforms after world-space silhouettes.

### Renderer & SGX543 architecture

| Subsystem | Vita v2.0.0 configuration | Rationale |
| --- | --- | --- |
| **GPU / Backend** | `sceGxm`, 71 `.gxp` shaders (`60` VPK + `11` embedded) | Zero runtime shader compilation; preserves 102-file updater VPK inventory |
| **3D / UI Resolution** | Native `960 × 544` (3D scalable down to `576 × 320`) | Crisp native HUD/text with up to `6.4 MiB` CDRAM savings in lower 3D presets |
| **Dynamic Lighting** | Full per-pixel flashlight + up to 3 spotlights + ambient/directional/point/ghost | Core PS2 visual identity preserved; dedicated `spot3du/su` avoids extra passes |
| **Dynamic Shadows** | `Off` default; opt-in Miku silhouette (`128 px` / `256 px` pre-scene pass, `+0.3–0.7 ms`) | Zero mid-frame GXM scene split (`3` scenes/frame) |
| **Room/Prop Shadow Casters** | Disabled (PS2 baked environment shadows intact) | Mid-frame redraw forces `~8.4 MiB` `960 × 544` colour+depth tile store/reload per caster on TBDR SGX543, dropping below `25 FPS` |
| **Mirror Reflection** | Dynamic `480 × 288` tile-aligned target (30 Hz invalidation) | Saves `~2.93 MiB` CDRAM; lifted Night 1 mirror from `17–20 FPS` (`v1.00`) to `30.0 FPS` locked (`59.9 FPS` in 60 Exp) |
| **FMV Playback** | Hardware GPU YUV420p (`movie_yuv_f`, 3× R8 planes) | `2.05 MiB` ring (`-3.42 MiB` vs CPU RGBA8), `59–60 FPS` with EU subtitles |
| **Post-Processing** | No MSAA (`NONE`), no HDR, no CRT; PS2 Native dither | Preserves `960 × 544` fillrate and CDRAM headroom |

### Hardware benchmarks & validation

Measured on retail PS Vita (`444 / 222 / 222 / 166 MHz`, native `960 × 544`,
`vita_shadows=0` unless noted):

| Test suite / Scene | Mode | Measured FPS | CPU `work_avg` | Notes |
| --- | --- | --- | --- | --- |
| **Full 64-scene hardware sweep** (5/5 chapters, 20/20 Battle stages, 26/26 playable rooms) | 30 FPS (default) | **30.0 FPS locked** (`0` dips `< 28 FPS`) | `6.2–13.7 ms` (budget `33.3 ms`) | Peak CDRAM `30.9 / 60.0 MiB`, peak LPDDR `3.2 / 28.0 MiB`, `31/31` `[dq]` selftest PASS, `0` evictions |
| **Manual `v2.0.0` level-by-level playtest** (Prologue, Nights 1–4, Mirror, Pond) | 30 FPS (default) | **28.9–30.0 FPS** | `7.0–15.6 ms` | `30.0 FPS` right against Night 1 mirror & Night 3 pond; `0` crashes / `0` dumps |
| **Prologue, Night 1 Hall, Finder, Mirror (`Z=14924`), Battle 0 start** | 60 FPS Exp | **59.9 FPS locked** | `3.9–11.3 ms` | Native `960 × 544`; holds `59.9 FPS` even with Miku shadow (`Player Sharp`) in Hall |
| **Battle Stage 0 heavy ghost grab** | 60 FPS Exp | **47.7–55.5 FPS** | `13.7–14.2 ms` | Fullscreen distortion grid + shadow receiver scissor clipping |
| **Battle Stage 14 (`R023_IKESU`) heavy combat** | 60 FPS Exp | **~36.6 FPS** | `15.8 ms` | Heaviest multi-light combat room (`4` copies/f, `167` draws/f) |
| **Host CI & Release Gates** | Automated | **52/52 suites PASS** | — | ASan/UBSan host suites, offline updater/rollback (85 cases), GXM `VPCK` shader audit, ELF/VELF/VPK gates |

See [docs/V30-PERFORMANCE.md](https://github.com/Anezium/MikuPan-PSVita/blob/v2.1.0/docs/V30-PERFORMANCE.md)
for full round-by-round profiling history.

### Technical limitations & platform trade-offs

- **EU-only (`PZEROEU01` / `SLES-50821`):** Inactive US (`FFVSUS001` /
  `SLUS-20388`) build paths have been removed to keep texture packs, updater
  validation, and testing focused on one region.
- **No mid-frame room-object shadow casters:** Omitted intentionally for SGX543
  TBDR bandwidth; only Miku’s opt-in pre-scene silhouette shadow and PS2 baked
  environment shadows are rendered.
- **No MSAA / HDR / CRT post-processing:** Disabled on Vita to keep native
  `960 × 544` bandwidth and CDRAM headroom.
- **60 FPS Experimental variance & Uncapped speed coupling:** Heavy combat with
  fullscreen distortion grids drops below 60 FPS in Experimental mode; Uncapped
  mode ties simulation speed to frame rate whenever the GPU cannot sustain 60.
- **Tight static memory budget:** The EU executable uses `~44.9 MiB` of static
  BSS (`~102 KiB` remaining BSS headroom) and operates inside the Vita’s 60 MiB
  CDRAM / 256 MiB user RAM limits.
- **Updater asset & transition policy:** The release VPK must stay named
  `Project-Zero-EU-25th.vpk` with the 102-file inventory (`60` packaged + `11`
  embedded shaders) and a 3-part release tag (`v2.1.0`) so shipped
  `v1.1.0`–`v1.2.1 Beta` clients can auto-update cleanly. The temporary
  embedded `JapaneseText.bin` installer (`01.21`–`01.23`) is retired in `02.00`;
  existing files on `ux0:` are preserved and fresh installs use `VitaDataKit`.

### Source, rebuild & credits

[Download the matching source (`Project-Zero-EU-v2.1.0-Source.zip`)](https://github.com/Anezium/MikuPan-PSVita/releases/download/v2.1.0/Project-Zero-EU-v2.1.0-Source.zip)
or [browse the release tag (`v2.1.0`)](https://github.com/Anezium/MikuPan-PSVita/tree/v2.1.0).
The archive contains the Vita and engine sources, [REBUILD.md](https://github.com/Anezium/MikuPan-PSVita/blob/v2.1.0/REBUILD.md),
[CHANGELOG.md](https://github.com/Anezium/MikuPan-PSVita/blob/v2.1.0/CHANGELOG.md),
and the hardware profiling notes in [docs/V30-PERFORMANCE.md](https://github.com/Anezium/MikuPan-PSVita/blob/v2.1.0/docs/V30-PERFORMANCE.md).

Thanks to **Mikompilation** for [Himuro](https://github.com/Mikompilation/Himuro),
the matching PS2 decompilation, and [MikuPan](https://github.com/Mikompilation/MikuPan),
the native engine that made this port possible. [PS Vita port by Anezium](https://github.com/Anezium/MikuPan-PSVita).

[GNU AGPL-3.0](https://github.com/Anezium/MikuPan-PSVita/blob/main/LICENSE) ·
[Attribution notice](https://github.com/Anezium/MikuPan-PSVita/blob/main/NOTICE).
When distributing the VPK, provide the corresponding source, including the
matching engine and build scripts. Game data comes from your own discs.
