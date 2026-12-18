# Spike 1 Results — Lane H (Host/Toolchain) & Lane V (PS Vita Bring-up)

Date: 2026-12-05
Engine submodule (`engine/MikuPan`, branch `vita`): `918f827` (8 small desktop-safe commits on top of `da82a39`)
Toolchain: native macOS arm64 VitaSDK (`arm-vita-eabi-gcc` 15.2.0, SDL3 3.4.16, FreeType 2.14.3, zlib 1.3.2) + project-private FFmpeg n8.1 (`mpeg1video`, `mpeg2video`, `mpegvideo` parser, `mpegps`/`mpegvideo` demuxers, `swscale`, ARMv7 Cortex-A9 + NEON + VFP hardfp).

---

## 1. Lane H Gate Summary

| Gate | Requirement | Measured Result | Verdict |
|---|---|---|---|
| **H1** | 280 retained engine TUs compile for Vita with minimal fork patches | All retained single-region engine TUs compiled cleanly with `arm-vita-eabi-g++` 15.2.0 (253 `src/` TUs + SDK TUs; 8 desktop-only GPU/ImGui/bake TUs excluded & replaced) | **PASS** |
| **H2** | RmlUi 6.2, cglm v0.9.6, spdlog v1.16.0, inipp 1.0.13, private FFmpeg n8.1 cross-build; `-O2 -fno-strict-aliasing -fwrapv` verified | All 5 libraries cross-built cleanly (`libavcodec.a` 416 KB `.text`, `libavformat.a` 174 KB `.text`, `libavutil.a` 564 KB, `libswscale.a` 711 KB). `compile_commands.json` verified 253/253 engine TUs carry `-O2 -fno-strict-aliasing -fwrapv` | **PASS** |
| **H3** | US ELF links with zero undefined symbols; SELF & VPK pack; zero `EngineEU`; one `0x02000000` EE arena; zero forbidden SDL imports | `MikuPanVita` ELF, `MikuPanVita.velf`, `eboot.bin`, `MikuPanVita.vpk` (5,362,545 B / 5.1 MiB) built cleanly. `check_vita_image.py` confirmed 1 EE arena (`EngineUS::ps2_virtual_ram`), 0 `EngineEU::`, 0 forbidden SDL imports (`SDL_CreateRenderer`, `SDL_GetWindowSurface`, `SDL_ShowSimpleMessageBox`, `SDL_StartTextInput`). EU single-region regression target configured & verified separately | **PASS** |
| **H4** | BSS ≤ 45 MiB; loaded RX+RO ≤ 10 MiB (hard stop 20 MiB); RX→RW headroom ≥ 128 KiB; 0 VELF `PT_LOAD` overlap | **RX total: 7.16 MiB** (7,509,152 B; `.text` 6,586,000 B, `.rodata` 727,704 B). **`.data`: 1.02 MiB** (1,066,654 B). **`.bss`: 44.19 MiB** (46,334,768 B). **ELF RX→RW gap: 346.8 KiB** (`rx_end=0x817294a0`, `rw_start=0x81780000`). **VELF post-import gap: 343.4 KiB** (import expansion 3,476 B, 0 overlaps) | **PASS** |
| **H5** | ILP32 compile-time & runtime contracts pass | All ARM ILP32 `static_assert`s (`sizeof(void*)=4`, `sizeof(u_long)=8`, `sizeof(u_long128)=16`, `alignof(u_long128)=16`, `sizeof(P_INT)=8`, `sizeof(MOVE_BOX)=144`, `sizeof(PLYR_WRK)=1024`, `sizeof(ENE_WRK)=1072`, `offsetof(ENE_WRK, acomm_add_top)=872`, `4×ENE_WRK=4288`, `sizeof(sceGsTex0)=8`, `sizeof(MikuPan_GPUBlendMode)>=4`) and all runtime contracts pass on both host and real PS Vita hardware (`ps2_base=0x8191a400`) | **PASS** |
| **H6** | Host-Null build with identical generated `imgui_stub.c` runs clean under ASan + UBSan | Passed asset-free missing-data run AND **360 real gameplay/title frames** (Tecmo logo → title screen → live 3D Himuro Mansion title room with 5 shadows, audio, RmlUi) against user-supplied US ISO + baked `IMG_TEX.BIN` with exit code 0 and zero sanitizer errors | **PASS** |
| **H7** | Synthetic MPEG-2 PS decodes cleanly | `ffmpeg_probe PASS: decoded=1 32x32 fmt=0 Y[0]=41 U[0]=240 V[0]=110` on embedded 2,048-byte synthetic MPEG-2 PS clip | **PASS** |

