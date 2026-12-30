# Changelog

All notable changes to **Project Zero (Fatal Frame) for PS Vita** (`PZEROEU01`) are documented here.

## v2.2.0 (`APP_VER 02.20`)

### Player highlights

- **Faster 60 FPS Experimental combat and water rooms.** Verified on retail PS Vita hardware against `v2.1.0` (`0` crashes, `0` new dumps): Battle Stage 0 rises from `36.9` to `41.5 FPS` at native `960 × 544` (`−10.1 ms` GPU p50) and from `48.6` to `55.1 FPS` during heavy grabs at `768 × 448`; Battle Stage 14 (`R023_IKESU`) rises from `41.5` to `43.6 FPS` at `960 × 544` (`−4.8 ms` CPU p50, `−49 %` water/FX time) and `50.2` to `55.9 FPS` at `768 × 448`; Night 3 Pond (`R022_NAKASU`) holds `59.9 FPS` with `−2.0 ms` CPU p50 (`−44 %` water/FX time).
- **Xbox costumes in Battle Mode.** Imported Xbox costumes now appear directly in Battle Mode’s costume menu alongside the PS2 costumes, with localized labels (and `Xbox 1`–`Xbox 9` fallback when a label exceeds the menu brackets).
- **Screen Noise.** In **Settings → Display → Screen Noise**, choose **Render Resolution** (the Vita default, with the fine grain from v2.1.0), **Original (PS2)** for coarser grain, or **Off**. The setting is available in English, French, German, Italian, and Spanish.
- **Multi-page documents.** Text Override now preserves every page when extracting and loading `game_text.po`. The `{PAGE}` marker separates pages within a single entry. Previously, extraction stopped after the first page.
- **First-person camera.** The view follows Miku smoothly through doors and stays in first person while she comments on items.

### Technical details

- **Static memory.** Synchronous framebuffer operations now share one scratch buffer, saving 560 KiB of RAM. A two-way set-associative preset cache with LRU eviction saves another 4 KiB. Together these changes bring `.bss` from 44.995 MiB to about 44.44 MiB, leaving roughly 568 KiB below the 45 MiB Vita limit.
- **Ghost & water effects.** `SampleEnemyFire` and `FilterGhostLight` now use ARM NEON for ghost fire sampling and light filtering. Canal, pond, firefly, and water-haze effects (`R022_NAKASU` and `R023_IKESU`) skip redundant rendering on hidden ticks while keeping simulation and RNG bit-exact, skip unused PS2 GS packets on Vita, replace integer divisions with constant divisors, and use NEON for water lighting and projection.
- **GXM & shaders.** The renderer emits radial-grid UVs as it builds vertices, reuses an immutable index buffer for the 32 × 24 grid, replaces `heat_pair_f.gxp` with a single-read zero-uniform shader (6 instructions, 1 texture lookup), batches up to 8 padded 32 × 32 dirty regions in one partial-copy scene, reuses unchanged color snapshots across deferred depth-only clears, uses depthless resumed scenes with an independent retry cooldown for color-only passes, and skips redundant viewport/clip restoration after a successful `DrawClearQuad`.
- **Lighting.** Separate dirty flags track changes to the `lights`, `spots`, and `alpha` sections of baked lighting. Static room geometry reuses the room's spotlight plane calculations.

### Upgrade notes

- **Text Override users.** To edit later pages, back up your v2.1 `game_text.po`, re-extract it with v2.2.0, then merge your edits into the new file. Keep the `{PAGE}` markers between pages.
- **Updater compatibility.** The EU package keeps the name `Project-Zero-EU-25th.vpk`, title ID `PZEROEU01`, and 102-file inventory. Of the 71 shaders, 60 ship as files and 11 are embedded in `eboot.bin`.

## v2.1.0 (`APP_VER 02.10`)

### Player highlights

