cmake_minimum_required(VERSION 3.25)
project(FatalFrameVita LANGUAGES C CXX)

set(BUILD_SHARED_LIBS OFF)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# --- Configuration options ---------------------------------------------------
if(VITA)
    set(_default_platform "vita")
else()
    set(_default_platform "host")
endif()

set(MIKUPAN_PLATFORM "${_default_platform}" CACHE STRING "Target platform: vita or host")
set(MIKUPAN_REGION "EU" CACHE STRING "Vita region (EU only)")
set(MIKUPAN_GPU_BACKEND "null" CACHE STRING "GPU backend: null (Spike 1) or gxm (Spike 2+)")
set(_default_perf_profile ON)
set(_default_render_lto OFF)
if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
    set(_default_perf_profile OFF)
endif()
if(CMAKE_BUILD_TYPE STREQUAL "Release" AND MIKUPAN_PLATFORM STREQUAL "vita"
   AND MIKUPAN_GPU_BACKEND STREQUAL "gxm")
    set(_default_render_lto ON)
endif()
option(MIKUPAN_VITA_GRID_READ_DEPTH_ONLY "Do not force a depth store for read-only screen-copy grids" ON)
option(MIKUPAN_VITA_LOT4_DIAG "Aggregate native scene, temporal and CPU section counters" OFF)
option(MIKUPAN_VITA_PERF_PROFILE "Per-draw, per-sprite and per-mesh timers" ${_default_perf_profile})
# 3D Resolution is a runtime setting now: renderer.vita_render_res in
# mikupan.ini, selectable in Options. These options only pick the preset a
# fresh configuration starts with.
option(MIKUPAN_VITA_COMPACT_SCENE "Start with the compact 576x320 3D Resolution preset (same as MIKUPAN_VITA_RENDER_RES_DEFAULT=3)" OFF)
set(_default_vita_render_res 0)
if(MIKUPAN_VITA_COMPACT_SCENE)
    set(_default_vita_render_res 3)
endif()
set(MIKUPAN_VITA_RENDER_RES_DEFAULT "${_default_vita_render_res}" CACHE STRING
    "Default 3D Resolution preset for a fresh mikupan.ini: 0 native 960x544, 1 balanced 768x448, 2 performance 672x384, 3 compact 576x320")
if(NOT MIKUPAN_VITA_RENDER_RES_DEFAULT MATCHES "^[0-3]$")
    message(FATAL_ERROR "MIKUPAN_VITA_RENDER_RES_DEFAULT must be 0, 1, 2 or 3, got '${MIKUPAN_VITA_RENDER_RES_DEFAULT}'")
endif()
option(MIKUPAN_VITA_NATIVE_SCENE "Present the picture at the full 960x544 display (the GXM scene size is a runtime setting)" ON)
option(MIKUPAN_VITA_RENDER_LTO "Use VitaSDK link-time optimization for the GXM render path" ${_default_render_lto})
option(MIKUPAN_VITA_GRID_TILE_COPY "Refresh only changed tiles after an isolated parts grid" ON)
option(MIKUPAN_VITA_SHORT_MESH_VS "Use specialised vertex programs for meshes without point lights" ON)
option(MIKUPAN_VITA_MESH_REFRESH "Revalidate persistent mesh buffers after lighting changes" ON)
option(MIKUPAN_VITA_GPU_SKINNING
    "Skin 0x2/0xA character meshes in the GXM vertex stage, with the bone palette in the vertex default uniform buffer" OFF)
option(MIKUPAN_VITA_INDEX_ACTORS "Share exact weighted vertices within a character draw" OFF)
option(MIKUPAN_VITA_PACKED_PRESETS "Interleave immutable preset geometry in the GXM cache" OFF)
option(MIKUPAN_VITA_EXTEND_PRESET_RUNS "Merge adjacent preset layouts with identical render state" OFF)
option(MIKUPAN_VITA_QA "Private playthrough aids and a separate test memory card" OFF)
set(MIKUPAN_SANITIZE "" CACHE STRING "Host sanitizers, e.g. address,undefined")
set(FFV_DEPS_DIR "$ENV{HOME}/vita-j0/fatal-frame/deps" CACHE PATH "Out-of-tree pinned dependency cache")
set(MIKUPAN_VITA_LIVEAREA_DIR "$ENV{HOME}/vita-j0/fatal-frame/livearea" CACHE PATH "Out-of-tree LiveArea art, under eu/")
set(MIKUPAN_RW_PIN "0x819C0000" CACHE STRING "Explicit .init_array start address for Vita ELF (RX end + >=256 KiB)")

if(NOT MIKUPAN_REGION STREQUAL "EU")
    message(FATAL_ERROR "Project Zero EU only: MIKUPAN_REGION must be EU, got '${MIKUPAN_REGION}'")
endif()

