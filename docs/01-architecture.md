# PS Vita Port Architecture — Fatal Frame (MikuPan)

Date: 2026-12-05
Upstream baseline: `Mikompilation/MikuPan` at `da82a3985a97d726ad6fc61ca6957cfaa33f12a3` (`Merge pull request #115 from Mikompilation/unified-regions`)
License: **AGPL-3.0** (`engine/MikuPan/LICENSE`). Every distributed VPK must be accompanied by the exact matching source of both the port repository and the pinned engine fork.

This document freezes the PS Vita architecture prior to Spike 1. Every measured figure is tagged with its provenance; every unmeasured target names the spike that qualifies it on real hardware.

---

## 1. Repository & Upstream Strategy (D1)

### 1.1 Layout
`Fatal-Frame-PSVita-Port` is the integration, platform, renderer, and release repository. A persistent fork of `Mikompilation/MikuPan` is pinned as a Git submodule at `engine/MikuPan` on branch `vita` with immutable tested tags.

```text
Fatal-Frame-PSVita-Port/
  engine/MikuPan/            Pinned submodule (fork of Mikompilation/MikuPan, branch `vita`)
  vita/
    CMakeLists.txt           Dedicated Vita and host-null CMake entry point
    cmake/                   RX headroom & PT_LOAD checks, dependency pins
    platform/                main_vita.cpp, markers, watchdog, startup.txt, paths, io_stream.cpp, io_wrap.c, power_cb.cpp
    gpu_null/                mikupan_gpu_null.cpp (complete mikupan_gpu.h null backend + counters, host & Vita)
    gpu_gxm/                 boot_presenter.cpp (Spike 1), mikupan_gpu_gxm*.cpp & shaders/*.{cg,gxp} (Spike 2+)
    ui/                      ui_lifecycle_vita.cpp (RmlUi-only lifecycle)
    stubs/                   generated imgui_stub.c, dialog_stub.cpp
  tools/
    build-ffmpeg-vita.sh     Private cross-built trimmed FFmpeg n8.1
    gen_imgui_stub.py        Generates ImGui stubs from unresolved symbols + cimgui.h
    check_vita_image.py      ELF/VELF PT_LOAD, headroom, BSS, region, SFO, VPK allowlist verifier
    shadertool/              Offline VitaShaRK Cg -> GXP compiler app (run in private Vita3K or on hardware)
    cook/                    Host PC texture cooker (v4 -> IMG_TEX_VITA.BIN)
    census/                  Host/Vita frame-traffic CSV schema and report scripts
  tests/ilp32/               ILP32 layout, endianness, Q-word, P_INT, pointer & save-codec contract tests
  docs/                      Architecture, audit, spike results
```

### 1.2 Fork Discipline & Build Isolation
- `vita/CMakeLists.txt` **never** includes upstream's top-level `CMakeLists.txt` (which unconditionally runs FetchContent for SDL3, RmlUi, cimgui, ImPlot, spdlog, cglm, FFmpeg, zlib, inipp, and fails in `cmake/shadercross.cmake` when desktop bytecode is absent).
- **Shared source manifest**: Fork patch 1 extracts `MIKUPAN_SOURCES` and `MIKUPAN_NATIVE_CXX_SOURCES` into `cmake/mikupan_sources.cmake`, included by both desktop and Vita builds.
- **File replacement at link time**: `vita/CMakeLists.txt` filters out `rendering/mikupan_gpu.cpp`, `rendering/mikupan_shader.cpp`, `ui/mikupan_ui_c.cpp`, `ui/mikupan_ui.cpp`, `ui/mikupan_ui_save_preview.cpp`, and `bake/mikupan_bake.cpp`, linking our replacements instead. Any new symbol upstream adds to `mikupan_gpu.h` fails the Vita link loudly.
- **Fork patch budget**: Keep the fork diff desktop-safe, upstreamable, and capped at **≤ 15 patches** (source manifest move, `typedefs.h` ILP32 & `mode(TI)` guards, `MIKUPAN_SINGLE_REGION` + host region registry, `MikuPan_PtrToI64`, `mikupan_save_codec.cpp` ILP32 fix, readback policy hook, 64-bit sector arithmetic fix). Sync upstream only at spike boundaries.
- **EU-only packaging**. Vita links only `MikuPanEU` and installs as Project Zero (`PZEROEU01`). The data kit checks for a 17,352-byte index and validates the message bank against the European archive. The optional Japanese disc supplies additional assets.
- **Toolchain & libraries**: Native macOS arm64 VitaSDK (`arm-vita-eabi-gcc` 15.2.0). Link VitaSDK's installed `SDL3` (3.4.16 via relocatable `SDL3staticTargets-release.cmake`), `FreeType` (2.14.3), and `zlib`; cross-build pinned `RmlUi` 6.2, `cglm`, `spdlog`, `inipp`, and a project-private `FFmpeg` n8.1 inside the port build tree. Never install private libraries into the shared VitaSDK.

