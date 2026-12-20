# Decisions

## 2026-12-20 — Project Zero EU only

The Vita build, updater and data kit target `PZEROEU01` and the European disc `SLES-50821`. Earlier entries record prototype measurements. See [REBUILD.md](REBUILD.md) for current build instructions.

## 2026-12-05 — Spike 1 Lane D (Real US ISO + 444 MHz CPU Truth) PASS

- **Decision**: Spike 1 is **COMPLETE (Lanes H, V, D ALL PASS)**. Proceed directly to **Spike 2 (Direct `sceGxm` 3D Renderer + Offline `.gxp` Shaders)**. Target **30 Hz (`33.33 ms`)** initial presentation cadence until CPU profiling reduces the measured `19.44 ms` p50 3D tick time.
- **Measured hardware receipts** (`FFVSUS001`, `444 MHz`, US ISO `2.63 GiB` + Phase A `IMG_TEX.BIN`, see [docs/S1-RESULTS.md](docs/S1-RESULTS.md)):
  - **Storage & >2 GiB ISO**: `12.41 MiB/s` sequential card read, `high_seek_2g=1` PASS.
  - **Real Engine Run**: **600/600 real frames** (Tecmo logo → 3D Himuro Mansion title room with 5 shadows + RmlUi) exited cleanly with `0` `psp2core-*` dumps and flat **`174.00 MiB`** free main RAM (`0 MiB` leak).
  - **444 MHz CPU Timing (360 steady-state 3D title-room frames)**: **`p50 = 19.44 ms`**, **`p95 = 19.88 ms`**, **`p99 = 22.29 ms`** pure CPU work.
  - **Real Vita FAT/exFAT bug caught & fixed** (`engine/MikuPan@7cfbd38`): `MikuPan_FolderExists()` threw on `sceMcGetDir`'s `/*` wildcard (`EINVAL` on `ux0:`); fixed with wildcard stripping + non-throwing `std::error_code`.

## 2026-12-05 — Spike 1 Lane V (Real PS Vita Hardware, Asset-Free) PASS

- **Decision**: Spike 1 Lane V passes all asset-free hardware bring-up gates (`V1`–`V7`) on physical PS Vita (`FFVSUS001`, `eboot.bin` `b66c2c6e`, `ATTRIBUTE2=12`). Ready for **Spike 1 Lane D** (real US ISO + `IMG_TEX.BIN` CPU tick timing at 444 MHz) and **Spike 2** (direct `sceGxm` 3D renderer).
- **Measured hardware receipts** (see [docs/S1-RESULTS.md](docs/S1-RESULTS.md)):
  - **Boots & Stability**: 3/3 cold boots clean (`< 2 s` to `swap`, 300 GXM flips, clean `exit`), `0` `psp2core-*` crash dumps.
  - **Clocks & Memory**: `444/222/222/166 MHz`. At boot (after 128 MiB newlib heap + 44.19 MiB BSS): **`175.00 MiB` free main**, **`112.00 MiB` free CDRAM**, **`26.00 MiB` free phycont**. After `BootPresenterInit`: **`172.00 MiB` free main** (`-3.00 MiB`), **`92.00 MiB` free CDRAM** (`-20.00 MiB`).
  - **ILP32 & Short-Enum Fix**: First hardware boot immediately caught an `arm-vita-eabi` `-fshort-enums` bug (`sizeof(MikuPan_GPUBlendMode) == 1`, truncating packed GS `FIX` alpha bits `8..15`). Fixed cleanly with `MIKUPAN_GPU_BLEND_FORCE_U32 = 0x7fffffff` (`engine/MikuPan@918f827`) without touching VitaSDK's short-enum ABI; `ilp32_tests PASS` on real `ps2_base=0x8191a400`.
  - **FFmpeg, SDL3 & GXM**: Private FFmpeg n8.1 MPEG-2 PS decoded bit-exact on Cortex-A9 + NEON (`32x32 Y=41 U=240 V=110`); `SDL_Init(VIDEO|GAMEPAD|SENSOR)` + `SDL_CreateWindow` + `SDL_OpenGamepad` (`PSVita Controller`, `pad_exit_start flip=65`) verified; direct `sceGxm` orientation fixture verified right-side-up via capture.
  - **Suspend/Resume**: Power-button sleep/wake fired `scePowerRegisterCallback` (`epoch=1`), automatically reopened an open `SDL_IOStream` on `ux0:` (`io_stream reopened ... count=1, size=22`, `io_reopen_probe=1`), preserved append-per-line `boot.log`, and kept GXM animating cleanly.

