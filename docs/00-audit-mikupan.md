# Technical Audit — Mikompilation/MikuPan for PS Vita

Date: 2026-12-05
Upstream audited: `https://github.com/Mikompilation/MikuPan` (shallow clone of `HEAD`)

## 1. Executive summary

**Go / very favorable feasibility.** `MikuPan` is cleanly structured for a PS Vita port:
- C/C++20 + CMake build system, zero x86/SSE/ARM64 intrinsics, zero `mmap`/`VirtualAlloc`.
- `SDL3` (`release-3.4.12`) has native VitaSDK CMake support (`SDL_PLATFORM_VITA`) for windowing, audio (`SDL_AudioStream`), gamepad, IO (`SDL_IOStream`), timers, and threads.
- **354 of ~420 `SDL_GPU` references live in a single file**: `src/mikupan/rendering/mikupan_gpu.cpp`, behind a 311-line C interface (`src/mikupan/rendering/mikupan_gpu.h`).
- **RmlUi (`6.2` + FreeType `2.13.3`)**, which drives the title, options, save/load, and setup menus, renders **100% through `MikuPan_GPU*`** (`MikuPanRmlRenderInterface` in `src/mikupan/ui/mikupan_rmlui.cpp`).
- **ImGui** (`mikupan_ui.cpp`, `mikupan_ui_save_preview.cpp`) is only a debug/overlay layer and can be compiled out on Vita initially.

## 2. Graphics & shader inventory (PowerVR SGX543 compatibility)

- **18 shader programs** total in `mikupan_shader.h`, of which **5 are debug-only** (`BOUNDING_BOX`, `NORMALS_0x12`, `NORMALS_0x2`, `CAMERA_DEBUG`, `SHADOW_BLOB`).
- Only **~11 gameplay shaders** need Cg / GLSL ES2 ports (legacy GLSL sources are still present in `resources/shaders/` alongside the HLSL sources).
- **Zero unsupported modern pipeline features in gameplay**:
  - No compute shaders.
  - No MRT (`num_color_targets = 1` everywhere).
  - No screen-space derivatives (`ddx`/`ddy`).
  - No instancing, no `texelFetch`, no geometry shaders in gameplay (`normals_debug.geom` is debug-only).
  - Render target formats: `RGBA8`, `R8` (shadow silhouette), `D24`/`D16` depth, optional MSAA.
- **GPU skinning (`StructuredBuffer<float4>`) is optional**:
  - Only `mesh_0x2_skinned.vert.hlsl` and `mesh_0xA_skinned.vert.hlsl` use `StructuredBuffer` (`mesh_*_prepass.vert.hlsl` are unused).
  - `src/graphics/graph3d/sgsu.cpp` (`SetVUVNDataPost`) already provides a full **CPU skinning fallback** when `allow_gpu_skin == 0` (`SkinCopyLoop`, `SkinCalcLoopType2`, `SkinCalcLoopType3`).
- **GPU readbacks (must be designed carefully for SGX543)**:
  - `MikuPan_GPUDepthQueryPointVisibleWorldScreenQueued` (`src/mikupan/gameplay/mikupan_point_depth.h`): Camera Obscura occlusion tests (ghosts / furniture hints) implemented by rendering colored markers with depth test and reading back the region.
  - `MikuPan_GPUReadTextureRGBA8` (`mikupan_renderer.cpp`): Camera Obscura photo capture & album thumbnails.
  - `MikuPan_GPUReadTextureR8` (`mikupan_shadow.cpp`): shadow silhouette readback.

## 3. Four critical 32-bit / Vita traps found in code

1. **`u_long` is 32-bit on ARMv7 VitaSDK (ILP32), but assumed 64-bit (`sdk/typedefs.h`)**
   - Win64 typedefs `u_long` to `unsigned long long`; 64-bit Linux/macOS/Android-arm64 get 64-bit `u_long` from `<sys/types.h>`.
   - On VitaSDK, `<sys/types.h>` defines `u_long` as 32-bit `unsigned long`, which silently breaks `Q_WORDDATA::ul64[2]`, `sceGsTex0`, `MikuPan_GPUBlendModeFromGSAlpha(u_long)`, etc.
   - **Action**: force 64-bit `u_long` (`uint64_t`) on Vita + `static_assert(sizeof(u_long) == 8)`.