set(PORT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
if(EXISTS "${PORT_ROOT}/cmake/mikupan_sources.cmake")
    set(UPSTREAM_ROOT "${PORT_ROOT}")
else()
    set(UPSTREAM_ROOT "${PORT_ROOT}/engine/MikuPan")
endif()

if(NOT EXISTS "${UPSTREAM_ROOT}/cmake/mikupan_sources.cmake")
    message(FATAL_ERROR "Missing ${UPSTREAM_ROOT}/cmake/mikupan_sources.cmake.")
endif()

# --- Configure-time u_long SDK safety guard (Vita) ---------------------------
if(MIKUPAN_PLATFORM STREQUAL "vita")
    if(NOT DEFINED ENV{VITASDK})
        set(VITASDK_DIR "$ENV{HOME}/vitasdk")
    else()
        set(VITASDK_DIR "$ENV{VITASDK}")
    endif()
    # Assertions and logging can embed __FILE__ even in stripped executables.
    # Keep paths useful to maintainers without exporting the builder's home.
    file(REAL_PATH "${PORT_ROOT}" _source_root)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        add_compile_options(
            "-ffile-prefix-map=${_source_root}=."
            "-ffile-prefix-map=${CMAKE_BINARY_DIR}=build"
            "-ffile-prefix-map=${FFV_DEPS_DIR}=deps"
            "-ffile-prefix-map=${VITASDK_DIR}=vitasdk")
    endif()
    execute_process(
        COMMAND grep -rnw u_long "${VITASDK_DIR}/arm-vita-eabi/include"
        OUTPUT_VARIABLE _ulong_hits
        ERROR_QUIET
        RESULT_VARIABLE _ulong_rc
    )
    if(_ulong_rc EQUAL 0)
        string(REPLACE "\n" ";" _ulong_lines "${_ulong_hits}")
        foreach(_line IN LISTS _ulong_lines)
            if(_line AND NOT _line MATCHES "sys/types\\.h" AND NOT _line MATCHES "asio")
                message(FATAL_ERROR "Unexpected u_long in VitaSDK header (breaks -D__u_long_defined contract): ${_line}")
            endif()
        endforeach()
    endif()
    message(STATUS "VitaSDK u_long header guard PASS")
endif()

# --- Pinned third-party dependencies (from FFV_DEPS_DIR) ---------------------
foreach(_dep IN ITEMS rmlui cglm spdlog inipp cimgui)
    if(NOT EXISTS "${FFV_DEPS_DIR}/${_dep}")
        message(FATAL_ERROR "Missing dependency '${_dep}' in ${FFV_DEPS_DIR}. Run tools/fetch-vita-deps.sh first.")
    endif()
endforeach()

find_package(ZLIB REQUIRED)
find_package(Freetype REQUIRED)
if(MIKUPAN_PLATFORM STREQUAL "vita")
    set_property(TARGET Freetype::Freetype APPEND PROPERTY INTERFACE_LINK_LIBRARIES png bz2 z)
endif()

if(MIKUPAN_PLATFORM STREQUAL "vita")
    list(PREPEND CMAKE_PREFIX_PATH "${VITASDK_DIR}/arm-vita-eabi")
    find_package(SDL3 REQUIRED CONFIG)
    set(FFV_SDL3_TARGET SDL3::SDL3-static)

    set(FFV_FFMPEG_PREFIX "${FFV_DEPS_DIR}/ffmpeg-vita" CACHE PATH "Private cross-built FFmpeg n8.1 prefix")
    if(NOT EXISTS "${FFV_FFMPEG_PREFIX}/lib/libavcodec.a")
        message(FATAL_ERROR "Missing private Vita FFmpeg at ${FFV_FFMPEG_PREFIX}. Run tools/build-ffmpeg-vita.sh first.")
    endif()
    set(FFV_FFMPEG_INCLUDE_DIRS "${FFV_FFMPEG_PREFIX}/include")
    set(FFV_FFMPEG_LIBS
        "${FFV_FFMPEG_PREFIX}/lib/libavformat.a"
        "${FFV_FFMPEG_PREFIX}/lib/libavcodec.a"
        "${FFV_FFMPEG_PREFIX}/lib/libswscale.a"
        "${FFV_FFMPEG_PREFIX}/lib/libavutil.a"
    )
else()
    if(APPLE AND EXISTS "/opt/homebrew")
        list(APPEND CMAKE_PREFIX_PATH "/opt/homebrew" "/opt/homebrew/opt/sdl3" "/opt/homebrew/opt/ffmpeg" "/opt/homebrew/opt/freetype")
    endif()
    find_package(SDL3 REQUIRED CONFIG)
    set(FFV_SDL3_TARGET SDL3::SDL3)
    find_path(FFV_FFMPEG_INCLUDE_DIR libavcodec/avcodec.h REQUIRED)
    find_library(FFV_AVFORMAT_LIB avformat REQUIRED)
    find_library(FFV_AVCODEC_LIB avcodec REQUIRED)
    find_library(FFV_SWSCALE_LIB swscale REQUIRED)
    find_library(FFV_AVUTIL_LIB avutil REQUIRED)
    set(FFV_FFMPEG_INCLUDE_DIRS "${FFV_FFMPEG_INCLUDE_DIR}")
    set(FFV_FFMPEG_LIBS "${FFV_AVFORMAT_LIB}" "${FFV_AVCODEC_LIB}" "${FFV_SWSCALE_LIB}" "${FFV_AVUTIL_LIB}")
endif()

# cglm
set(CGLM_SHARED OFF CACHE BOOL "" FORCE)
set(CGLM_STATIC ON CACHE BOOL "" FORCE)
set(CGLM_USE_TEST OFF CACHE BOOL "" FORCE)
add_subdirectory("${FFV_DEPS_DIR}/cglm" "${CMAKE_BINARY_DIR}/deps/cglm" EXCLUDE_FROM_ALL)

# spdlog
set(SPDLOG_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SPDLOG_FWRITE_UNLOCKED OFF CACHE BOOL "" FORCE)
add_subdirectory("${FFV_DEPS_DIR}/spdlog" "${CMAKE_BINARY_DIR}/deps/spdlog" EXCLUDE_FROM_ALL)
if(MIKUPAN_PLATFORM STREQUAL "vita")
    target_compile_definitions(spdlog PRIVATE _GNU_SOURCE)
endif()

# inipp (header-only)
add_library(inipp_iface INTERFACE)
target_include_directories(inipp_iface INTERFACE "${FFV_DEPS_DIR}/inipp/inipp")

# RmlUi 6.2 (linked against Freetype::Freetype)
set(RMLUI_FONT_ENGINE "freetype" CACHE STRING "" FORCE)
set(RMLUI_SAMPLES OFF CACHE BOOL "" FORCE)
set(RMLUI_TESTS OFF CACHE BOOL "" FORCE)
set(RMLUI_LUA_BINDINGS OFF CACHE BOOL "" FORCE)
set(RMLUI_LOTTIE_PLUGIN OFF CACHE BOOL "" FORCE)
set(RMLUI_SVG_PLUGIN OFF CACHE BOOL "" FORCE)
set(RMLUI_HARFBUZZ_SAMPLE OFF CACHE BOOL "" FORCE)
set(RMLUI_PRECOMPILED_HEADERS OFF CACHE BOOL "" FORCE)
add_subdirectory("${FFV_DEPS_DIR}/rmlui" "${CMAKE_BINARY_DIR}/deps/rmlui" EXCLUDE_FROM_ALL)

# Header-only ImGui/cimgui include interface (ZERO cimgui library compiled!)
add_library(cimgui_headers INTERFACE)
target_include_directories(cimgui_headers INTERFACE
    "${FFV_DEPS_DIR}/cimgui"
    "${FFV_DEPS_DIR}/cimgui/imgui"
)

# Generate imgui_stub.c from cimgui.h
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GENERATED_DIR}")
set(IMGUI_STUB_C "${GENERATED_DIR}/imgui_stub.c")
add_custom_command(
    OUTPUT "${IMGUI_STUB_C}"
    COMMAND "${Python3_EXECUTABLE}" "${PORT_ROOT}/tools/gen_imgui_stub.py"
            --cimgui-h "${FFV_DEPS_DIR}/cimgui/cimgui.h"
            --out "${IMGUI_STUB_C}"
    DEPENDS "${PORT_ROOT}/tools/gen_imgui_stub.py" "${FFV_DEPS_DIR}/cimgui/cimgui.h"
    COMMENT "Generating cimgui stub C source"
)
add_library(vita_imgui_stub STATIC "${IMGUI_STUB_C}")
target_link_libraries(vita_imgui_stub PRIVATE cimgui_headers)
target_compile_options(vita_imgui_stub PRIVATE -ffunction-sections -fdata-sections -O2)