---

## 2. Graphics Backend & Shader Architecture (D2)

### 2.1 Backend Choice: Direct `sceGxm` (No `vitaGL`)
Direct `sceGxm` behind `mikupan_gpu.h` is selected for shipping; there is no interim `vitaGL` backend:
- Installed `libSDL3.a` (3.4.16) has **no `SDL_GPU` driver and no Vita GL backend** (`SDL_vitagles.c.obj` exports no symbols).
- `MikuPan` switches render targets mid-frame (`SCENE` ↔ `SHADOW`, `MIRROR`, `SCREEN_COPY`) while requiring scene depth to survive. On SGX543 (TBDR), each switch ends a scene; the installed `libvitaGL.a` is built without `STORE_DEPTH_STENCIL` (and is hash-pinned by another Vita project), and global depth store/load would waste bandwidth on shadow/mirror passes.
- `vitaGL`'s `glReadPixels` calls `scene_reset()` + `sceGxmFinish` (hard pipeline stall), packs VBO offsets into the 16-bit `SceGxmVertexAttribute.offset` field, and compiles shaders at runtime via `libshacccg.suprx`.
- Direct `sceGxm` gives per-surface load/store control, explicit fragment notifications for async readbacks, offline `.gxp` shaders, single-`memcpy` uniform buffers, and per-draw stream rebasing via `sceGxmSetVertexStream` (keeping attribute offsets below the 64-byte vertex stride).

**Backend boundary cleanup**:
- Move desktop-only `SDL_GPU*` handle getters out of `mikupan_gpu.h` behind a desktop-only header; add a build check verifying zero undefined `SDL_GPU` references in Vita objects.
- Keep `MikuPan_GPU*` integer resource handles, typed targets (`SCENE`, `WINDOW`, `SHADOW`, `SCREEN_COPY`, `MIRROR`), GS blend semantics, and uniform block layout.