- **Xbox costumes:** Import nine of Miku's costumes from your own European Xbox copy with **Settings → Special → Xbox Costumes**: three kimonos with a paper lantern, the China dress, the Japanese school uniform, and the Xbox versions of the normal and special outfits. The README has a step-by-step guide. No Xbox files are included.
- **Cheats (`Settings → Special`):** One-Shot Ghosts, Infinite Health, and Infinite Film (off again at each start), Miku's Costume without unlocking it, and Refill Items and Camera Upgrades for the story being played, after a confirmation.
- **Film grain:** Fine, moving grain made of three fading layers like on the PS2, in place of large, frozen blocks.
- **Photo effect:** The negative image shown when taking a photo fills the screen, no longer squeezed between two bands.

### Technical details

- **Grain:** The three cross-fading PS2 noise layers are combined into one texture, so the GPU cost stays the same, with grains one whole scene pixel wide.
- **Photo review:** The negative covers the whole scene and no longer samples a wide capture through the 4:3 content rectangle. The fade-out starts from the actual review frame.
- **Xbox costumes:** Port of MikuPan `4178fa1c` by wagrenier. The import runs on an SDL thread, because `std::thread` cannot start in the Vita build. Costume textures are uploaded behind the loading screen, and their memory is given back.

### Upgrade notes

- **Updating from `v1.1.0` or later:** Update from the title screen with the in-game updater. Saves, albums, settings, and `JapaneseText.bin` are kept.
- **Updating from `v1.00 Beta`:** Install `Project-Zero-EU-25th.vpk` once over your existing `PZEROEU01` bubble with VitaShell.
- **Going back to `v2.0.0`:** First save with one of the PS2 costumes. `v2.0.0` cannot load a save made with an Xbox costume.

## v2.0.0 (`APP_VER 02.00`)

### Player highlights

- **Full MikuPan `v1.0.0+` (`5a11cd66`) visual & gameplay parity:** Flashlight starbursts and halos, ghost glow/trails/fade-out effects, depth focus, cutscene fade fixes, pond clipping, courtyard rope shadows, enlarged 16:9 corner mini map, and the **Original Title Screen** option (**Settings → Game → Interface → Original Title Screen**).
- **Late-game stability & EU Photo Album overhaul:** Fixes critical Nights 2–4 crashes and memory corruption across rooms, ghosts, doors, and FMV soft-resets, and restores multi-slot EU photo album loading and saving even when exported PNG photos exist in `ux0:data/MikuPan/`.
- **Hardware-verified 30 FPS native performance:** Verified locked **30.0 FPS** at native `960 × 544` across all 5 Story Chapters, all 20 Battle Mode stages, and all 26 playable Mansion rooms (`0` crashes / `0` VRAM evictions) plus hands-on level-by-level playtesting.

### Technical details

- **GXM shaders & rendering (`71` shaders = `60` packaged + `11` embedded):**
  - Ported `DrawStarRay` / `SetRenzFlare`, ghost field modes 6–7 split into embedded `heat_ghost_f` with dedicated `(Cs − Cd) × As` GXM blend mode, `SubContrast3` untextured RGB scaling, and per-vertex alpha depth focus.
  - Fixed SGX543 `SceShaccCg` float-to-int `VPCK` round-to-nearest-even misdispatch (`5.5 → 6`) on mode-5 `SubBlur` UVs and added an automated CI GXP bytecode guard.
  - Isolated hardware depth-query selftest (`MIKUPAN_POINT_DEPTH_KEY_SELFTEST = 0x70`) from flashlight lens flare (`kind = 5`), guarded `MikuPan_CaptureEnemyOutScreen` on hidden ticks with physical scene allocation and alpha-independent Pass 1, and restored local caster transforms after world-space shadow silhouettes.
