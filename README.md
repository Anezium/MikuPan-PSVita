<p align="center">
  <img src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/livearea-banner.png" alt="Project Zero (Fatal Frame) — PlayStation Vita" width="760" />
</p>

<h1 align="center">Project Zero (Fatal Frame) — PlayStation Vita Port</h1>

<p align="center">
  <a href="https://github.com/Anezium/MikuPan-PSVita/releases/tag/v2.5.0"><img src="https://img.shields.io/badge/Release-v2.5.0%20%28EU%29-1f6feb?style=for-the-badge" alt="Release — v2.5.0 (EU)" /></a>
  <img src="https://img.shields.io/badge/Resolution-960%C3%97544%20Native-0969da?style=for-the-badge" alt="Resolution — 960×544 Native" />
  <img src="https://img.shields.io/badge/Target-30%20FPS%20%2F%2060%20FPS%20Exp-2ea043?style=for-the-badge" alt="Target — 30 FPS / 60 FPS Exp" />
  <br />
  <img src="https://img.shields.io/badge/Renderer-Native%20SCE%20GXM-8957e5?style=for-the-badge" alt="Renderer — Native SCE GXM" />
  <img src="https://img.shields.io/badge/Languages-EN%20%C2%B7%20FR%20%C2%B7%20DE%20%C2%B7%20IT%20%C2%B7%20ES%20%C2%B7%20JP%20%C2%B7%20%E7%AE%80%E4%B8%AD-b07a14?style=for-the-badge" alt="Languages — EN · FR · DE · IT · ES · JP · 简中" />
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-AGPLv3-blue?style=for-the-badge" alt="License — AGPLv3" /></a>
</p>

<p align="center">
  <a href="https://ko-fi.com/anezium" target="_blank"><img src="https://img.shields.io/badge/Support%20on-Ko--fi-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white" alt="Support on Ko-fi" /></a>
  <a href="https://github.com/sponsors/Anezium" target="_blank"><img src="https://img.shields.io/badge/Sponsor-GitHub%20Sponsors-ea4aaa?style=for-the-badge&logo=githubsponsors&logoColor=white" alt="Sponsor on GitHub" /></a>
</p>