---

## 2. Artifact Hashes (Vita US Spike 1 — Post-Lane V)

Built out-of-tree at `~/vita-j0/fatal-frame/build/vita-us`:
- `MikuPanVita` (unstripped ELF): `f2dffd6af32533b1783eac8ffafdedfaee24191be09abe467aa83a0a28c411cb`
- `eboot.bin` (SELF, `ATTRIBUTE2=12`): `b66c2c6e05e2f0eefb957ebb9a0dea0700245efa1bd4f00f81fb7cf41e6a2862`
- `MikuPanVita.vpk` (Title ID `FFVSUS001`): `ffb9412e589d5440eaa7887cd79c6da5f7360a75a23c5697b89f0645ff9fa182`

---

## 3. Lane V Gate Summary (Real PS Vita Hardware, Asset-Free)

Tested on physical PS Vita (`192.168.1.23`, Title ID `FFVSUS001`, `ATTRIBUTE2=12`), with `0` `psp2core-*` crash dumps before and after the session.

| Gate | Requirement | Measured Result on Real PS Vita | Verdict |
|---|---|---|---|
| **V1** | 3 cold launches reach missing-data state in `< 10 s`, zero `psp2core-*` dumps | 3/3 identical cold boots reached `marker=swap` in `< 2 s` (`watchdog.txt` `t=2 last_marker=swap`), completed 300 flips, and exited cleanly at `marker=exit`. `0` `psp2core-*` dumps | **PASS** |
| **V2** | Clocks `444/222/222/166 MHz`, extended memory active (`≥ 100 MiB` free main, `≥ 100 MiB` free CDRAM at boot) | `clocks=444/222/222/166 MHz`. At boot (with `_newlib_heap_size_user = 128 MiB` + `44.19 MiB` BSS already reserved): **`free_main = 183,500,800 B (175.00 MiB)`**, **`free_cdram = 117,440,512 B (112.00 MiB)`**, **`free_phycont = 27,262,976 B (26.00 MiB)`**. After `BootPresenterInit` (`sceGxm` init + swapchain): **`free_main = 172.00 MiB`** (`-3.00 MiB`), **`free_cdram = 92.00 MiB`** (`-20.00 MiB`), **`free_phycont = 26.00 MiB`** | **PASS** |
| **V3** | ILP32 contract tests pass on real `0x81xxxxxx` hardware addresses | `ilp32_tests PASS (sizeof(void*)=4 sizeof(u_long)=8 sizeof(ENE_WRK)=1072 ps2_base=0x8191a400)`. **Caught a real ARM short-enum bug on first boot** (see §4.4) | **PASS** |
| **V4** | SDL3 video window (no renderer/GL) + gamepad input | `SDL_Init OK (was_init=0xe220)`, `SDL_CreateWindow -> 0x84b088d0`, `SDL_OpenGamepad(1) -> 0x84b08870 (PSVita Controller)`, `pad_exit_start flip=65` clean exit verified | **PASS** |
| **V5** | Direct `sceGxm` boot presenter: 300 flips, 0 GXM errors, orientation verified on capture | `BootPresenterInit -> 1`, 300 flips × 3 cold boots with 0 errors. HDMI/USB capture (`imagesnap -d PSVita`) verified asymmetric 4-quadrant fixture right-side-up: crimson top-left with white `┌` origin marker, teal top-right with animated green scan bar, amber bottom-left, navy bottom-right | **PASS** |
| **V6** | Synthetic MPEG-2 PS decodes on Cortex-A9 + NEON | `ffmpeg_probe PASS: decoded=1 32x32 fmt=0 Y[0]=41 U[0]=240 V[0]=110` (bit-exact with host) | **PASS** |
| **V7** | Suspend/resume callback + open `ux0:` stream recovery + live presenter | Physical Power-button sleep/wake cycle (~1 min) triggered kernel FD invalidation and `scePowerRegisterCallback`: `io_stream reopened ux0:data/MikuPan/config/startup.txt (count=1, size=22)` and `power_resume_observed epoch=1 flip=1869 io_reopen_probe=1`. `boot.log` continued writing (append-per-line), presenter kept animating smoothly, 0 crash dumps. Full 120 s archive-read suspend check remains in Lane D | **PASS** |