# --- Build version header ----------------------------------------------------
set(MIKUPAN_VERSION_HEADER "${GENERATED_DIR}/mikupan_version.h")
set(MIKUPAN_VITA_VERSION_FILE "" CACHE FILEPATH "Optional version header from the matching Vita source archive")
if(MIKUPAN_VITA_VERSION_FILE)
    add_custom_target(mikupan_version
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${MIKUPAN_VITA_VERSION_FILE}" "${MIKUPAN_VERSION_HEADER}"
        BYPRODUCTS "${MIKUPAN_VERSION_HEADER}"
        VERBATIM)
else()
    add_custom_target(mikupan_version
        COMMAND ${CMAKE_COMMAND}
            -DSRC=${UPSTREAM_ROOT}/cmake/mikupan_version.h.in
            -DDST=${MIKUPAN_VERSION_HEADER}
            -DGIT_DIR=${UPSTREAM_ROOT}
            -P ${UPSTREAM_ROOT}/cmake/GenerateVersion.cmake
        BYPRODUCTS "${MIKUPAN_VERSION_HEADER}"
        COMMENT "Generating mikupan_version.h"
        VERBATIM)
endif()

# --- Shared source list (filtered for Vita/Null) -----------------------------
include("${UPSTREAM_ROOT}/cmake/mikupan_sources.cmake")

set(EXCLUDED_UPSTREAM_FILES
    "src/mikupan/rendering/mikupan_gpu.cpp"
    "src/mikupan/rendering/mikupan_shader.cpp"
    "src/mikupan/ui/mikupan_ui.cpp"
    "src/mikupan/ui/mikupan_ui_c.cpp"
    "src/mikupan/ui/mikupan_ui_save_preview.cpp"
    "src/mikupan/ui/mikupan_ui_saves.cpp"
    "src/mikupan/ui/mikupan_framegraph.cpp"
    "src/mikupan/bake/mikupan_bake.cpp"
)

set(ENGINE_SOURCES)
set(ENGINE_LEGACY_CXX_SOURCES)
foreach(_src IN LISTS MIKUPAN_SOURCES)
    if(NOT _src MATCHES "^(src|sdk)/.*\\.cpp$")
        continue()
    endif()
    if(_src IN_LIST EXCLUDED_UPSTREAM_FILES)
        continue()
    endif()
    set(_abs "${UPSTREAM_ROOT}/${_src}")
    list(APPEND ENGINE_SOURCES "${_abs}")
    if(NOT _src IN_LIST MIKUPAN_NATIVE_CXX_SOURCES)
        list(APPEND ENGINE_LEGACY_CXX_SOURCES "${_abs}")
    endif()