Explore Himuro Mansion with the Camera Obscura on **PlayStation Vita**. This unofficial native port of **Project Zero (Fatal Frame)** (`PZEROEU01`) by [Anezium](https://github.com/Anezium) runs at native **960 × 544** and builds directly on [MikuPan](https://github.com/Mikompilation/MikuPan) and [Himuro](https://github.com/Mikompilation/Himuro) by the Mikompilation team.

<p align="center">
  <a href="https://github.com/Anezium/MikuPan-PSVita/releases/tag/v2.5.0">Download v2.5.0</a> ·
  <a href="#install--update">Install</a> ·
  <a href="#languages--optional-packs">Languages</a> ·
  <a href="#xbox-costumes">Xbox Costumes</a> ·
  <a href="#controls">Controls</a> ·
  <a href="CHANGELOG.md">Changelog</a> ·
  <a href="#technical--developer-reference">Technical Notes</a>
</p>

---

## Screenshots (Real PS Vita Hardware · 960×544 Native GXM)

| | |
| :---: | :---: |
| ![Camera Obscura viewfinder on PS Vita](https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/camera-obscura.png)<br>*Camera Obscura — Viewfinder & Ghost Capture* | ![Miku with flashlight between armor suits](https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/armor.png)<br>*Himuro Mansion — Dynamic Flashlight Lighting* |
| ![Entrance Hall in Himuro Mansion](https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/himuro.png)<br>*Entrance Hall — Native 960×544 GXM* | ![Fatal Frame final shot](https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/final-shot.png)<br>*Mission 01 — Fatal Frame Shot* |

*[View all screenshots on the `media` branch](https://github.com/Anezium/MikuPan-PSVita/tree/media/screenshots).*

---

## Highlights

- **Native 960 × 544 & full speed:** Locked **30 FPS** across the whole game (including real-time cutscenes and mirrors), plus an optional **60 FPS (Experimental)** mode and on-the-fly **3D Resolution** scaling.
- **Languages:** English, French, German, Italian, and Spanish built in — plus optional **Simplified Chinese** (menus, in-game text and timed subtitles) and **Japanese voices, movies, and text**.
- **Extras:** Import Miku's **Xbox costumes** (Story + Battle Mode), optional **Cheats**, gyro viewfinder aiming, adjustable PS2 film grain, original title screen, PNG album photo export, and an **in-game auto-updater**.

### What’s new in v2.5.0

- **60 FPS (Experimental)** reached 59.54 FPS in the hall and 59.94 FPS in the viewfinder during development tests on PS Vita at native 960 × 544. Frame rate varies by scene, especially near mirrors and during ghost appearances.
- The game uses 1.20 MiB less static memory, checks graphics resources at startup and verifies file sizes when reopening files after sleep.

See [CHANGELOG.md](CHANGELOG.md) for earlier releases (`v2.4.1`, `v2.4.0`, `v2.3.0`, `v2.2.0`, `v2.1.0`, `v2.0.0`, etc.).

---

## Install & Update

You need your own **European PS2 copy** of *Project Zero* (`SLES-50821`). Plan for **2.1 GB** compact / **5 GB** uncompressed free on your Vita (**3.2 GB** compact / **7 GB** uncompressed with the optional Japanese audio/video pack).

### Updating from v1.1.0–v2.4.1

Back up `ux0:data/MikuPan/` if you want to be safe, then just accept the update from the title screen with the **built-in auto-updater** (or install the new VPK over your existing bubble with VitaShell). Your saves, photo albums, settings, Xbox costumes, `JapaneseText.bin`, and `ChineseText.bin` stay intact. Existing compact and uncompressed data work without conversion or recooking.

*(Still on `v1.00 Beta`? Install the new VPK once over your existing bubble with VitaShell.)*

### Fresh install

1. Download [Project-Zero-EU-25th.vpk](https://github.com/Anezium/MikuPan-PSVita/releases/download/v2.5.0/Project-Zero-EU-25th.vpk) for your Vita and [VitaDataKit-EU-v2.5.0.zip](https://github.com/Anezium/MikuPan-PSVita/releases/download/v2.5.0/VitaDataKit-EU-v2.5.0.zip) for your PC ([English / French guide](https://github.com/Anezium/MikuPan-PSVita/releases/download/v2.5.0/INSTALL.md)).
2. Extract `VitaDataKit` (requires Python 3.10+; on macOS/Linux use `python3` instead of `py -3`, with CMake 3.20+ and a C++17 compiler).
3. Open a terminal inside `VitaDataKit` and run **one** of these commands with your uncompressed ISO (or extracted disc folder). Add `--compact` for the lossless compact layout (~2.03 GB EU / ~3.11 GB EU + JP):

   **Standard EU game**
   ```sh
   py -3 prepare_data.py "Project Zero (Europe).iso" --out MikuPan
   ```

   **EU game + Japanese voices, movies & text** *(also needs Zero Japan `SLPS-25074`)*
   ```sh
   py -3 prepare_data.py "Project Zero (Europe).iso" --japanese "Zero (Japan).iso" --out MikuPan
   ```

4. Copy the generated `MikuPan` folder into **`ux0:data/`** so that `ux0:data/MikuPan/IMG_HD.BIN` exists (watch out for a double `MikuPan/MikuPan` folder).
5. Install `Project-Zero-EU-25th.vpk` with VitaShell and launch **Project Zero**. Press **START** during the Wanadoo/Tecmo logos to skip them.

---

## Languages & Optional Packs

- **Simplified Chinese:** Open **Settings → Special → Simplified Chinese** (port menus switch immediately), leave Settings, and restart for in-game text (`ChineseText.bin`, based on **零zero[简][汉化测试版][非高汉化团]**). After restart, timed subtitles also switch to Chinese with either voice track. If the pack or its fonts cannot load, subtitles follow the selected European language. Existing `ChineseText.bin` files are preserved across updates; fresh installs build it via `VitaDataKit` (`--chinese` or `make_chinese_text.py`).
- **Japanese voices & movies (Undub):** Build with `--japanese` above, then open **Settings → Special → Japanese Disc → Search**, leave Settings, and restart.
- **Japanese game text:** Enable **Settings → Special → Japanese Text**, leave Settings, and restart. Existing `JapaneseText.bin` files are preserved across updates; fresh installs get it via `VitaDataKit`.

### Xbox costumes

You can import Miku's extra costumes from **your own Xbox copy** (no Xbox files are included in the download):

| Xbox disc | Costumes | Kimono light |
| --- | --- | --- |
| **European** (*Project Zero*, recommended) | All 9 (China dress, 3 kimonos, school uniform, Xbox Normal & Special 1–3) | Paper lantern |
| **American** (*Fatal Frame*) | 8 (no school uniform) | PS2 flashlight |

1. Extract your Xbox ISO with [extract-xiso](https://github.com/XboxDev/extract-xiso): `extract-xiso -x "game.iso"`.
2. Copy the `m000_*` files (~7 MB, or both full folders ~46 MB) to your Vita:
   ```text
   ux0:data/MikuPan/xbox/Media/3ddata/man/mdl/
   ux0:data/MikuPan/xbox/Media/3ddata/man/anm/
   ```
3. Open **Settings → Special → Xbox Costumes → Import**.
4. Pick your costume in Story Mode, Battle Mode, or **Settings → Special → Miku's Costume**. You can delete `ux0:data/MikuPan/xbox/Media` afterward, keeping the rest of the `xbox` folder.

### Cheats

Found under **Settings → Special → Cheats**: **One-Shot Ghosts**, **Infinite Health**, and **Infinite Film** (reset when you exit the game), **Miku's Costume** (wear any costume without unlocking it), plus **Refill Items** and **Camera Upgrades** during Story Mode.

---

## Controls

| Button | Action |
| --- | --- |
| Left Stick / D-Pad | Move |
| Right Stick | Aim (Modern layout) |
| Circle | Raise / lower Camera Obscura · Cancel |
| Cross | Search · Confirm · Take photo |
| R | Take photo (while viewfinder is up) |
| Triangle | Pause menu |
| START | Pause · Skip cutscene |

Camera Hold/Toggle, Classic aiming, **D-Pad Film Swap**, and **Recalibrate Gyro** are under **Settings → Controls**.

---

## Good to know

- **Why EU-only (`SLES-50821`)?** The EU disc already includes English alongside French, German, Italian, and Spanish. Because this is a native port (not emulation), it runs at full 60 Hz speed in 16:9 with none of the PS2 PAL 50 Hz limitations.
- **30 FPS vs 60 FPS Experimental:** **30 FPS** is the default and stays locked at 30.0 FPS everywhere at native `960 × 544`. **60 FPS (Experimental)** runs near 60 FPS in most exploration rooms and dips to ~36–55 FPS in heavy distortion fights.
- **Dynamic Shadows:** Full dynamic lighting (flashlight, room spotlights, mirrors, ghosts) is on by default. Miku's cast shadow (**Settings → Display → Dynamic Shadows**) is opt-in; PC-only filters (MSAA, HDR, CRT) are disabled.
- **Bug reports:** Include your title-screen version, chapter/room, language & frame-rate settings, and `ux0:data/MikuPan/logs/boot.log` (never upload game data or ISOs).

---

## Credits & License

- **Mikompilation** & **wagrenier** — [Himuro](https://github.com/Mikompilation/Himuro) (matching PS2 decompilation) and [MikuPan](https://github.com/Mikompilation/MikuPan) (native engine)
- **非高汉化团** — **零zero[简][汉化测试版][非高汉化团]** PS2 Simplified Chinese fan translation (`ChineseText.bin` text and 20×20 Hanzi font, plus transcribed cutscene subtitles)
- **kasumi-ko** — [MikuPan-SimplifiedChinese](https://github.com/kasumi-ko/MikuPan-SimplifiedChinese) (AGPL-3.0 Simplified Chinese UI base and voice subtitles from `voice_captions_zh_hans.inc`)
- **LXGW WenKai** — subsetted CJK UI font (SIL OFL 1.1)
- **Anezium** — [PS Vita port](https://github.com/Anezium/MikuPan-PSVita)

Licensed under [GNU AGPL-3.0](https://github.com/Anezium/MikuPan-PSVita/blob/main/LICENSE) ([Attribution notice](https://github.com/Anezium/MikuPan-PSVita/blob/main/NOTICE)). Matching source for `v2.5.0`: [Project-Zero-EU-v2.5.0-Source.zip](https://github.com/Anezium/MikuPan-PSVita/releases/download/v2.5.0/Project-Zero-EU-v2.5.0-Source.zip) · [Rebuild guide](REBUILD.md). Game data must come from your own discs.

---

## Technical & Developer Reference

*Everything below is for contributors, builders, and automated agents working on the codebase.*

<details>
<summary><strong>Architecture, hard invariants &amp; agent reference</strong></summary>

### Platform constraints & release invariants
- **Single target:** EU only (`PZEROEU01` / `SLES-50821` / `MikuPanEU`). US build paths (`FFVSUS001` / `SLUS-20388`) are intentionally removed on Vita; `vita/CMakeLists.txt` rejects non-EU configs.
- **Memory budgets:** 60 MiB CDRAM (unified 3D/2D LRU eviction), 256 MiB user RAM, `.bss` cap `<= 44.5 MiB` (currently `43.24 MiB`, `45,344,448 B`), `ELF RX` target `<= 10.0 MiB` (`9.20 MiB`), `VELF RX->RW` post-import headroom `>= 128 KiB` (`MIKUPAN_RW_PIN=0x819C0000`, `554.6 KiB`).
- **102-file VPK OTA contract (`v1.1.0`+ compatibility):** Release VPK must stay named `Project-Zero-EU-25th.vpk` with a 3-part tag (`v2.5.0`) and exact 102-entry inventory checked by `tools/audit_vita_release.py`:
  - `80` `.gxp` shaders (`60` packaged + `20` embedded in `eboot.bin`).
  - `resources/lang/zh-Hans.po` and `resources/fonts/LXGWWenKai-Medium-Subset.ttf` are zlib-9 embedded in `eboot.bin` (`vita/platform/vita_embedded_chinese.cpp`, `MIKUPAN_VITA_EMBEDDED_CHINESE_UI=1`) rather than added to the VPK zip; full SIL OFL 1.1 text lives in `resources/fonts/FONT-SOURCES.txt`.
- **Transition text installers (out-of-tree only, never in Git):**
  - `JapaneseText.bin` (`MIKUPAN_VITA_JP_SEED`, `01.21`–`01.23`): retired (`>= 01.24` refused by CMake).
  - `ChineseText.bin` (`MIKUPAN_VITA_CN_SEED`, `02.30` only): retired (`>= 02.31` refused by CMake; `02.50` ships with zero embedded `ChineseText.bin`).
- **SGX543 `SceShaccCg` guard:** CI checks compiled `.gxp` bytecode against float-to-int `VPCK` round-to-nearest-even misdispatch (`5.5 -> 6`).

### Renderer & SGX543 configuration

| Subsystem | Configuration | Rationale |
| --- | --- | --- |
| **GPU / Backend** | `sceGxm`, `80` `.gxp` shaders (`60` packaged + `20` embedded in `eboot.bin`) | Zero runtime shader compilation; preserves 102-file OTA inventory |
| **3D / UI Resolution** | Native `960 × 544` UI; runtime 3D presets (`960×544` down to `576×320`) | Crisp native HUD/text; up to `6.4 MiB` CDRAM saved in lower 3D presets |
| **Dynamic Lighting** | Full per-pixel flashlight + up to 3 room spotlights + ambient/directional/point/ghost | Dedicated `spot3du/su` avoids extra passes; independent dirty flags (`lights`/`spots`/`alpha`) |
| **Dynamic Shadows** | `Off` default; opt-in Miku silhouette (`128 px` / `256 px` pre-scene pass, `+0.3–0.7 ms`) | Zero mid-frame GXM scene split (`3` scenes/frame) |
| **Room/Prop Shadow Casters** | Disabled (PS2 baked environment shadows intact) | Mid-frame redraw forces `~8.4 MiB` tile store/reload per caster on TBDR SGX543 (`< 25 FPS`) |
| **Mirror Reflection** | Half-res `480 × 288` tile-aligned target (30 Hz invalidation) | Saves `~2.93 MiB` CDRAM; lifted Night 1 mirror from `17–20 FPS` to `30.0` / `59.9 FPS` |
| **FMV Playback** | Hardware GPU YUV420p (`movie_yuv_f`, 3× R8 planes) | `2.05 MiB` ring (`-3.42 MiB` vs RGBA8), `59–60 FPS` with EU subtitles |
| **Cutscene Pacing** | `ev_wrk.movie_on == 4` eligible in `MikuPan_FullSpeedEligible()`, pacing key `0x100` | Runs 60 ticks/s (`2.00 ticks/f` at 30 FPS), backoff disabled during voiced cutscenes, `FOD_EFF_CROSS_FADE` capture predicted before tick 1 |
| **Post-Processing** | No MSAA/HDR/CRT; PS2 Native dither; 3-layer combined grain texture | Preserves `960 × 544` fillrate and CDRAM headroom |

### Key entrypoints for builders & agents
- **Build & release:** [REBUILD.md](REBUILD.md) · `tools/build-vita-release.sh` · `tools/check_vita_image.py` · `tools/audit_vita_release.py` · `tools/test_vita_release_folder.py`
- **Updater & OTA tests:** [docs/VITA-UPDATER.md](docs/VITA-UPDATER.md) · `tools/test_vita_updater.py --sanitize [--upgrade old.vpk new.vpk]`
- **CI matrix:** [.github/workflows/vita-ci.yml](.github/workflows/vita-ci.yml) (all host ASan/UBSan suites incl. `test_vita_cutscene.py`, `test_chinese_text.py`, `test_chinese_subtitles.py`, `test_vita_chinese_seed.py`, `test_vita_japanese_seed.py`, plus full VitaSDK EU build)
- **Profiling log:** [docs/V30-PERFORMANCE.md](docs/V30-PERFORMANCE.md)

</details>

<details>
<summary><strong>Retail PS Vita hardware benchmarks &amp; validation</strong></summary>

Measured on retail PS Vita (`444 / 222 / 222 / 166 MHz`, `0` crashes / `0` new `psp2core-*` dumps):

| Test suite / Scene | Mode | Result / FPS | CPU p50 / work_avg | GPU p50 (ms) | Notes |
| --- | --- | --- | --- | --- | --- |
| **Real-time 3D cutscenes (`v2.3.0`, scenes `0020`/`0022`)** | 30 FPS (default) | **30.0 FPS locked** (`2.00 ticks/f`) | `10.7–12.0 ms` (`work_avg`) | — | `4.317 s` measured subtitle duration vs `4.333 s` theoretical (`1.00×` speed), `fs_backoff=0`, `0` crashes |
| **Full 64-scene sweep (`v2.0.0` baseline)** | 30 FPS (default) | **30.0 FPS locked** (`0` dips `< 28 FPS`) | `6.2–13.7 ms` (`work_avg`) | — | 5/5 chapters, 20/20 Battle stages, 26/26 rooms, `0` evictions |
| **Battle Stage 0 (`960 × 544`, `v2.1 → v2.2`)** | 60 FPS Exp | `36.86` → **41.46 FPS** (`+4.60`) | `18.83 → 18.73 ms` | `53.26` → **43.20** (`−10.06 ms`) | GPU p95 `86.87 → 60.01 ms`; single-read `heat_pair_f` + 8-rect partial copies |
| **Battle Stage 0 (`768 × 448` start / grab)** | 60 FPS Exp | `50.69` → **54.73** / `48.60` → **55.14 FPS** | `18.14 → 17.08 ms` | `27.23` → **16.70** / `37.38` → **28.04** | Up to `+6.54 FPS` (`+13.5 %`) during heavy distortion grabs |
| **Battle Stage 14 `R023_IKESU` (`960 × 544` / `768 × 448`)** | 60 FPS Exp | `41.52` → **43.64** / `50.18` → **55.85 FPS** | `19.61` → **14.81 ms** (`−4.80 ms`) | `41.23 → 43.51` / `15.55 → 15.41` | Water/FX `fx_ig2` cut by `49 %` (`6.86 → 3.50 ms`) |
| **Night 3 Pond `R022_NAKASU` (`960 × 544`)** | 60 FPS Exp | **59.94 FPS locked** | `11.87` → **9.87 ms** (`−2.00 ms`) | `14.86 → 14.96` | `fx_ig2` `3.97 → 2.22 ms` (`−44 %`), pixel-parity confirmed |
| **Entrance Hall (`960 × 544`)** | 30 / 60 Exp | **29.97 locked** / `57.09` → **57.25 FPS** | `9.24 → 8.97` / `8.46 → 8.42 ms` | `17.74 → 17.77` / `34.98 → 34.87` | Screen Noise modes `0 / 1 / 2` verified visually on device |
| **Host CI & Release Gates (`v2.3.0`)** | Automated | **All suites PASS** | — | — | ASan/UBSan suites, offline `v2.2.0 → v2.3.0` updater/rollback (`85` cases), `ChineseText.bin` first-launch hardware auto-install verified |

</details>

<details>
<summary><strong>Detailed engineering history (v1.00 → v2.5.0)</strong></summary>

- **`v2.5.0`** reduces rendering work in 60 FPS mode and static memory use, checks GXM startup resources and validates file sizes after sleep.
- **`v2.4.1`:** Embedded category 53 subtitles in Feigao encoding with per-line centering and the original EU and Japanese timing tables. The pack format and the 102-file VPK inventory stay unchanged.

- **`v2.4.0`:** Optional lossless compact game data (`MPBDZSTD` 64 KiB Zstd chunks with lazy index/decoder init, `MPTX v5` P8+Zstd textures & base-referenced JP overlay `209 MB → 0.89 MB`, `MOVIES.MPV` + `undub/MOVIES.MPV` lossless shared PSS stream container, 60 Hz PAL fallback, full `VitaDataKit` `--compact` / `compact.py` integration) shrinking EU to `2.03 GB` and EU+JP to `3.11 GB` with 100 % `v2.3.0` backward compatibility; retired temporary `02.30` embedded `ChineseText.bin` installer.

- **`v2.3.0`:** Fixed real-time cutscene slow motion (`MikuPan_FullSpeedEligible()` for `ev_wrk.movie_on == 4`, isolated `0x100` pacing key, disabled 30 FPS backoff during voiced cutscenes, `FOD_EFF_CROSS_FADE` capture prediction, hidden-tick cloth/MIME mirror preservation, duplicate EU `SceneIsEnd()` cleanup). Added full Simplified Chinese engine (`PZCNTX01`, Feigao 20×20 Hanzi `0xF0..0xF4`, `PutChineseChoiceMessageYW` cursor alignment across pause/item/camera/album/save-point menus), embedded zlib-9 `zh-Hans.po` + `LXGWWenKai-Medium-Subset.ttf` in `eboot.bin`, and one-time `02.30` atomic `ChineseText.bin` installer (`MIKUPAN_RW_PIN=0x819C0000`).
- **`v2.2.0`:** Shared synchronous framebuffer scratch (`−560 KiB .bss`) + 2-way LRU preset cache (`−4 KiB`), single-read zero-uniform `heat_pair_f.gxp` (6 instructions), 8-rect batched partial copies, color snapshot reuse across depth-only clears, depthless resumed passes, independent baked-light dirty flags, NEON ghost-fire/water hotpaths (`R022_NAKASU`/`R023_IKESU`), Battle Mode Xbox costume menu, Screen Noise modes, multi-page `{PAGE}` Text Override, and first-person door/comment continuity.
- **`v2.1.0`:** Xbox costume importer (MikuPan `4178fa1c` on SDL thread with behind-load texture upload/release), Cheats menu, 3-layer combined PS2 film grain, and full-frame photo negative review fix.
- **`v2.0.0`:** Upstream MikuPan `v1.0.0+` (`5a11cd66`) visual/gameplay parity (flashlight starbursts, ghost glow/trails via embedded `heat_ghost_f` + `VPCK` CI guard, depth focus, `SubContrast3`, cutscene fades, pond clipping, courtyard rope shadows, 16:9 mini map, Original Title Screen), Nights 2–4 OOB/memory crash audit (`PosInAreaJudge1`, `GetRoomArea`, `GetPointHeight`, `MapCameraCdivideAB`, `DoorCtrlNoClose`, `ap_zgost`, `ap_fgost`, `ene_ctl`, `move_ctl`, `movie.cpp` soft-reset), multi-slot EU Photo Album (`BASLES-50821albm0..4`, 48-byte headers, `sceMcDelete`), and EU-only cleanup.
- **`v1.00` → `v1.2.1`:** Custom `sceGxm` backend (71 `.gxp` shaders), unified 3D/2D LRU VRAM eviction, runtime 3D resolution scaling, GPU YUV420p `.pss` FMV decoding, half-res mirrors, NEON culling/skinning/matrix hotpaths, `SgPreRender` monochrome pool, async depth-query visibility ring, borderless `ad0` LiveArea, Japanese undub + `JapaneseText.bin`, PNG photo export, and HTTPS/SHA-256 OTA updater with atomic rollback.

</details>