---

## 4. Real US Dump Census & Bugs Found Early

### 4.1 Real US Dump (`SLUS-20388`) & Phase A `IMG_TEX.BIN` Bake
Measured on local macOS host (assets stored strictly outside Git):
- ISO size: **2,756,706,304 B (2.63 GiB)** — confirms > 2 GiB seeks are mandatory (`sceIoPread` 64-bit stream).
- `IMG_HD.BIN`: **15,176 B** (1,897 entries); `IMG_BD.BIN`: **1,157,693,440 B** (1.08 GiB).
- `sgdstitch bake` (Phase A stock v4 RGBA8):
  - Wall time: **10.4 s**, peak RSS **66.0 MiB** (peak footprint 72.9 MiB).
  - Pack size: **195 MiB** (`204.9 MB` decimal): 375 rewritten entries (84.7 MB, 864 SGDs), 2,309 texture IDs / **2,073 distinct images (117.6 MB total RGBA8)**, 482 2D files (1,649 pictures + 18 derived = 2.4 MB), 15,341 slots + 1,667 2D textures verified.

### 4.2 Real 360-Frame Host-Null Census (Logo → 3D Title Room, ASan + UBSan)
- `frames`: **360**
- `draw_arrays_calls`: **16,605** (~46.1/frame)
- `draw_elements_calls`: **23,478** (~65.2/frame; **~111.3 draws/frame total** before `sgdstitch`)
- `total_vertices`: **1,902,384** (**~5,284 vertices/frame**)
- `target_switches`: **3,138** (~8.7/frame)
- `buffer_creates`: **1,289**, `buffer_uploads`: **43,122**, `buffer_upload_bytes`: **20,168,448 B** (**~56.0 KiB/frame**)
- `texture_creates`: **64**
- `read_rgba8_calls`: **0**, `read_r8_calls`: **0**, `depth_query_calls`: **0**

### 4.3 Real Upstream Bugs Caught by Lane H Gates & ASan
1. **Stack-buffer-overflow in original PS2 dither upload (2 sites)**: `MakeOutDither()` (`src/outgame/title.cpp:2673`) and `MakeRDither3()` (`src/graphics/graph2d/effect_scr.cpp:3178`) declared `u_int pal[256]` (1,024 B) on the stack while `sceGsSetDefLoadImage(..., 16, 32)` uploaded 2,048 B (`512 × uint32`). Caught immediately by ASan on title-screen entry; fixed (`pal[512] = {0}`) in fork commit `78d32c4`.
2. **Forbidden Vita SDL dialog/IME calls**: `check_vita_image.py` caught `SDL_ShowSimpleMessageBox` (`mikupan_file.cpp:1314`) and `SDL_StartTextInput` (`mikupan_rmlui.cpp:639`), both guarded cleanly under `#ifndef __vita__` in `00acf39`/`1faab4e`.