- **Original Title Screen (Vita hardening):** Removed the headless ImGui Triangle exit trap on PS Vita, fixed EU Settings-return cooldown, and fixed title BGM mode restoration (`next_mode`).
- **Late-game engine, FMV & audio stability (Nights 2–4):**
  - Fixed `PosInAreaJudge1()` OOB read on sentinel `0xff` (verified crash fix on Night 4 `R023_IKESU`), `GetRoomArea(0xff)`, `GetPointHeight` room-index/height-zone mismatch, `MapCameraCdivideAB` pointer offset/infinite loop, `DoorCtrlNoClose` loop-variable collision, and `AreaRoomAllLoad` uninitialized index.
  - Fixed Night 4 Magatoki raw PS2 pointer crash (`ap_zgost.cpp`), floating ghost `0xff` OOB reads (`ap_fgost.cpp`), enemy light counter underflow (`ene_ctl.cpp`), `move_ctl.cpp` `EWRK_AUTO` slot-3 bounds & dangling `ResetEffects` pointers, `PhotoEventOpenJudge` OOB read, and `SetFirstDestination` sentinel handling.
  - Fixed `InGameInit()` 60 Hz re-entry during opening FMV, `movie.cpp` decoder/ADPCM cleanup on soft-reset (`AdpcmReturnFromMovie`), `VideoDecoder::close()` pointer nulling, `FodSetEffectParam` `fade_mdl[4]` bounds, and `PL_SAVE_E_PK2` localized loading.
- **EU Photo Album & Memory Card:**
  - Restored multi-slot EU album discovery (`BASLES-50821albm0..4`) in `MikuPan_GetListFiles()` with wildcard filtering before the 18-entry PS2 cap, deterministic ordering, and guaranteed 32-byte `EntryName` NUL-termination.
  - Fixed 32-bit PS Vita album header short-read (`44` → `48` bytes) and implemented path-validated `sceMcDelete` for corrupt slot repair.
- **EU-only cleanup & CI/release hardening:**
  - Removed inactive US (`FFVSUS001` / `SLUS-20388`) Vita build paths, localized EU-only data-error prompts (`fr/de/es/it.po`), retired the temporary `01.21–01.23` embedded `JapaneseText.bin` installer (preserving existing `ux0:data/MikuPan/JapaneseText.bin`), updated release kit/source archive names (`VitaDataKit-EU-v2.0.0.zip`, `Project-Zero-EU-v2.0.0-Source.zip`), and expanded CI to all 52 Vita host suites under ASan/UBSan + Release EU build gates.

### Upgrade notes

- **Updating from `v1.1.0`, `v1.1.1`, `v1.2.0`, or `v1.2.1 Beta`:** Update directly from the title screen via the native PlayStation auto-updater (published under tag **`v2.0.0`**, `APP_VER 02.00`, keeping the exact `Project-Zero-EU-25th.vpk` 102-file updater contract). Existing saves, albums, settings, and `ux0:data/MikuPan/JapaneseText.bin` are preserved untouched.
- **Fresh `v2.0.0` installs (optional Japanese text):** The temporary embedded `JapaneseText.bin` seed ended after `01.23`; new installations get `JapaneseText.bin` from `VitaDataKit-EU-v2.0.0.zip` (or `Data-JP-Text.zip`).
- **Updating from `v1.00 Beta`:** Install `Project-Zero-EU-25th.vpk` once over your existing `PZEROEU01` bubble with VitaShell.

## v1.2.1 Beta (`APP_VER 01.21`)

- **Optional Japanese game text (`Options → Special → Japanese Text`):** Display original Japanese dialogue, documents, item descriptions, calendar dates, map labels, and menu captions on the EU build independently of the voice language. Timed cutscene subtitles, port settings, and entries without a verified match remain in your selected European language.
- **Automatic first-launch text delivery (transition builds 1.2.1–1.2.3):** The single EU release VPK (`Project-Zero-EU-25th.vpk`) embeds `JapaneseText.bin` (`662 118` bytes) and writes + SHA-256 verifies it to `ux0:data/MikuPan/JapaneseText.bin` on first launch if missing (leaving any existing file untouched). Future updates (`1.2.4+`) can drop the embedded installer while preserving the installed file and toggle. Updated `VitaDataKit` scripts and EU data packs also include `JapaneseText.bin`, plus a single-file `Data-JP-Text.zip` recovery option.
- **Borderless LiveArea (`ad0`) refresh & legacy protection:** On launch, requests the complete borderless blue-logo LiveArea page when verified EU artwork is present. If an older revision-1 (`a1`) bubble refuses layout promotion, the original LiveArea is left intact instead of falling back to a stretched logo in the silver button; installing the VPK once over the existing `PZEROEU01` bubble with VitaShell switches to the borderless logo without losing saves or data.
- **Round 11 rendering & battle CPU optimizations:** Incorporates the measured Round 11 Vita rendering baseline (tighter shadow-receiver screen-space scissor clipping, GXM/IG2 batching and skinning pool refinements, pushing Prologue monochrome from ~49.4 to **59.9 FPS** in 60 FPS Experimental while holding **59.9 FPS** in the Night 1 Entrance Hall, Finder, and Mirror) plus separable corner-Q validation on Vita distortion grids (-0.113 ms/frame on battle grid effects).