## 2026-12-05 — Spike 1 Lane H (Host & Toolchain) PASS

- **Decision**: Spike 1 Lane H passes all host/toolchain gates (`H1`–`H7`). Proceed to **Lane V** (asset-free real Vita bring-up) and **Lane D** (real Vita + user US ISO/pack CPU timing) once the console slot is reserved.
- **Measured results** (see [docs/S1-RESULTS.md](docs/S1-RESULTS.md)):
  - **Vita US ELF / VPK** (`MikuPanVita.vpk` `715f2515`, `eboot.bin` `9e865b68`, `FFVSUS001`, `ATTRIBUTE2=12`): **RX = 7.16 MiB** (≤ 10 MiB target), **BSS = 44.19 MiB** (≤ 45 MiB gate, down from 92.1 MiB), **`.data` = 1.02 MiB**, **VELF post-import RX→RW headroom = 343.4 KiB** (≥ 128 KiB, 0 `PT_LOAD` overlaps), 1 EE arena (`EngineUS::ps2_virtual_ram`), 0 `EngineEU`, 0 forbidden SDL calls; 253/253 engine TUs verified `-O2 -fno-strict-aliasing -fwrapv`.
  - **Private FFmpeg n8.1**: cross-built cleanly for Cortex-A9 + NEON hardfp (`libavcodec.a` 416 KB `.text`, `libavformat.a` 174 KB `.text`) with `mpeg1video`/`mpeg2video`/`mpegps`; synthetic MPEG-2 PS probe passes.
  - **Real US dump (`SLUS-20388`) + Host-Null ASan/UBSan**: ISO 2.63 GiB (`IMG_HD.BIN` 15,176 B, `IMG_BD.BIN` 1.08 GiB); Phase A `sgdstitch bake` produces **195 MiB** `IMG_TEX.BIN` (2,073 distinct RGBA8 images = 117.6 MB) in 10.4 s (66 MiB peak RSS). **360 real frames** (logo → 3D title room with 5 shadows) ran with zero ASan/UBSan errors (~111 draws/frame, ~5,284 verts/frame, ~56 KiB upload/frame, 0 readbacks).
  - **Upstream bugs caught & fixed** (`engine/MikuPan` branch `vita` `78d32c4`): 2 stack-buffer-overflows in `MakeOutDither()` (`title.cpp:2673`) and `MakeRDither3()` (`effect_scr.cpp:3178`) where `pal[256]` (1,024 B) was DMA-uploaded as 16×32 PSMCT32 (2,048 B).

## 2026-12-05 — Frozen PS Vita Architecture & Spike 1 Plan