### 4.4 Real ARM/Vita Hardware Bugs Caught During Lane V
1. **ARM EABI short-enum truncation on `MikuPan_GPUBlendMode`**: `arm-vita-eabi-g++` defaults to `__ARM_SIZEOF_MINIMAL_ENUM == 1` (`-fshort-enums`), making `sizeof(MikuPan_GPUBlendMode) == 1`. Because `MikuPan_GPUBlendModeFromGSAlpha()` packs PS2 GS `FIX` alpha into bits `8..15`, every fixed-alpha blend in the game silently lost its alpha value on Vita! Caught immediately on Cold Boot #1 by our ILP32 contract test (`GS ALPHA FIX bits 32..39 preserved`). Fixed cleanly without breaking VitaSDK short-enum ABI by adding `MIKUPAN_GPU_BLEND_FORCE_U32 = 0x7fffffff` in `mikupan_gpu.h` (`engine/MikuPan@918f827`) plus a `static_assert(sizeof(MikuPan_GPUBlendMode) >= 4)` in `contract_tests.cpp`.
2. **Newlib `%zu` specifier**: Vita newlib `vsnprintf` printed literal `zu` for `%zu`; replaced with `%lu` + `(unsigned long)` casts.
3. **Suspend-proof diagnostic logging**: Switched `boot.log` on Vita from a persistent writable `FILE*` (invalidated by the kernel on suspend) to append-per-line `sceIoOpen`/`sceIoWrite`/`sceIoClose` so logs survive both crashes and sleep/wake cycles.
4. **SDL3 gamepad opening**: `main_vita.cpp` needed explicit `SDL_OpenGamepad()` for `SDL_EVENT_GAMEPAD_BUTTON_DOWN` events to fire in the missing-data harness (verified with `pad_exit_start flip=65`).

---

## 5. Lane D Gate Summary (Real PS Vita Hardware + Real US ISO & `IMG_TEX.BIN`)

Tested on physical PS Vita (`FFVSUS001`, `eboot.bin` `2a92e0e5`, `ATTRIBUTE2=12`, `444/222/222/166 MHz`, Null GPU backend, `audio=0`) against user-supplied US ISO (`ux0:data/MikuPan/game/Fatal Frame (USA).iso`, `2,756,706,304 B`) and Phase A `IMG_TEX.BIN` (`204,896,872 B` in `ux0:/data/Mikompilation/MikuPan/`):

| Metric | Measured Result on Real PS Vita |
|---|---|
| `ux0:` free space | `69.43 GiB / 119.08 GiB` (after deploying ISO + `IMG_TEX.BIN` + `resources/`) |
| Card sequential read (`16 MiB` in `256 KiB` chunks) | **`12.41 MiB/s`** (`1,289,701 µs`) |
| `> 2 GiB` 64-bit ISO seek (`0x80010000`) | **`high_seek_2g=1` PASS** |
| Engine boot & 600-frame stability | **`find_game_data -> 1 (US)`**, **`engine.init -> 0`**, **600/600 real frames** (Tecmo logo → live 3D Himuro Mansion title room with 5 shadows + RmlUi) → clean `marker=exit`, **`0` `psp2core-*` dumps** |
| Free RAM across 600 real frames | `after_engine_init`: **`174.00 MiB`** main / `112.00 MiB` CDRAM; `after_engine_run`: **`174.00 MiB`** main / `112.00 MiB` CDRAM (**0 MiB leak**) |
| Pure CPU tick time (all 600 frames) | `min=2.48 ms`, `avg=17.12 ms`, **`p50=19.14 ms`**, **`p95=19.77 ms`**, **`p99=22.29 ms`**, `max=1,980.6 ms` (cold scene load) |
| Pure CPU tick time (360 steady-state 3D title-room frames) | **`p50=19.44 ms`**, **`p95=19.88 ms`**, **`p99=22.29 ms`** |
| 600-frame Null GPU census | `draw_arrays=61,763`, `draw_elements=90,583` (`152,346` total = ~254 draws/frame overall), `verts=7,352,427` (~12.3k/frame), `target_switches=10,521`, `buffer_uploads=159,140` (`76.2 MiB`), `texture_creates=64`, `readbacks=0`, `depth_queries=0` |
| Bug caught on real `ux0:` FAT/exFAT | `MikuPan_FolderExists()` threw `std::filesystem::filesystem_error` (`EINVAL`) on `sceMcGetDir`'s `"/BASLUS-20388zero0/*"` wildcard; fixed cleanly with wildcard stripping + non-throwing `std::error_code` in `engine/MikuPan@7cfbd38` |

**Cadence verdict from hardware truth**: Unoptimized scalar CPU work in the 3D title room is **`19.44 ms` p50 / `22.29 ms` p99** at 444 MHz — above the 16.67 ms 60 Hz budget, and cleanly inside a **30 Hz (`33.33 ms`)** target while giving a clear optimization baseline (profiling CPU skinning, shadow passes, and uniform/RmlUi overhead in Spike 2/3).