### Upgrade notes

- **Updating from v1.1.0, v1.1.1, or v1.2.0 Beta:** Use the native in-game auto-updater from the title screen. Launch once so `JapaneseText.bin` is installed automatically, then enable **Options → Special → Japanese Text** and restart if you want Japanese text.
- **Switching from the silver Start button (`a1`) to the borderless blue logo (`ad0`):** Install `Project-Zero-EU-25th.vpk` once **over the existing `PZEROEU01` bubble** with VitaShell (do not uninstall the bubble; all saves, photos, settings, and data remain intact).
- **Updating from v1.00 Beta:** Install `Project-Zero-EU-25th.vpk` over your existing bubble with VitaShell.

## v1.2.0 Beta (`APP_VER 01.20`)

- **Runtime 3D Resolution (`Options → Display → 3D Resolution`):** Switch the 3D scene resolution on the fly without restarting — **Native (960 × 544)**, **Balanced (768 × 448)**, **Performance (672 × 384)**, or **Compact (576 × 320)**. Keeps the HUD and menus crisp at 960 × 544 while freeing up to **6.4 MiB** of CDRAM in lower presets.
- **Opt-in Dynamic Shadows (`Options → Display → Dynamic Shadows`):** Choose **Off** (default), **Low (128px)**, or **High (256px)** for Miku's projected silhouette shadow. Runs as a pre-scene single-pass render with zero mid-frame scene split (`3` GXM scenes/frame in both 30 FPS and 60 FPS modes), holding a locked **30.0 FPS** (and **59.9 FPS** in 60 FPS Experimental in the Night 1 Entrance Hall).
- **Major Night 1 mirror & lighting boost (~55.5 FPS in 60 FPS Experimental):** Half-resolution tile-aligned mirror render target (`480 × 288` at native, saving ~2.93 MiB CDRAM) paired with dedicated 3-spotlight shaders (`spot3du/su`) pushes the Night 1 hallway mirror from ~36–45 FPS to **55.3–55.6 FPS** right against the glass (up from 17–20 FPS in v1.00).
- **Hardware GPU YUV420p FMV decoding (`movie_yuv_f`):** Decodes `.pss` cutscenes directly from three R8 Y/U/V planes on the SGX543 GPU instead of CPU RGBA8 conversion, shrinking the FMV ring from **5.47 MiB to 2.05 MiB (-3.42 MiB VRAM)** at **59–60 FPS** with full EU subtitle support.
- **Dedicated Gamma / Brightness / Contrast grade shader (`postprocess_grade_f`):** Float32 grading pass avoids falling back to the full postprocess shader when adjusting display calibration (e.g. Gamma 1.20).
- **Parallel monochrome light prepass & NEON CPU hotpath optimizations:** Multi-threaded `SgPreRender` lighting pool for monochrome transitions plus NEON culling/matrix fast paths.
- **Seamless auto-update from v1.1.0 / v1.1.1 + future-proof updater:** The 10 new GXM shaders are embedded directly in `eboot.bin` so the VPK keeps the exact **102-file** inventory expected by `v1.1.0`/`v1.1.1` clients, while `v1.2.0+` upgrades the updater to safely handle future file additions with full path/mode validation and atomic rollback.