endforeach()

# Region data headers staging
set(REGION_DATA_DIR "${UPSTREAM_ROOT}/src/data_eu")
set(DATA_INCLUDE_DIR "${GENERATED_DIR}/EU/data_include")
file(MAKE_DIRECTORY "${DATA_INCLUDE_DIR}/data")
file(GLOB_RECURSE _data_headers CONFIGURE_DEPENDS "${REGION_DATA_DIR}/*.h")
set(_data_outputs)
foreach(_hdr IN LISTS _data_headers)
    file(RELATIVE_PATH _rel "${REGION_DATA_DIR}" "${_hdr}")
    set(_out "${DATA_INCLUDE_DIR}/data/${_rel}")
    get_filename_component(_dir "${_out}" DIRECTORY)
    add_custom_command(
        OUTPUT "${_out}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_hdr}" "${_out}"
        DEPENDS "${_hdr}"
        VERBATIM
    )
    list(APPEND _data_outputs "${_out}")
endforeach()
add_custom_target(engine_data_headers DEPENDS ${_data_outputs})

# --- Engine static library (single region) -----------------------------------
set(ENGINE_LIB "MikuPanEU")
if(MIKUPAN_PLATFORM STREQUAL "vita" AND MIKUPAN_GPU_BACKEND STREQUAL "gxm")
    set(FFV_GPU_BACKEND_SRC "${CMAKE_CURRENT_SOURCE_DIR}/gpu_gxm/mikupan_gpu_gxm.cpp")
    if(MIKUPAN_VITA_GRID_READ_DEPTH_ONLY)
        set_property(SOURCE "${FFV_GPU_BACKEND_SRC}" APPEND PROPERTY COMPILE_DEFINITIONS MIKUPAN_VITA_GRID_READ_DEPTH_ONLY=1)
    endif()
    if(NOT MIKUPAN_VITA_SHORT_MESH_VS)
        set_property(SOURCE "${FFV_GPU_BACKEND_SRC}" APPEND PROPERTY COMPILE_DEFINITIONS MIKUPAN_VITA_BASE_MESH_VS=1)
    endif()
    if(NOT MIKUPAN_VITA_NATIVE_SCENE)
        message(FATAL_ERROR "MIKUPAN_VITA_NATIVE_SCENE=OFF is no longer supported: the picture is always fitted to the 960x544 display. Lower the 3D Resolution at runtime instead.")
    endif()
else()
    set(FFV_GPU_BACKEND_SRC "${CMAKE_CURRENT_SOURCE_DIR}/gpu_null/mikupan_gpu_null.cpp")
endif()
add_library(${ENGINE_LIB} STATIC
    ${ENGINE_SOURCES}
    "${UPSTREAM_ROOT}/src/mikupan/io/mikupan_compact.cpp"
    "${UPSTREAM_ROOT}/src/mikupan/io/mikupan_movies.cpp"
    "${UPSTREAM_ROOT}/src/mikupan/host/engine.cpp"
    "${FFV_GPU_BACKEND_SRC}"
    "${CMAKE_CURRENT_SOURCE_DIR}/ui/ui_lifecycle_vita.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/stubs/bake_stub.cpp"
)
add_dependencies(${ENGINE_LIB} mikupan_version engine_data_headers)