2. **`u_long128` (`__attribute__((mode(TI)))` in `sdk/typedefs.h:48`)**
   - Not supported on 32-bit ARM GCC.
   - **Action**: enable the existing MSVC 16-byte struct fallback (`struct { uint64_t lo, hi; }`) under `#if defined(_MSC_VER) || !defined(__SIZEOF_INT128__)`.
3. **Pointer ↔ `int64_t` casts with Vita's `0x81000000+` userland addresses**
   - ~673 occurrences of `int64_t`/`uint64_t`/`uintptr_t` across `src/` and `sdk/` (`mikupan_memory.cpp:108`, `sdk/typedefs.h:105` `union P_INT`, `mikupan_mesh_render.cpp:913`).
   - On 32-bit Vita, pointers have bit 31 set (`0x81xxxxxx`): `(int64_t)ptr` sign-extends unless cast through `uintptr_t`, and `P_INT::wrk` leaves upper 32 bits dirty when a pointer member is written.
   - **Action**: normalize pointer-to-int conversions through `uintptr_t` and audit `P_INT`.
4. **Dual-engine static link = 2 × 32 MB BSS (`CMakeLists.txt:469-470`, `mikupan_memory.cpp:15`)**
   - Upstream links both `MikuPanUS` and `MikuPanEU` statically into one executable, allocating `ps2_virtual_ram[32 MB]` twice (64 MB static BSS) plus duplicated code/data tables.
   - **Action**: build single-region targets on Vita (or allocate `ps2_virtual_ram` dynamically only for the active region).

## 4. Audio, FMV video, assets & build notes

- **Audio**: `SDL_OpenAudioDevice` + `SDL_AudioStream` (`sdk/sce/libsd.cpp`, `src/iop/se/voice.cpp`, `src/graphics/mov/movie.cpp`) with custom PS2 ADPCM and movie audio decoders → works via SDL3 on Vita.
- **Video FMV (MPEG-2 / PSS)**: `src/mikupan/av/mikupan_video_decoder.cpp` uses trimmed FFmpeg (`mpeg1video`/`mpeg2video` + MPEG-PS demux + `swscale` → RGBA). If CPU `sws_scale` is tight at 444 MHz, convert YUV420P → RGB in a fragment shader.
- **Texture baking (`IMG_TEX.BIN`)**: runs in a `std::thread` (`mikupan_bake.cpp`) on first boot from `IMG_HD.BIN`/`IMG_BD.BIN` or `.iso`. Validate peak RAM on Vita and allow pre-baked `IMG_TEX.BIN` transfer from PC.
- **File dialogs**: 7 calls to `SDL_ShowOpenFileDialog` / `SDL_ShowOpenFolderDialog` → replace on Vita with fixed `ux0:data/MikuPan/` discovery.
- **Release optimization**: upstream README warns of Release-build issues on PC → test `-O2 -fno-strict-aliasing -fwrapv` early on Vita.

## 5. Recommended Spike 1 plan

1. Fork/pin `Mikompilation/MikuPan` and add a VitaSDK CMake toolchain configuration (single-region US, ImGui disabled, `MIKUPAN_COMPILE_SHADERS=OFF`).
2. Fix 32-bit types/casts (`u_long`, `u_long128`, `P_INT`, `uintptr_t`) and stub `mikupan_gpu.cpp` to confirm clean compilation, link, ELF size, and boot logs on real Vita hardware.
3. Implement `mikupan_gpu_vita.cpp` on `vitaGL` incrementally:
   - Stage A: clear + 2D sprites + RmlUi menus.
   - Stage B: 3D meshes (`0x2`, `0xA`, `0x12`) with CPU skinning + lighting + fog.
   - Stage C: shadows, postprocess, mirrors, Camera Obscura depth queries & photo readback, MPEG-2 FMVs.