### Upgrade notes

- **Updating from v1.1.1 Beta (or v1.1.0 Beta):** Update directly from the title screen via the native PlayStation auto-updater! *(If you are still on `v1.1.0 Beta` and want the borderless `ad0` LiveArea frame, install once with VitaShell.)*
- **Updating from v1.00 Beta:** Install `Project-Zero-EU-25th.vpk` with **VitaShell** over the existing `PZEROEU01` bubble to activate both the borderless LiveArea and the in-game updater.
- No changes to `ux0:data/MikuPan/` (`data.zip`, `IMG_TEX_EU.BIN`, saves, album photos, settings, or the optional Japanese audio pack) are required.

## v1.1.1 Beta (`APP_VER 01.11`)

- **New borderless LiveArea ("Affiche pure" `ad0`):** Replaces the default Sony silver frame (`a1`) with a clean full-bleed cinema background and a centered clickable **Project ZERO** logo that launches the game directly (`psla:eboot`). Validated on PS Vita firmware 3.74.
- Includes all fixes and features from **v1.1.0 Beta** (3D/2D LRU VRAM eviction fixing the 1–5 FPS slowdown, Night 1 mirror 30 FPS fix, and native PlayStation auto-updater).

### Upgrade notes (`a1` → `ad0` LiveArea)

- **Updating from v1.00 Beta (or v1.1.0 Beta):** Install `Project-Zero-EU-25th.vpk` with **VitaShell** over the existing `PZEROEU01` bubble. Switching LiveArea style from `a1` to `ad0` requires VPK promotion (`ScePromoterUtil`) so the PS Vita refreshes `ur0:shell/db/app.db` and removes the old silver frame.
- No changes to `ux0:data/MikuPan/` (`data.zip`, `IMG_TEX_EU.BIN`, saves, album photos, settings, or the optional Japanese audio pack) are required.
- Future code, shader, and resource updates (`v1.1.2+`) install directly from the title screen via the PlayStation auto-updater.

## v1.1.0 Beta (`APP_VER 01.10`)

- **Fixed permanent 1–5 FPS slowdown after ~20 minutes / cutscenes:** Added unified LRU texture eviction across the 3D and 2D GPU texture caches with proactive, stall-free CDRAM/LPDDR headroom management and strong CDRAM preference for render/depth targets. Prevents VRAM exhaustion and `sceGxmFinish` sync-stall loops during long sessions, room transitions, and FMVs in both 30 FPS and 60 FPS (Experimental) modes.
- **Fixed Night 1 mirror slowdown:** Optimized lighting evaluation and mirror rendering so the mirror scene holds a locked 30 FPS at native 960 × 544 resolution (and ~45 FPS in 60 FPS Experimental mode) while keeping the reflection and lighting intact.
- **Native PlayStation in-game auto-updater:** Checks public GitHub releases at launch and presents a native Vita dialog (`sceMsgDialog`) showing version, download size, and a short summary of release notes before downloading, verifying SHA-256, installing with automatic rollback on failure, and restarting. Can be toggled off in **Settings → Special → Check for Updates**.

### Upgrade notes

- Players on **v1.00 Beta** need to install this VPK manually once over the existing `PZEROEU01` bubble using VitaShell.
- No changes to `ux0:data/MikuPan/` (`data.zip`, `IMG_TEX_EU.BIN`, or the optional Japanese audio pack) are required. Saves, album photos, and settings are preserved.
- Future updates (`v1.1.1+`) can be installed directly from the title screen.

## v1.00 Beta (`APP_VER 01.00`)

- Initial public European release (`PZEROEU01`) at native 960 × 544 using the `sceGxm` backend.
- Locked 30 FPS default mode plus **60 FPS (Experimental)** and **Uncapped** options.
- Gyro aiming, five EU languages (EN/FR/DE/IT/ES), optional Japanese audio pack with timed subtitles, mini map, and exploration quality-of-life options.