### 2.2 Frame Structure & Render Targets
- **Internal resolution**: `640×448` SDR, **1× MSAA initially** (upstream defaults `msaa_index = 2`; 4× MSAA multiplies depth store/load and resolve cost and is deferred to Spike 3 measurement).
- **Presentation**: `960×544` native scanout (two 2 MiB CDRAM display buffers initially), scaling the `640×448` scene to the 4:3 region (`725×544` centred) with native-resolution RmlUi overlay.
- **Double-buffered scene colour**: Alternating 2 × `640×448` RGBA8 scene colour surfaces (~2.2 MiB CDRAM) so the previous completed frame is available without a copy. Scene depth (`D24S8`) lives in `USER_RW` (matching prior GXM port practice).
- **Mid-frame splits**: Baseline ends the main scene with depth force-store, runs shadow (`512×512`, down from upstream's `2048` cap) or mirror, and resumes main scene with depth force-load. Spike 2 verifies colour-reload preservation across a split on real hardware (explicitly blitting preserved colour if hardware reload requires it). Spike 3 may evaluate `sceGxmBeginCommandList` deferred recording to eliminate shadow/mirror splits.
- **Dynamic geometry & indices**: Two-slot mapped `USER_RW` vertex/index rings with fragment-completion fences (CPU writes cached scratch, bulk-copies to uncached mapped memory, never reads back from uncached GPU memory). Support 16-bit indices whenever batch vertex count ≤ 65,535.
- **Frame pacing**: Support an optional "skip display" flag in `MikuPan_GPUBeginFrame` from day one in case Spike 1 CPU measurements require 60 Hz simulation with 30 Hz presentation (two logic ticks per displayed frame without dropping render-coupled side effects, input edges, or ghost windows).

### 2.3 Shaders & Lighting
- **Per-vertex lighting only in v1**: Force `lighting_mode = 1` (upstream's own PS2 VU1-faithful 9-light vertex path in `mesh_0x{2,A,12}.vert.hlsl`; coerce `lighting_mode = 0` from imported `.ini` to `1` with one log line). Desktop mode 1 is the visual oracle.
- **Static permutations (no runtime uber-branching)**:
  - Split **opaque (no `discard`)** vs **cutout (`discard`)** mesh fragment programs to keep SGX543 Hidden Surface Removal active on opaque geometry (measured 33.7 → 19.8 ms p99 win in prior SGX543 port; verified on a Fatal Frame room in Spike 3).
  - Keep `MikuPan_ApplyPs2SceneTone` in the **mesh fragment stage** as a static `TONE0` / `TONE1` permutation (moving it to final postprocess would wrongly tint HUD/sprites/blends and break pre-composition captures). Clamp tone strength > 1 to 1 to remove the `pow` branch; measure `TONE1` vs `TONE0` in Spike 3.
  - Retain `BOUNDING_BOX` (used by Camera Obscura occlusion, not debug-only). Drop `NORMALS_0x2`, `NORMALS_0x12`, `CAMERA_DEBUG`, `SHADOW_BLOB`, and `MESH_*_SKINNED` (SSBO).
  - Convert `finder_viewport_blur` nested loops to a two-pass half-resolution separable blur.
- **Offline `.gxp` workflow**:
  - Author clean Cg shaders under `vita/gpu_gxm/shaders/*.cg`.
  - Compile offline via `tools/shadertool/` (VitaShaRK app loading the owner's `libshacccg.suprx` inside a private Vita3K install or on console).
  - Commit `*.cg`, compiled `*.gxp`, and `manifest.json` (transitive source SHA-256, GXP SHA-256, compiler string, expected attributes/uniforms). CMake verifies hashes at build time so stale GXPs cannot ship; runtime verifies `sceGxmProgramCheck` and parameter reflection.
  - **Never commit or ship** `libshacccg.suprx`, `psp2cgc`, or any Sony binary.

### 2.4 Unified Readback Contract
All GPU readbacks route through `MikuPan_GPUReadback(request)` declaring one of five classes, tagged with `(purpose, source, generation, crop, flags)`:

| Class | Mechanism & Wait Policy | Call Sites |
|---|---|---|
| `VISIBILITY` | **Primary**: `sceGxmSetVisibilityBuffer` at end of main scene (LEQUAL, depth-write off, 4 per-core banks × 4 in-flight generations × 64 indices, OR-reduced after fragment notification). Zero extra scene, zero depth store/load for occlusion, zero overlap multi-pass. **Fallback** (if Spike 2 HW fixture fails): bounded async colour-marker pass into CPU-mapped staging with clipped 33×33 radius-16 scan per overlap group. Retains 8-frame cache, pending → 0, and negative-error fallback. | Camera Obscura occlusion (`mikupan_gpu.cpp:2764-2813`, `gameplay/mikupan_point_depth.h`) |
| `EXACT` | Render/crop to mapped RGBA8 staging surface (`384×256`, 2 slots = 393,216 B each), wait bounded on that scene's fragment notification (logged), copy to cached RAM. Preserves two-step visible-furniture hint vs hidden-furniture save generations (`mikupan_photo_capture.cpp:180-244,320-346`) and even-row RGB555 packing. | Two-step Camera Obscura shutter, `LocalCopyLtoBD` (`effect_sub.cpp:4001`, read immediately by `pht_make.cpp:98-133`), debug screenshot |
| `RETAINED` | Retain GPU texture + CPU copy keyed by **source generation**, invalidated on every overlapping write (including `pht_make.cpp:1343,2399,2423` writes to `0x2d00`). Zero wait on repeat reads of unchanged generation. | Photo screen per-frame readback (`mikupan_renderer.cpp:653-659`) |
| `PREVIOUS_FRAME` | Read already-completed alternate scene colour surface when generation matches; zero stall. | Save-menu 320×180 thumbnail (`mikupan_rml_save_load.cpp:3024`, pinned to pre-menu resolved scene); CPU-inspected `effect_sub.cpp` sites if confirmed safe |
| `GPU_COPY` | Ordered GPU-only texture copy/alias with zero CPU readback; materializes only before an actual CPU read. | `effect_sub.cpp:3082,3536,3869` (`CaptureScreen`, `LocalCopyLtoB_Sub`, `LocalCopyLtoL`) **only after** Spike 1 host census proves a site is GPU-only (start exact until proven) |

- `MikuPan_GPUReadTextureR8` is debug-only (`ui/mikupan_ui_debug.cpp:1202,1252`) and is **compiled out / returns 0** on Vita along with its 4 MiB static buffer.

---

## 3. Memory Map, ELF Headroom & ILP32 Correctness (D3)

### 3.1 Measured Static Footprint & BSS Reduction
Test-compiling all 280 single-region engine TUs with `arm-vita-eabi-g++` 15.2.0 (`-O2`) measured:
- `.text`: **2.73 MiB** (2,866,309 B before `--gc-sections`)
- `.data`: **1.00 MiB** (1,049,976 B)
- `.bss`: **92.12 MiB** (96,599,187 B) per region (~184 MiB if dual-region!)

Major BSS contributors:
- `mikupan_mesh_render.cpp`: **44.0 MiB** (`g_mesh_buffers_0x32` 20 MiB, `0x82` 12 MiB, `0x2` 8 MiB, `g_zero_floats` 4 MiB) → **eliminated** (replaced with bounded per-draw workspace / direct ring streaming).
- `mikupan_shadow.cpp`: **4.0 MiB** (2048² debug probe buffer) → **compiled out** on Vita.
- `mikupan_memory.cpp`: **32.02 MiB** (`ps2_virtual_ram` 32 MiB + 16 KiB scratchpad) → **kept in static BSS** (one single-region aligned `0x02000000` arena keeps 417 `MikuPan_GetHostPointer` calls to one addition).
- `mikupan_sprite.cpp`: **4.38 MiB**, `sdk/sce/libsd.cpp`: **2.38 MiB**, `effect_sub.cpp`: **1.09 MiB** → kept.

Resulting single-region BSS target: **≤ 45 MiB** (verified 44.1 MiB baseline after removing the 48 MiB of desktop scratch/debug buffers).

### 3.2 Unified Memory Budget (`ATTRIBUTE2=12`)
Extended memory mode provides 365 MiB nominal / ~356 MiB observed main RAM, 112 MiB CDRAM (117,440,512 B observed free at startup), and 26 MiB phycont.

| Pool & Component | Target (MiB) | Hard Ceiling (MiB) | Notes |
|---|---:|---:|---|
| **Main** · ELF RX/RO, imports & RW pin gap | 10 | 20 | Target loaded RX ≤ 10 MiB |
| **Main** · `.data` + `.bss` | 47 | 64 | Independent **BSS ≤ 45 MiB** gate |
| **Main** · Fixed newlib heap (`_newlib_heap_size_user`) | 128 | 160 | Includes RmlUi, FreeType, FFmpeg/audio, CPU scratch; tuned post-S1 to `max(64, 1.5 × HWM)` |
| **Main** · GXM mapped `USER_RW` | 48 | 64 | Parameter buffer/rings, depth, dynamic vertex/index rings, mesh cache, visibility banks, staging |
| **Main** · Thread stacks, SDL/audio modules, external | 8 | 16 | Includes unattributed kernel delta |
| **Main Total** | **241** | **324** | Runtime gate: **≥ 24 MiB free** after peak load |
| **CDRAM** · Scanout (2–3 × 960×544 RGBA8) | 4 | 6 | 2 MiB per rounded display buffer |
| **CDRAM** · Scene×2, mirror, shadow, screen copy, photo staging | 8 | 12 | Depth in `USER_RW`; no marker colour target under HW visibility |
| **CDRAM** · Texture cache (models, UI/fonts, palettes) | 48 | 64 | LRU eviction with pin list for current draw & in-flight frames |
| **CDRAM** · Transient uploads & movie YUV planes | 4 | 12 | Transition overlap accounted |
| **CDRAM** · Allocator rounding & driver overhead | 4 | 6 | 256 KiB alignment |
| **CDRAM Total** | **68** | **96** | Runtime gate: **≥ 16 MiB free** after peak load |
| **Phycont** · Application reservation | 0 | 0 | Reserved only if HW AVC fallback is ever activated |

### 3.3 ELF Headroom & Link Policy
Adopted directly from prior Vita CMake ports:
- **Computed RW pin**: Pin `.init_array` at `(RX end rounded up to 64 KiB) + 256 KiB` so `vita-elf-create` import tables never collide with RW.
- **Post-build gate (`check_rx_headroom.cmake` + `check_vita_image.py`)**: Require **≥ 128 KiB** clear gap after import expansion, zero `PT_LOAD` overlaps in the converted VELF, exactly one `0x02000000` EE arena, zero `EngineUS` symbols, and `VITA_MKSFOEX_FLAGS=-d ATTRIBUTE2=12`.
- **Link flags**: `--gc-sections` (measure `-ffunction-sections -fdata-sections` A/B), `--wrap=__cxa_demangle` if referenced, `vita_create_self(... UNSAFE STRIPPED)` (strip only after `vita-elf-create` reads `sceUserMainThreadStackSize`). Keep unstripped ELF + `.map` + VELF locally.
- **Optimization & UB policy**: `-O2 -fno-strict-aliasing -fwrapv -fno-delete-null-pointer-checks -fno-fast-math -fno-trapping-math` on engine TUs (override VitaSDK's default Release `-O3` and verify in `compile_commands.json`; disable `MIKUPAN_OPTIMIZE_O3` until host ASan/UBSan is clean).

### 3.4 ILP32 Correctness Contract
Verified on target `arm-vita-eabi-g++` 15.2.0: `sizeof(void*) = sizeof(long) = sizeof(off_t) = 4`, `sizeof(long long) = sizeof(SceOff) = 8`, hard-float ARMv7-A NEON, little-endian, userland pointers ≥ `0x81000000` (bit 31 set).

| Hazard | Verified Fix | Mandatory Gate |
|---|---|---|
| `u_long` is 32-bit in newlib `<sys/types.h>` (323 lines in 57 files assume 64-bit PS2 EE width) | Target-local `-D__u_long_defined` on engine TUs + `typedef unsigned long long u_long` in `sdk/typedefs.h` (matching existing `_WIN32` LLP64 branch). Third-party libs compile without it. | Configure-time CMake check asserting no compiled SDK/3p header uses `u_long` outside `sys/types.h` & `asio`; `static_assert(sizeof(u_long) == 8)`; lane-byte fixtures for `Q_WORDDATA`, GIF tags, `TEX0`. |
| `u_long128` (`__attribute__((mode(TI)))` rejected by 32-bit ARM GCC) | Enable existing 16-byte aligned struct fallback under `#if defined(_MSC_VER) || !defined(__SIZEOF_INT128__)` (including its `u64` constructor guard). | `static_assert(sizeof == 16 && alignof == 16)` + high-half zeroing fixture. |
| Bare `unsigned long` / `long` (e.g. `gs_alpha` FIX bits 32–39) | Change `gs_alpha` declarations/definitions to `u_long`; review all 33 bare `long` declarations. | Test vector with GS `ALPHA.FIX` bit > 31. |
| Pointer ↔ `int64_t` sign extension (`asrs r1, r0, #31` on `0x81xxxxxx`) | Single inline `MikuPan_PtrToI64(p)` = `(int64_t)(uintptr_t)(p)`; clang-query / ARM AST census of every pointer-to-64-bit cast. | Contract tests with `0x81000000` / `0x81ffffff` pointers. |
| `P_INT` union (`int64_t wrk` + 32-bit pointers) | **Keep unchanged** (all 51 `.wrk` sites are writes, zero reads; shrinking to 4 bytes breaks `ENE_WRK` / 4-enemy save block layout from `4288 B` to `4224 B`). | `static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)` + exact `sizeof`/`offsetof` checks (`P_INT=8`, `MOVE_BOX=144`, `PLYR_WRK=1024`, `ENE_WRK=1072`, `acomm_add_top=872`, `4×ENE_WRK=4288`). |
| `save/mikupan_save_codec.cpp:198` rejects every `Validate` call on ILP32 | Implement explicit fixed-width PS2/desktop wire layout & transient pointer reconstruction before enabling save import/export. | Save-codec round-trip fixture with non-empty block after enemy work. |
| `sizeof(off_t) == 4` & `sector * 0x800` `int` overflow | All >2 GiB reads (ISO, `IMG_BD.BIN`, `IMG_TEX*.BIN`, movies) go through 64-bit `sceIoPread` stream (Section 5.2); fix `sector * 0x800` to `uint64_t`. | Sentinel read test across `0x7fffffff` / `0x80000000` boundary. |
| Newlib `%zu` literal print | Audit direct `printf`-family calls (`spdlog` formatter unaffected). | Grep check in Spike 1. |

---

## 4. CPU Budget: Skinning, Audio & FMV Video (D4)

Target clocks forced at boot: **444 MHz ARM / 222 MHz Bus / 222 MHz GPU / 166 MHz Xbar** (recorded in every receipt). Thread layout: Core 0 main simulation + GXM submit; Core 1 IOP timers/audio; Core 2 bounded I/O & movie decode (explicit stack sizes on Vita threads).

### 4.1 CPU Skinning (`sgsu.cpp`)
1. **Stage 1 (Baseline / Oracle)**: Disable GPU skinning (`MikuPan_SetGpuSkinningEnabled(false)`), run existing scalar path unchanged, collect vertex/type census in Spike 1.
2. **Stage 2 (Low-risk CPU win, always)**: Hoist `MikuPan_GetHostPointer` out of hot loops where packet contiguity is proven; write to cached scratch then one bulk copy into the mapped ring.
3. **Stage 3 (Conditional NEON)**: If skinning p95 exceeds **4 ms** in the heaviest room/ghost scene, add a NEON kernel for Type 2 & Type 3 (64-vertex cached blocks), gated by ≤ 0.25 screen-pixel max error, identical finder hits, and lower p95/p99 under identical clocks.
4. **Stage 4 (Last resort only)**: Plain Type 2 two-bone uniform GPU skinning only if Stage 3 misses 4 ms and census shows Type 2 dominates.

### 4.2 Audio (`libsd.cpp`, `voice.cpp`, `movie.cpp`)
1. **Stage 1 (Baseline)**: Keep upstream SDL3 audio unchanged (`VITAAUD` driver, 48 kHz); measure audio thread CPU at 8, 24, and 48 voices (upstream creates up to 48 bound + 48 pitch resampler streams).
2. **Stage 2 (Conditional custom mixer)**: If audio exceeds **15% of one core** at 24 voices or suffers any underrun in a 10-minute fight+movie loop, replace the output half of `voice.cpp` with **one SDL3 callback stream** fed by a custom mixer using **4-tap SPU2 Gaussian interpolation** (32-bit accumulation + clamp), preserving ADPCM, ADSR, looping, NAX, and IRQA; mix movie PCM once.
3. **Stage 3 (Last resort)**: Replace only the final drain with a dedicated `sceAudioOut` thread (48 kHz stereo S16, 1,024-sample / 21.33 ms grains) if the single SDL3 stream still misses deadlines.

### 4.3 MPEG-2 / PSS Movies (`mikupan_video_decoder.cpp`)
Installed VitaSDK `libavcodec.a` (63.1.102) omits `mpeg1video`, `mpeg2video`, `mpegvideo` parser, and `mpegps` demuxer.
- **Primary**: `tools/build-ffmpeg-vita.sh` cross-builds a **project-private static FFmpeg n8.1** (`--enable-cross-compile --arch=arm --cpu=cortex-a9 --enable-neon --disable-everything`, enabling only `mpeg1video`, `mpeg2video`, `mpegvideo` parser, `mpegps`/`mpegvideo` demuxers, custom AVIO, and baseline `swscale` for Spike 1 link parity).
- **Presentation (Spike 4)**: Drop runtime `sws_scale` in favour of copying Y/U/V planes (~430 KB vs 1.15 MB RGBA8 at `640×448`) into a `YUV420P3` GXM texture with BT.601 limited-range hardware/shader conversion.
- **Fallbacks**: (A) Installed `libmpeg2` (67 KiB `.text`, ARM MC) + minimal MPEG-PS demuxer if FFmpeg RX cost is excessive; (B) optional PC transcode to H.264 MP4 + `sceAvPlayer` if 444 MHz software decode cannot hold source frame rate.

---

## 5. Storage, Baking, Suspend, Saves, UI & Controls (D5)

### 5.1 Texture Baking & Format Rollout
The data kit bakes `IMG_TEX_EU.BIN` on the PC. The following phases describe the original rollout plan (Vita card throughput ~3.2–3.8 MB/s + high peak RAM during PS2 GS simulation).
- **Phase A (Bring-up, Spikes 1–3)**: Read stock PC-generated v4 `IMG_TEX.BIN` (RGBA8) via our 64-bit stream. Isolates renderer bring-up from cooker bugs.
- **Phase B (original proposal)**: Single self-contained PC-cooked **`IMG_TEX_VITA.BIN`** (`tools/cook/`), preserving v4 header, directories, overrides, probes, stamps, and source fingerprint (mismatched pack rejected loudly), replacing pixel payloads with per-texture format tags:
  1. `RGBA8`: UI, fonts, tiny textures, or textures failing quality threshold.
  2. `P8_ABGR` (64-byte aligned 256-entry RGBA palette, 1 B/texel lossless for PS2 CLUTs when ≤ 256 unique RGBA colours across all mip levels). **Gated by Spike 2 hardware fixture** (bilinear filtering across palette indices, mips, alpha, swizzle); falls through to BC1/BC3 if hardware filtering misbehaves.
  3. Swizzled `BC1` (opaque > 256 colours, 8 B / 4×4 block) via `sceGxmTextureInitSwizzled` ONLY (prior hardware tests proved linear BC fails with `0x805B0009`).
  4. Swizzled `BC3` / DXT5 (smooth alpha > 256 colours, 16 B / 4×4 block).

### 5.2 Data Paths, 64-bit I/O & PS-Button Suspend (`ENODEV`)
The standard installation keeps `IMG_HD.BIN`, `IMG_BD.BIN`, `IMG_TEX_EU.BIN` and the five EU movie directories under `ux0:data/MikuPan/`. Japanese voices also use `undub/` and `IMG_TEX_EU_UNDUB.BIN`. See the [data kit](../tools/vita_data/README.md) for preparation instructions. Application assets live in `app0:resources/` and `app0:shaders/`. All 8 desktop file dialogs (7 open + 1 save) are replaced by fixed `ux0:data/MikuPan/` discovery and an actionable RmlUi missing-data page.

**Two-layer suspend & 64-bit I/O** (verified that `libSDL3.a` on Vita emits **no** suspend/resume lifecycle events and newlib `_lseek_r` calls 32-bit `sceIoLseek32`):
1. **Layer 1 — Explicit 64-bit positional stream + Power Callback**:
   - `vita/platform/io_stream.cpp` implements an `SDL_IOStream` over `sceIoOpen` + `sceIoPread` (64-bit `SceOff`) routed via `LINKER:--wrap=SDL_IOFromFile` for read-mode opens (covering ISO, `IMG_BD.BIN`, movies/AVIO) and used directly by the baked-pack reader. Because `sceIoPread` passes the offset on every call, kernel FDs carry no cursor state and `AVIOContext` read-ahead recovers cleanly.
   - `vita/platform/power_cb.cpp` registers `scePowerRegisterCallback` on a lightweight `sceKernelDelayThreadCB` thread. On suspend: pause admissions, decode, and audio producers; mark GPU generations stale. On resume: reopen registered handles, verify size/mtime, reset pacing/gyro, flush stale visibility banks and audio queues.
2. **Layer 2 — Read-only `--wrap` safety net**:
   - `vita/platform/io_wrap.c` wraps `sceIoOpen`, `sceIoClose`, `sceIoRead`, `sceIoPread`, `sceIoLseek`, `sceIoLseek32` for newlib/libstdc++ read-only descriptors (tracks 64-bit offset, reopens without `O_TRUNC`/`O_CREAT`, seeks, retries once on `ENODEV`, logs reopen count).
   - **Never silently reopens writable descriptors**: failed writes return their error so atomic save transactions restart cleanly from source data and log sinks reopen in append mode.

### 5.3 Atomic Saves
One helper (`MikuPan_AtomicWriteFile`): write `name.tmp` + flush/fsync + close, preserve previous valid generation (`name.bak` or alternating checksummed manifest), publish `name`, call and check `sceIoSync("ux0:", 0)`, then remove `.bak`. Loader falls back to `.bak` on missing/corrupt primary.

### 5.4 SDL3 Window, ImGui/RmlUi Split & Controls
- **SDL3 initialization**: Call `SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_AUDIO | SDL_INIT_SENSOR)` and create one `960×544` window. Verified via `nm libSDL3.a` that `SDL_vitavideo.c.obj` does not touch GXM or `sceDisplaySetFrameBuf`, touch input (`SDL_vitatouch.c.obj`) requires `SDL_INIT_VIDEO`, and 58 kept engine call sites use window/display queries. **Forbidden imports** (enforced post-link): `SDL_CreateRenderer`, `SDL_GetWindowSurface`, `SDL_ShowSimpleMessageBox`, `SDL_StartTextInput`.
- **ImGui / RmlUi decoupling**: Upstream keeps ~122 engine/settings functions inside ImGui TUs (92 in `mikupan_ui_settings.cpp`).
  1. `vita/ui/ui_lifecycle_vita.cpp` replaces `mikupan_ui_c.cpp` and `mikupan_ui.cpp` (RmlUi lifecycle only; `MikuPan_DrawUi` is a no-op).
  2. For Spike 1, keep settings TUs behind a generated `vita/stubs/imgui_stub.c` (`tools/gen_imgui_stub.py`, with hand-written static 960×544 `igGetIO_Nil` and `igGetStyle` + call counters), linked identically into the ASan/UBSan host null build.
  3. Post-Spike 1 cleanup: extract settings accessors out of `mikupan_ui_settings.cpp` so ImGui TUs leave the build entirely.
- **Controls**: 1:1 mapping for sticks, D-pad, face buttons, L/R, Start/Select; L raises/toggles Camera Obscura, R fires on rising edge, right stick + optional calibrated gyro (`SceMotion`) aims, D-pad L/R switches film in finder; L2/R2/L3/R3 mapped to optional rear-touch quadrants (or front-touch corners) via `mikupan.ini`, with zero rear-touch dependency for normal combat/shooting. Clear held state on suspend/focus loss.

---

## 6. Verification, Diagnostics & Spike Roadmap (D6)

### 6.1 Bring-up Diagnostics & Console Discipline
- **Startup markers** (synced to `ux0:data/MikuPan/logs/boot.log` + mirrored to `PrincessLog`): `boot`, `main_entry`, `startup`, `sysmodule`, `io_wrap`, `mem` (logs free user/CDRAM/phycont + heap), `ilp32_tests`, `sdl_init`, `gpu_init`, `shaders`, `fs_probe`, `engine_start`, `first_tick`, `frame`, `swap`.
- **Watchdog thread**: Runs only when `ux0:data/MikuPan/run_diag.flag` exists, so normal play does not write to the memory card every 2 s. Starts before SDL/GXM with its own `sceIo` descriptor; updates `ux0:data/MikuPan/logs/watchdog.txt` every 2 s and logs `stall after <marker>` after 10 s without progress (disarmed cleanly during intentional waits/suspend).
- **`startup.txt`**: Read via `sceIo` before SDL/GXM (`gpu=null|gxm`, `ilp32_tests=1`, `heap_mb`, `frames=<n>`, `census=1`, `audio=0|1`, `msaa`, `scale`).
- **Hardware etiquette**: Reserve the shared console slot (`CONSOLE-SHARED-SLOT.md`) before any device action, restore/read-back owner state afterward, never reboot with USB plugged in, never trust Vita3K for timing, visibility buffers, P8/BC rendering, card I/O, or suspend.

### 6.2 Spike 1 — Representative Full-Engine Null Build, Boot & CPU Truth
The original [Spike 1 measurements](S1-RESULTS.md) predate the EU-only port. The checks below apply to the current EU build.

**Goal**: Link the real EU engine + real RmlUi + real private FFmpeg + SDL3 video + standalone GXM boot presenter against `mikupan_gpu_null.cpp`, prove ELF/BSS/RX/ILP32/suspend health, and measure real 444 MHz CPU tick cost.

**Exit Gates**:
- **Lane H (Host + Toolchain — no game data, no hardware)**:
  - `H1`: 280/280 retained engine TUs compile with `arm-vita-eabi-g++` using only the initial fork patches (`mikupan_sources.cmake`, `typedefs.h` ILP32/`mode(TI)`, `MIKUPAN_SINGLE_REGION` + host registry).
  - `H2`: RmlUi 6.2, cglm, spdlog, inipp, and private FFmpeg n8.1 (`mpeg1video`/`mpeg2video`/`mpegvideo`/`mpegps`) cross-build cleanly; `compile_commands.json` confirms `-O2 -fno-strict-aliasing -fwrapv`.
  - `H3`: The EU ELF links with zero undefined symbols. SELF and VPK packaging succeeds. Check for one `0x02000000` EE arena and zero forbidden SDL display or renderer imports.
  - `H4`: **BSS ≤ 45 MiB**, loaded **RX+RO ≤ 10 MiB** (hard stop 20 MiB), **RX-to-RW headroom ≥ 128 KiB**, zero `PT_LOAD` overlap in VELF.
  - `H5`: ILP32 contract tests (`Q_WORDDATA` lanes, `P_INT` / `ENE_WRK` / 4-enemy save block offsets, high-bit `0x81xxxxxx` pointers, `gs_alpha` FIX bits, 64-bit offsets) pass on host/cross-asserts + full ARM pointer-cast census completed.
  - `H6`: Host null build (with identical `imgui_stub.c`) reaches missing-data state and exits cleanly under ASan + UBSan.
  - `H7`: Synthetic MPEG-2 program stream decodes cleanly using the private FFmpeg configure flags.
- **Lane V (Reserved Vita — no game data)**:
  - `V1`: Three cold launches reach missing-data state within 10 s of `main_entry` with zero crash dumps.
  - `V2`: `mem` log confirms ≥ 100 MiB free main (after BSS + 128 MiB heap + presenter) and ≥ 100 MiB free CDRAM; clocks verified at `444/222/222/166 MHz`.
  - `V3`: ILP32 contract tests pass on live `0x81xxxxxx` addresses.
  - `V4`: SDL video + gamepad + audio + sensor init cleanly; pad exit, touch, and motion events logged.
  - `V5`: `boot_presenter.cpp` presents the CPU-filled orientation fixture right-side-up for 300 flips with zero GXM errors and logged pool deltas (`V5s`: optional 2-GXP triangle allowed pending into Spike 2).
  - `V6`: One synthetic MPEG-2 frame decodes on console with wall time logged.
  - `V7`: 120 s PS-button suspend/resume at missing-data screen succeeds (reopen count logged, presenter + pad + logging continue cleanly).
- **Lane D (Reserved Vita + user-supplied EU game data — does not block Spike 2, gates Spike 3 & frame pacing)**:
  - `D1`: Real EU `IMG_HD.BIN`/`IMG_BD.BIN` + host-baked v4 `IMG_TEX_EU.BIN` validate; message entry, unchanged sector range, overridden entry, and texture owner hashes match host pre- and post-suspend.
  - `D2–D3`: 3,600 ticks at title/attract on Null backend; log unpaced 444 MHz CPU tick p50/p95/p99 (**≤ 8 ms p99** → 60 Hz candidate; **8–16 ms** → 30 Hz two-tick display; **> 16 ms** → stop & profile).
  - `D4–D6`: Host census CSV (one scripted minute incl. photo & save: readback counts by site, skinned vertices by type, draws/targets/textures), sequential/random card MB/s, and audio smoke (`audio=1`).

### 6.3 Subsequent Spikes
- **Spike 2 (First GXM Pixels & Hardware Fixtures)**: `mikupan_gpu_gxm.cpp` for sprites + RmlUi, offline GXP toolchain verification, split-scene colour-reload test, **GXM visibility buffer hardware fixture**, **P8 & swizzled BC hardware fixtures**, and live RmlUi title screen from stock v4 pack.
- **Spike 3 (First 3D Room, Ghost & Readback Parity)**: 3D meshes (`0x2`/`0xA`/`0x12`), vertex lighting, opaque HSR vs cutout & `TONE0`/`TONE1` A/B, shadows/mirrors, Camera Obscura occlusion + two-step shutter + `effect_sub.cpp` readback parity vs desktop mode 1, and skinning optimization decision.
- **Spike 4 (Audio Stress & MPEG-2 FMVs)**: 8/24/48-voice audio benchmark (and conditional Gaussian single-stream mixer), real PSS movie decode + `YUV420P3` GPU conversion + A/V sync.
- **Spike 5 (Cooker, Save Durability & Full Suspend Soak)**: `tools/cook/` `IMG_TEX_VITA.BIN` (`P8` + swizzled `BC1`/`BC3` + `RGBA8`), `mikupan_save_codec.cpp` ILP32 wire layout, atomic saves fault injection, and mid-load/mid-movie/mid-photo suspend soak.

### 6.4 Open Items Tracked for Spike 1–2
- Licence audit of the bundled fonts under `engine/MikuPan/resources/fonts` (6.5 MiB) before distributing any VPK outside local machines.
- DualShock 2 button-pressure usage audit in pad code (Spike 1 grep).
- Float flush-to-zero behaviour differences on Vita threads for frame-comparison tolerances (Spike 3).