- **Decision**: Freeze the PS Vita architecture in [docs/01-architecture.md](docs/01-architecture.md) and begin **Spike 1 (Representative Full-Engine Null Build, Boot & CPU Truth)** before implementing the 3D renderer.
- **Key architectural calls** (verified directly against `Mikompilation/MikuPan@da82a39`, `VitaSDK` arm-vita-eabi-gcc 15.2.0, and prior Vita port receipts):
  1. **Repo & License**: Pin our `MikuPan` fork as submodule `engine/MikuPan` (≤ 15 desktop-safe upstreamable patches); keep all Vita platform/renderer/tooling files in this port repo under `vita/` and `tools/`. The original prototype used a single-region SELF. License is **AGPL-3.0** (exact matching source accompanies every VPK).
  2. **Graphics (`sceGxm`, no `vitaGL`)**: Direct `sceGxm` behind `mikupan_gpu.h` with offline `.gxp` shaders (AMR VitaShaRK offline tool; `.cg` + `.gxp` + `manifest.json` committed, never Sony compiler binaries). `640×448` internal, 1× MSAA initially, per-vertex lighting (`lighting_mode = 1`), static opaque (no `discard`) vs cutout split, `ApplyPs2SceneTone` kept in mesh fragment stage (`TONE0`/`TONE1`), `BOUNDING_BOX` kept for occlusion, `MikuPan_GPUReadTextureR8` dropped.
  3. **Readbacks**: `sceGxmSetVisibilityBuffer` as primary Camera Obscura occlusion (zero extra scene / depth store; hardware fixture in Spike 2), bounded async colour-marker pass as fallback. Unified 5-class `MikuPan_GPUReadback` contract covering two-step shutter (`EXACT`), generation-keyed `0x2d00` photo screen (`RETAINED`), pre-menu save thumbnail (`PREVIOUS_FRAME`), and `effect_sub.cpp` feedback sites (`EXACT` until host census proves `GPU_COPY`).
  4. **Memory, BSS & ELF**: Test-compiling all 280 US engine TUs measured **92.1 MiB static BSS** per region (`2.73 MiB` `.text`, `1.0 MiB` `.data`). Eliminating the 44 MiB desktop mesh staging arrays (`mikupan_mesh_render.cpp`) and 4 MiB shadow debug buffer (`mikupan_shadow.cpp`) brings BSS to **≤ 45 MiB**. Unified budget (`ATTRIBUTE2=12`): **241 MiB target / 324 MiB ceiling** main RAM (≥ 24 MiB free runtime gate), **68 MiB target / 96 MiB ceiling** CDRAM (≥ 16 MiB free gate), **≥ 128 KiB** RX-to-RW ELF headroom with computed `.init_array` pin and `--gc-sections`, `-O2 -fno-strict-aliasing -fwrapv`.
  5. **ILP32**: Target-local `-D__u_long_defined` + 64-bit `u_long` in `typedefs.h` (verified zero SDK/3p header conflicts, guarded at CMake configure time); `mode(TI)` 16-byte struct fallback; keep `P_INT` 8-byte union unchanged (all 51 `.wrk` uses are writes, and narrowing shrinks `ENE_WRK` / save block 6 by 64 B); `MikuPan_PtrToI64(p)` via `uintptr_t`; fix `mikupan_save_codec.cpp:198` ILP32 reject and `sector * 0x800` 32-bit overflow.
  6. **CPU, Audio & FMV**: Scalar skinning → hoisted pointers → NEON only if > 4 ms p95; SDL3 audio → single-stream 4-tap SPU2 Gaussian mixer if > 15% core or underrun; private cross-built trimmed FFmpeg n8.1 (installed VitaSDK `libavcodec.a` lacks `mpeg1video`/`mpeg2video`/`mpegps`) + `YUV420P3` GPU conversion in Spike 4.
  7. **Storage, Suspend & UI**: PC cooker only in v1 (Phase A stock v4 RGBA8 bring-up; Phase B single `IMG_TEX_VITA.BIN` with `P8_ABGR` + swizzled `BC1`/`BC3` + `RGBA8`, gated on Spike 2 P8/BC hardware fixture). Two-layer suspend/64-bit I/O: explicit 64-bit `sceIoPread` `SDL_IOStream` (`--wrap=SDL_IOFromFile`) + mandatory `scePowerRegisterCallback` (SDL3 Vita emits no lifecycle events) + read-only `--wrap=sceIo*` safety net (never reopens writable FDs). Atomic saves with `sceIoSync("ux0:", 0)`. `SDL_INIT_VIDEO` with one 960×544 window and zero SDL renderer/GL; `vita/ui/ui_lifecycle_vita.cpp` + generated `imgui_stub.c` (122 functions live in ImGui TUs).
  8. **Spike 1 Scope**: Full US engine linked against `mikupan_gpu_null.cpp` + real RmlUi + real private FFmpeg + SDL3 video + standalone `boot_presenter.cpp` GXM display fixture, gated in three lanes: Lane H (host/toolchain), Lane V (reserved Vita, asset-free), Lane D (reserved Vita + user US dump).

## 2026-12-05 — Initial feasibility audit & base selection

- **Decision**: Base the PS Vita port on **`Mikompilation/MikuPan`** rather than `Mikompilation/Himuro` directly.
- **Why**: `MikuPan` replaces the PS2 SDK, builds cleanly on ARM, isolates rendering behind `mikupan_gpu.h`, drives menus via RmlUi, and includes a CPU skinning fallback (`sgsu.cpp`). Initial findings recorded in [docs/00-audit-mikupan.md](docs/00-audit-mikupan.md) (several details refined and corrected in [docs/01-architecture.md](docs/01-architecture.md)).
