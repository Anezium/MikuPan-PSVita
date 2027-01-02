# Changelog

All notable changes to **Project Zero (Fatal Frame) for PS Vita** (`PZEROEU01`) are documented here.

## v2.5.0 (`APP_VER 02.50`)

### Player highlights

- **60 FPS (Experimental)** runs faster in the entrance hall and through the Camera Obscura. At native 960 × 544 on PS Vita, the hall improved from 46.95 to 59.54 FPS and the viewfinder from 49.40 to 59.94 FPS.
- The doorway, corridor and two mirror views (A and B) held 59.94–60.00 FPS. Frame rate still varies by scene. The close-up mirror view improved from 49.40 to 57.09 FPS and the apparition from 50.53 to 55.77 FPS.

These measurements compare development builds at fixed camera positions. The hall and viewfinder use the initial baseline, while the close-up mirror and apparition use a later build. The final VPK has not been benchmarked separately.

### Technical details

- Static memory use (`.bss`) fell from 44.45 to 43.24 MiB (45,344,448 B, down 1.20 MiB). Startup checks GXM resources and verifies GPU clock changes. With a 41 MHz starting clock, the GPU sequence is 41 → 111 → 222 → 41 MHz, including restoration on exit.
- `io_stream` validates file sizes when reopening files after the console wakes from sleep.
- The renderer skips work behind the viewfinder mask and reuses lighting and mesh state. Of 80 GXP programs, 60 ship as files and 20 are embedded in `eboot.bin`, keeping the 102-file OTA inventory.
- `heat_haze_f` retains all six modes and uses one texture read in mode 5. Its 89 USSE instructions now use no `onceonly` modifiers. `heat_ghost_f` is byte-identical to v2.4.1.

### Upgrade notes

- Update from the title screen or install the VPK over your existing bubble. Compact and uncompressed installations need no conversion or recooking. Keep your saves, photo albums, settings, Xbox costumes and any installed `ChineseText.bin` or `JapaneseText.bin` packs. The VPK does not include these optional packs.

## v2.4.1 (`APP_VER 02.41`)

### Player highlights

- **Simplified Chinese subtitles** now accompany movies, real-time cutscenes, tapes, Mafuyu events, ghost appearances and deaths, and priest dialogue. Both European voices and the Japanese Undub keep their existing timings.

### Technical details