if(MIKUPAN_PLATFORM STREQUAL "vita" AND MIKUPAN_GPU_BACKEND STREQUAL "gxm")
    # Keep one shader inventory for generation, dependency tracking and VPK exclusion.
    set(_audit_script "${PORT_ROOT}/tools/audit_vita_release.py")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_audit_script}")
    execute_process(COMMAND "${Python3_EXECUTABLE}" -B "${_audit_script}" --list-embedded-shaders
        OUTPUT_VARIABLE _embedded_gxp OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    list(TRANSFORM _embedded_gxp PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/shaders/")
    set(_embedded_inc "${GENERATED_DIR}/embedded_gxp_shaders.inc")
    add_custom_command(OUTPUT "${_embedded_inc}"
        COMMAND "${Python3_EXECUTABLE}" -B "${_audit_script}" --root "${PORT_ROOT}"
                --embed-shaders "${_embedded_inc}"
        DEPENDS "${_audit_script}" ${_embedded_gxp}
        VERBATIM)
    target_sources(${ENGINE_LIB} PRIVATE "${_embedded_inc}")

    # Embed Simplified Chinese UI catalog and subsetted OFL font in eboot.bin
    # so the VPK retains the exact 102-entry inventory required by v1.1.x updaters.
    set(_embedded_cn_inc "${GENERATED_DIR}/embedded_chinese_ui.inc")
    set(_embedded_cn_inputs
        "${UPSTREAM_ROOT}/resources/lang/zh-Hans.po"
        "${UPSTREAM_ROOT}/resources/fonts/LXGWWenKai-Medium-Subset.ttf")
    add_custom_command(OUTPUT "${_embedded_cn_inc}"
        COMMAND "${Python3_EXECUTABLE}" -B "${_audit_script}" --root "${PORT_ROOT}"
                --embed-chinese-ui "${_embedded_cn_inc}"
        DEPENDS "${_audit_script}" ${_embedded_cn_inputs}
        VERBATIM)
    target_sources(${ENGINE_LIB} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/platform/vita_embedded_chinese.cpp"
        "${_embedded_cn_inc}")
    target_compile_definitions(${ENGINE_LIB} PRIVATE MIKUPAN_VITA_EMBEDDED_CHINESE_UI=1)

    # Presentation always fits the picture into the 960x544 display, whatever
    # size the 3D scene is rendered at. mikupan_utils.cpp needs the flag for
    # its half-pixel rounding case in MikuPan_ConvertScreenToNDCCoord, which
    # only exists when it is set, so define it for the whole library rather
    # than for one source.
    target_compile_definitions(${ENGINE_LIB} PUBLIC MIKUPAN_VITA_NATIVE_SCENE=1)
    target_compile_definitions(${ENGINE_LIB} PUBLIC MIKUPAN_VITA_RENDER_RES_DEFAULT=${MIKUPAN_VITA_RENDER_RES_DEFAULT})
    if(MIKUPAN_VITA_GPU_SKINNING)
        target_compile_definitions(${ENGINE_LIB} PUBLIC MIKUPAN_VITA_GPU_SKINNING=1)
    endif()
endif()

set_source_files_properties(${ENGINE_LEGACY_CXX_SOURCES} PROPERTIES
    COMPILE_OPTIONS "-fpermissive;-Wno-narrowing;-Wno-write-strings;-fms-extensions"
)

target_compile_definitions(${ENGINE_LIB} PRIVATE
    MIKUPAN_NAMESPACE=EngineEU
    MIKUPAN_ENGINE_FACTORY=GetEuEngine
    MIKUPAN_SINGLE_REGION_EU=1
    BUILD_EU_VERSION=1
    MIKUPAN_NO_SDL_GPU=1
    MIKUPAN_BOUNDED_MESH_SCRATCH=1
    $<$<BOOL:${MIKUPAN_VITA_PERF_PROFILE}>:MIKUPAN_VITA_PERF_PROFILE=1>
    SDL_MAIN_NOIMPL=1
)

if(MIKUPAN_PLATFORM STREQUAL "vita")
    target_compile_definitions(${ENGINE_LIB} PRIVATE __u_long_defined)
    # Override VitaSDK Release -O3 with frozen safe optimization policy.
    # -fsigned-char: PS2 MIPS EE and x86_64 hosts compile plain `char` as
    # signed; ARM defaults to unsigned, which changes engine codegen for
    # the many PS2-era `char` fields and comparisons.
    target_compile_options(${ENGINE_LIB} PRIVATE
        -fsigned-char
        -O2 -fno-strict-aliasing -fwrapv -fno-delete-null-pointer-checks
        -fno-fast-math -ffp-contract=off -fno-trapping-math
        -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
        -Wno-unused-parameter -Wno-sign-compare
    )
else()
    target_compile_options(${ENGINE_LIB} PRIVATE
        -O1 -g -fno-strict-aliasing -fwrapv -fno-fast-math -ffp-contract=off -fno-trapping-math
        -Wno-unused-parameter -Wno-sign-compare
    )
endif()

target_include_directories(${ENGINE_LIB} PRIVATE
    "${DATA_INCLUDE_DIR}"
    "${UPSTREAM_ROOT}/sdk"
    "${UPSTREAM_ROOT}/src"
    "${UPSTREAM_ROOT}/src/iop"
    "${UPSTREAM_ROOT}/extern"
    "${GENERATED_DIR}"
    "${FFV_FFMPEG_INCLUDE_DIRS}"
)

find_library(FFV_ZSTD_LIBRARY NAMES zstd REQUIRED)
target_compile_definitions(${ENGINE_LIB} PUBLIC MIKUPAN_COMPACT_DATA=1)
target_link_libraries(${ENGINE_LIB} PRIVATE
    ${FFV_ZSTD_LIBRARY}
    ZLIB::ZLIB
    RmlUi::RmlUi
    cimgui_headers
    ${FFV_SDL3_TARGET}
    spdlog::spdlog
    cglm
    ${FFV_FFMPEG_LIBS}
    inipp_iface
    vita_imgui_stub
)

# --- Executable (Vita or Host-Null) ------------------------------------------
set(HOST_EXEC_NAME "MikuPanHostNull")
if(MIKUPAN_PLATFORM STREQUAL "vita")
    set(HOST_EXEC_NAME "MikuPanVita")
endif()

add_executable(${HOST_EXEC_NAME}
    "${CMAKE_CURRENT_SOURCE_DIR}/platform/main_vita.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/platform/vita_autotest.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/platform/vita_diag.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/platform/power_cb.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/platform/io_stream.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/platform/io_wrap.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/platform/ffmpeg_probe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/gpu_gxm/boot_presenter.cpp"
    "${PORT_ROOT}/tests/ilp32/contract_tests.cpp"
    "${UPSTREAM_ROOT}/src/mikupan/host/asset_check.cpp"
    "${UPSTREAM_ROOT}/src/mikupan/io/mikupan_disc_image.cpp"
)
add_dependencies(${HOST_EXEC_NAME} mikupan_version engine_data_headers)
if(MIKUPAN_VITA_LOT4_DIAG)
    target_compile_definitions(${ENGINE_LIB} PRIVATE MIKUPAN_VITA_LOT4_DIAG=1)
    target_compile_definitions(${HOST_EXEC_NAME} PRIVATE MIKUPAN_VITA_LOT4_DIAG=1)
endif()
if(MIKUPAN_VITA_QA)
    if(NOT MIKUPAN_PLATFORM STREQUAL "vita")
        message(FATAL_ERROR "The private test preset requires the EU Vita port")
    endif()
    target_compile_definitions(${ENGINE_LIB} PRIVATE MIKUPAN_VITA_QA=1)
    target_compile_definitions(${HOST_EXEC_NAME} PRIVATE MIKUPAN_VITA_QA=1)
endif()

target_compile_definitions(${HOST_EXEC_NAME} PRIVATE
    MIKUPAN_NAMESPACE=EngineEU
    MIKUPAN_SINGLE_REGION_EU=1
    BUILD_EU_VERSION=1
    MIKUPAN_NO_SDL_GPU=1
    $<$<BOOL:${MIKUPAN_VITA_PERF_PROFILE}>:MIKUPAN_VITA_PERF_PROFILE=1>
)
if(MIKUPAN_PLATFORM STREQUAL "vita")
    target_sources(${HOST_EXEC_NAME} PRIVATE platform/vita_user_migration.cpp)
    target_compile_definitions(${HOST_EXEC_NAME} PRIVATE __u_long_defined)
    # -fsigned-char: the platform layer compiles engine headers (glob.h,
    # btl_mode.h, ...) that share the engine's plain-`char` ABI assumptions.
    target_compile_options(${HOST_EXEC_NAME} PRIVATE
        -fsigned-char
        -O2 -fno-strict-aliasing -fwrapv -fno-fast-math -ffp-contract=off -fno-trapping-math
        -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
    )
endif()

target_include_directories(${HOST_EXEC_NAME} PRIVATE
    "${DATA_INCLUDE_DIR}"
    "${UPSTREAM_ROOT}/sdk"
    "${UPSTREAM_ROOT}/src"
    "${GENERATED_DIR}"
    "${FFV_FFMPEG_INCLUDE_DIRS}"
)

target_link_libraries(${HOST_EXEC_NAME} PRIVATE
    ${ENGINE_LIB}
    vita_imgui_stub
    RmlUi::RmlUi
    ${FFV_SDL3_TARGET}
    spdlog::spdlog
    cglm
    ${FFV_FFMPEG_LIBS}
    Freetype::Freetype
    ZLIB::ZLIB
)

if(MIKUPAN_PLATFORM STREQUAL "vita")
    target_link_libraries(${HOST_EXEC_NAME} PRIVATE
        SceGxm_stub
        SceDisplay_stub
        ScePower_stub
        SceCtrl_stub
        SceMotion_stub
        SceTouch_stub
        SceAudio_stub
        SceAppUtil_stub
        SceCommonDialog_stub
        SceSysmodule_stub
        SceKernelThreadMgr_stub
        SceIofilemgr_stub
        pthread
        m
    )

    set(_vita_link_opts
        "LINKER:--gc-sections"
        "LINKER:-Map=${CMAKE_BINARY_DIR}/${HOST_EXEC_NAME}.map"
        "LINKER:--wrap=__cxa_demangle"
        "LINKER:--wrap=SDL_IOFromFile"
        "LINKER:--wrap=sceIoOpen"
        "LINKER:--wrap=sceIoClose"
        "LINKER:--wrap=sceIoRead"
        "LINKER:--wrap=sceIoPread"
        "LINKER:--wrap=sceIoLseek"
        "LINKER:--wrap=sceIoLseek32"
    )
    if(MIKUPAN_RW_PIN)
        list(APPEND _vita_link_opts "LINKER:--section-start=.init_array=${MIKUPAN_RW_PIN}")
    endif()
    target_link_options(${HOST_EXEC_NAME} PRIVATE ${_vita_link_opts})

    set(_bss_check "${PORT_ROOT}/tools/check_vita_bss.py")
    set_property(TARGET ${HOST_EXEC_NAME} APPEND PROPERTY LINK_DEPENDS "${_bss_check}")
    add_custom_command(TARGET ${HOST_EXEC_NAME} POST_BUILD
        COMMAND "${Python3_EXECUTABLE}" "${_bss_check}"
            --size "${VITASDK_DIR}/bin/arm-vita-eabi-size" "$<TARGET_FILE:${HOST_EXEC_NAME}>"
        COMMENT "Checking Vita ELF .bss budget"
        VERBATIM)

    if(MIKUPAN_GPU_BACKEND STREQUAL "gxm")
        target_compile_definitions(${HOST_EXEC_NAME} PRIVATE MIKUPAN_USE_GXM_BACKEND=1)
        target_compile_definitions(${ENGINE_LIB} PRIVATE MIKUPAN_USE_GXM_BACKEND=1)
        if(MIKUPAN_VITA_GRID_TILE_COPY)
            target_compile_definitions(${HOST_EXEC_NAME} PRIVATE MIKUPAN_VITA_GRID_TILE_COPY=1)
            target_compile_definitions(${ENGINE_LIB} PRIVATE MIKUPAN_VITA_GRID_TILE_COPY=1)
        endif()
        if(MIKUPAN_VITA_MESH_REFRESH)
            target_compile_definitions(${ENGINE_LIB} PUBLIC MIKUPAN_VITA_MESH_REFRESH=1)
            if(MIKUPAN_VITA_INDEX_ACTORS)
                target_compile_definitions(${ENGINE_LIB} PUBLIC MIKUPAN_VITA_INDEX_ACTORS=1)
            endif()
            if(MIKUPAN_VITA_PACKED_PRESETS)
                target_compile_definitions(${ENGINE_LIB} PUBLIC MIKUPAN_VITA_PACKED_PRESETS=1)
            endif()
            if(MIKUPAN_VITA_EXTEND_PRESET_RUNS)
                target_compile_definitions(${ENGINE_LIB} PUBLIC MIKUPAN_VITA_EXTEND_PRESET_RUNS=1)
            endif()
        endif()
        if(MIKUPAN_VITA_RENDER_LTO)
            # Keep link-time optimization local to the render path. Fat objects
            # retain native code for archive inspection and tools/check_vita_image.py.
            set(_render_lto_sources
                "${FFV_GPU_BACKEND_SRC}"
                "${UPSTREAM_ROOT}/sdk/sce/libvu0.cpp"
                "${UPSTREAM_ROOT}/src/mikupan/mikupan_memory.cpp"
                "${UPSTREAM_ROOT}/src/mikupan/gameplay/mikupan_graph3d_compat.cpp")
            foreach(_unit gra3d libsg sgcam sgdma sglib sglight sg_lightpool sg_skinpool sgsu sgsup shadow)
                list(APPEND _render_lto_sources "${UPSTREAM_ROOT}/src/graphics/graph3d/${_unit}.cpp")
            endforeach()
            foreach(_unit accessory mdlact mime motion)
                list(APPEND _render_lto_sources "${UPSTREAM_ROOT}/src/graphics/motion/${_unit}.cpp")
            endforeach()
            foreach(_unit baked_texture camera lighting mesh_render meshcache pipeline profiler renderer shadow sprite)
                list(APPEND _render_lto_sources "${UPSTREAM_ROOT}/src/mikupan/rendering/mikupan_${_unit}.cpp")
            endforeach()
            set_property(SOURCE ${_render_lto_sources} APPEND PROPERTY COMPILE_OPTIONS
                -flto=5 -ffat-lto-objects)
            target_link_options(${HOST_EXEC_NAME} PRIVATE
                -flto=5 -O2 -fsigned-char -fno-strict-aliasing -fwrapv
                -fno-delete-null-pointer-checks -fno-fast-math -ffp-contract=off -fno-trapping-math
                -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard)
        endif()
    endif()

    include("${VITASDK_DIR}/share/vita.cmake" REQUIRED)
    set(VITA_TITLEID "PZEROEU01")
    set(VITA_APP_NAME "Project Zero")
    set(VITA_VERSION "02.50")
    # APP_VER 02.50 is displayed as 2.5.0. Use the same version for comparisons.
    string(REGEX REPLACE "^0?([0-9]+)\\.([0-9])([0-9])$" "\\1.\\2.\\3" _port_version "${VITA_VERSION}")
    if(MIKUPAN_GPU_BACKEND STREQUAL "gxm" AND NOT MIKUPAN_VITA_QA)
        target_sources(${HOST_EXEC_NAME} PRIVATE update/package.cpp update/github.cpp update/dialog.cpp)
        target_compile_definitions(${HOST_EXEC_NAME} PRIVATE MIKUPAN_VITA_UPDATER=1
            MIKUPAN_UPDATE_VERSION="${VITA_VERSION}")
        target_compile_definitions(${ENGINE_LIB} PRIVATE MIKUPAN_VITA_UPDATER=1)
        set(FFV_UPDATE_PREFIX "${FFV_DEPS_DIR}/vita-updater" CACHE PATH
            "Private curl-mbedtls and read-only VPK dependencies for the EU updater")
        if(NOT EXISTS "${FFV_UPDATE_PREFIX}/lib/libcurl.a")
            message(FATAL_ERROR "Run tools/build-vita-updater-deps.sh before building Project Zero EU")
        endif()
        set_property(SOURCE update/github.cpp update/package.cpp APPEND PROPERTY
            INCLUDE_DIRECTORIES "${FFV_UPDATE_PREFIX}/include" "${VITASDK_DIR}/arm-vita-eabi/include/jsoncpp")
        target_link_libraries(${HOST_EXEC_NAME} PRIVATE jsoncpp
            "${FFV_UPDATE_PREFIX}/lib/libcurl.a" "${FFV_UPDATE_PREFIX}/lib/libzip.a"
            "${FFV_UPDATE_PREFIX}/lib/libmbedtls.a" "${FFV_UPDATE_PREFIX}/lib/libmbedx509.a"
            "${FFV_UPDATE_PREFIX}/lib/libmbedcrypto.a" zstd z
            SceNet_stub SceNetCtl_stub SceAppMgr_stub SceRtc_stub SceSysmodule_stub)
    endif()
    if(MIKUPAN_VITA_QA)
        string(APPEND _port_version " QA")
    endif()
    set_property(SOURCE "${UPSTREAM_ROOT}/src/mikupan/ui/mikupan_rml_title.cpp"
                 APPEND PROPERTY COMPILE_DEFINITIONS MIKUPAN_VITA_PORT_VERSION="${_port_version}")
    include(install_japanese_text.cmake)
    include(install_chinese_text.cmake)
    set(VITA_MKSFOEX_FLAGS "-d ATTRIBUTE2=12")

    set(_vpk_extra_files "")
    if(MIKUPAN_GPU_BACKEND STREQUAL "gxm")
        file(GLOB _gxp_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.gxp")
        list(REMOVE_ITEM _gxp_files ${_embedded_gxp})
        foreach(_gxp IN LISTS _gxp_files)
            get_filename_component(_gxp_name "${_gxp}" NAME)
            list(APPEND _vpk_extra_files FILE "${_gxp}" "shaders/${_gxp_name}")
        endforeach()
    endif()
    # Stage only the resources used by the port. Pass the entire directory
    # as one entry because the VitaSDK macro splits paths on spaces.
    set(_resources_src "${UPSTREAM_ROOT}/resources")
    set(_resources_stage "${CMAKE_BINARY_DIR}/vpk_stage/resources")
    file(GLOB_RECURSE _rml_resources LIST_DIRECTORIES false
        RELATIVE "${_resources_src}" CONFIGURE_DEPENDS
        "${_resources_src}/rml/*.rml" "${_resources_src}/rml/*.rcss"
        "${_resources_src}/rml/images/*")
    file(GLOB _language_resources LIST_DIRECTORIES false
        RELATIVE "${_resources_src}" CONFIGURE_DEPENDS "${_resources_src}/lang/*.po")
    # zh-Hans.po is embedded in eboot.bin on Vita to preserve v1.1.x OTA compatibility.
    list(REMOVE_ITEM _language_resources "lang/zh-Hans.po")
    set(_resource_files
        ${_rml_resources}
        ${_language_resources}
        fonts/C059-Roman.ttf
        fonts/LICENSE
        fonts/COPYING
        fonts/FONT-SOURCES.txt
        "fonts/URW Chancery L Medium Italic U.ttf"
        fonts/URW-Chancery-L-LICENSE
        fonts/URW-Chancery-L-COPYING
        mikupan.png
        title/eu/back_1.png
        title/eu/back_1_glow.png
        title/eu/back_2.png
        title/eu/back_3.png
        title/eu/title.png
        text/english_subtitles.po)

    # Recreate the stage to drop stale files and trigger a repack on edits.
    file(REMOVE_RECURSE "${_resources_stage}")
    foreach(_resource IN LISTS _resource_files)
        configure_file("${_resources_src}/${_resource}"
                       "${_resources_stage}/${_resource}" COPYONLY)
    endforeach()
    list(APPEND _vpk_extra_files FILE "${_resources_stage}" resources)

    # Optional artwork stays outside Git. Fall back to the system bubble.
    set(_livearea "${MIKUPAN_VITA_LIVEAREA_DIR}/eu")
    set(_livearea_files
        icon0.png
        livearea/contents/bg.png
        livearea/contents/startup.png
        livearea/contents/template.xml)
    set(_livearea_ok TRUE)
    foreach(_file IN LISTS _livearea_files)
        if(NOT MIKUPAN_VITA_LIVEAREA_DIR OR NOT EXISTS "${_livearea}/${_file}")
            set(_livearea_ok FALSE)
        endif()
    endforeach()
    if(_livearea_ok)
        include(refresh_livearea.cmake)
        foreach(_file IN LISTS _livearea_files)
            list(APPEND _vpk_extra_files FILE "${_livearea}/${_file}" "sce_sys/${_file}")
        endforeach()
        message(STATUS "LiveArea: ${_livearea}")
    else()
        message(STATUS "LiveArea: none (set MIKUPAN_VITA_LIVEAREA_DIR)")
    endif()

    vita_create_self(eboot.bin ${HOST_EXEC_NAME} UNSAFE STRIPPED)
    vita_create_vpk(${HOST_EXEC_NAME}.vpk ${VITA_TITLEID} eboot.bin
        VERSION ${VITA_VERSION}
        NAME "${VITA_APP_NAME}"
        ${_vpk_extra_files}
    )

    add_custom_target(check_vita_image
        COMMAND "${Python3_EXECUTABLE}" "${PORT_ROOT}/tools/check_vita_image.py"
            --elf "$<TARGET_FILE:${HOST_EXEC_NAME}>"
            --engine-lib "$<TARGET_FILE:${ENGINE_LIB}>"
            --velf "${CMAKE_BINARY_DIR}/${HOST_EXEC_NAME}.velf"
            --vpk "${CMAKE_BINARY_DIR}/${HOST_EXEC_NAME}.vpk"
            --shaders "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
            --toolchain-prefix "${VITASDK_DIR}/bin/arm-vita-eabi-"
        DEPENDS ${HOST_EXEC_NAME} ${HOST_EXEC_NAME}.vpk
        COMMENT "Checking Vita ELF/VELF/VPK Spike 1 gates"
    )
else()
    if(MIKUPAN_SANITIZE)
        # All C++ libraries sharing STL containers need matching sanitizer
        # annotations. Mixing them trips libc++ checks while loading RmlUi.
        foreach(_target IN ITEMS ${ENGINE_LIB} ${HOST_EXEC_NAME} rmlui_core rmlui_debugger spdlog)
            if(TARGET ${_target})
                target_compile_options(${_target} PRIVATE "-fsanitize=${MIKUPAN_SANITIZE}" -fno-omit-frame-pointer)
            endif()
        endforeach()
        target_link_options(${HOST_EXEC_NAME} PRIVATE "-fsanitize=${MIKUPAN_SANITIZE}")
    endif()
    if(NOT MSVC)
        target_link_libraries(${HOST_EXEC_NAME} PRIVATE m)
    endif()
endif()