- The executable contains the Chinese subtitle text for all 252 message IDs used by the EU timelines. It uses the existing Feigao font and centers each line independently. If the pack or fonts fail to load, the game uses the selected European subtitle language.
- The opening date appears below the English date in the European movie. The Japanese movie already shows it in readable characters, so no caption covers it there.
- Voice captions are adapted from [kasumi-ko/MikuPan-SimplifiedChinese](https://github.com/kasumi-ko/MikuPan-SimplifiedChinese) (`voice_captions_zh_hans.inc`, AGPL-3.0). Cutscene subtitles were transcribed from the 非高汉化团 fan translation. Additional lines were written for this port.

### Upgrade notes

- Update from the title screen or install the VPK over your existing bubble. Keep `ux0:data/MikuPan/ChineseText.bin`. If Simplified Chinese is already enabled, the new subtitles appear on launch. Otherwise enable **Settings → Special → Simplified Chinese** and restart.

## v2.4.0 (`APP_VER 02.40`)

### Player highlights

- **Optional lossless compact game data (`−44 %` storage, zero visual or audio loss).** `VitaDataKit` now supports `--compact` (and `compact.py` for existing folders), shrinking the prepared EU installation from **3.95 GB to 2.03 GB** and EU + Japanese Undub from **5.55 GB to 3.11 GB** while keeping 100 % byte-exact image and audio quality on all 60 Hz assets. Existing uncompressed `v2.3.0` installations continue to work with zero migration.
- **Retired temporary `02.30` embedded `ChineseText.bin` installer.** As scheduled (`02.31+`), `ChineseText.bin` is no longer embedded inside `eboot.bin` / `Project-Zero-EU-25th.vpk`. Existing `ux0:data/MikuPan/ChineseText.bin` files stay intact across updates, and fresh installations can generate it with `VitaDataKit` (`--chinese` or `make_chinese_text.py`).

### Technical details

- **Seekable compressed archives & textures (`MPBDZSTD` / `MPTX v5`).** `IMG_BD.BIN` and `undub/IMG_BD.BIN` support independent 64 KiB Zstd chunks with zero-sector omission, chunk deduplication, CRC32 verification, lazy index/decoder initialization, and bounded 8-slot caching (`mikupan_compact.{h,cpp}`). `IMG_TEX_EU.BIN` and `IMG_TEX_EU_UNDUB.BIN` support lossless P8 palette + Zstd encoding and a base-referenced Japanese overlay (`209 MB → 0.89 MB`), while retaining full legacy raw and MPTX v4 compatibility.
- **Lossless shared PSS movie container (`MOVIES.MPV` + `undub/MOVIES.MPV`) & 60 Hz fallback.** Deduplicates identical EU/JP movies, shared MPEG-2 elementary video streams, and shared staff-roll PCM audio with seekable on-the-fly MPEG-PS reconstruction (`mikupan_movies.cpp`), plus automatic 60 Hz fallback when optional PAL 50 Hz movies are omitted (`--keep-pal` preserves all 90 EU movies).
- **Hardware validation & release gates.** Verified on retail PS Vita hardware across legacy `v2.3.0` data, compact EU, Japanese Undub (`Search` + voices + Miku model + FMVs at `29.97 FPS`), `JapaneseText.bin`, `ChineseText.bin`, all 9 European Xbox costumes, Camera Obscura, Battle Mode, and room/door transitions (`0` crashes, `0` new dumps, exact 102-entry OTA VPK inventory, `embedded_chinese_text = false`).

### Upgrade notes

- **Updating from `v1.1.0`–`v2.3.0`:** Update directly from the title screen with the in-game auto-updater (or install `Project-Zero-EU-25th.vpk` with VitaShell). Your existing uncompressed game data, saves, photo albums, settings, Xbox costumes, `JapaneseText.bin`, and `ChineseText.bin` stay untouched. To reclaim ~2.4 GB on the memory card, convert your folder offline with `compact.py` or rebuild with `prepare_data.py --compact`.

## v2.3.0 (`APP_VER 02.30`)

### Player highlights

- **Real-time in-game cutscenes fixed at full 1.0× speed.** Previously, real-time 3D cutscenes (`ev_wrk.movie_on == 4`) dropped to half-speed slow motion because their `INGAME_STTS_DSP3D_OFF` flag excluded them from the full-speed frame scheduler. Both **30 FPS** and **60 FPS (Experimental)** modes now pace real-time cutscenes at full 60 simulation ticks/s, keeping animation, cross-fades, subtitles, and voice audio synchronized. Verified on retail PS Vita hardware (Prologue scenes `0020` and `0022`: locked `30.0 FPS` × `2.00 ticks/frame`, `4.317 s` measured subtitle duration vs `4.333 s` theoretical, `fs_backoff=0`, `work_avg = 10.7–12.0 ms`, `0` crashes).
- **Simplified Chinese UI & in-game text (`Settings → Special → Simplified Chinese`).**
  - Port menus (title, options, save/load, save point, data setup, mode select) switch immediately to Simplified Chinese (`zh-Hans.po`, AGPL-3.0, based on [kasumi-ko/MikuPan-SimplifiedChinese](https://github.com/kasumi-ko/MikuPan-SimplifiedChinese)) rendered with a subsetted SIL OFL 1.1 CJK fallback font (`LXGW WenKai Medium`).
  - In-game dialogue, documents, item names/descriptions, pause/inventory/map screens, control-strip captions, aligned Yes/No choice boxes (`是` / `不是`), and puzzle prompts display in Simplified Chinese via `ChineseText.bin` (**零zero[简][汉化测试版][非高汉化团]** `SLPS-25074` 20×20 Hanzi fan translation) after restarting. Voices and timed cutscene subtitles stay unchanged; enabling Simplified Chinese automatically turns off Japanese Text and vice versa.
- **Automatic first-launch `ChineseText.bin` delivery (`02.30` release VPK).** The single `v2.3.0` release VPK (`Project-Zero-EU-25th.vpk`) embeds `ChineseText.bin` (`642 943` bytes, compressed inside `eboot.bin`) and atomically installs + SHA-256 verifies it to `ux0:data/MikuPan/ChineseText.bin` on first launch if absent, without touching existing files or enabling Chinese automatically. Players updating via the in-game auto-updater receive it automatically; future releases (`02.31+`) retire the embedded installer while preserving the installed file. `VitaDataKit-EU-v2.3.0.zip` also adds `make_chinese_text.py` and `--chinese` / `--chinese-text-only` options.

### Technical details

- **Cutscene scheduler & hidden-tick fidelity.** `MikuPan_FullSpeedEligible()` now covers `ev_wrk.movie_on == 4` and preserves gameplay fades (`movie_on == 1/2`) until `DSP3D_OFF`; a dedicated pacing key (`0x100`) isolates cutscene adaptive/backoff state from gameplay rooms and disables 30 FPS single-tick backoff during voiced cutscenes. Hidden ticks skip redundant geometry, lighting, mirror, shadow, and fallen-leaf draws while preserving FOD progression, cloth/MIME mirror pose state, texture clocks, and subtitle timing. Added `FOD_EFF_CROSS_FADE` capture prediction so `SetOverRap` always snapshots a rendered frame without losing adaptive debt, fixed duplicate EU `SceneIsEnd()` teardown, and added `tools/test_vita_cutscene.py` to CI.
- **Chinese engine & 102-file OTA preservation.** Added `PZCNTX01` pack support (`mikupan_japanese_text.{h,cpp}`), `0xF0..0xF4` 20×20 Hanzi rendering (`message.cpp`), `PutChineseChoiceMessageYW` cursor centering across pause, item, camera, album, and save-point menus, and `tools/make_chinese_text.py`. On Vita, `zh-Hans.po` and `LXGWWenKai-Medium-Subset.ttf` are zlib-9 embedded in `eboot.bin` (`vita_embedded_chinese.cpp`), and `MIKUPAN_RW_PIN` is bumped to `0x819C0000` (`~350 KiB` VELF RX→RW headroom with the `02.30` seed), preserving the exact 102-entry VPK allowlist required by `v1.1.0`/`v1.1.1` auto-updaters. Added `tools/test_chinese_text.py` (including TTF `cmap` coverage and embedded zlib roundtrip) and `tools/test_vita_chinese_seed.py` to CI.

### Upgrade notes

- **Updating from `v1.1.0`–`v2.2.0`:** Update directly from the title screen with the in-game auto-updater. Launch once so `ChineseText.bin` is installed automatically to `ux0:data/MikuPan/ChineseText.bin`; saves, albums, settings, Xbox costumes, and `JapaneseText.bin` stay untouched. To use Simplified Chinese, enable **Settings → Special → Simplified Chinese**, leave Settings, and restart.
- **Updating from `v1.00 Beta`:** Install `Project-Zero-EU-25th.vpk` once over your existing `PZEROEU01` bubble with VitaShell.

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
