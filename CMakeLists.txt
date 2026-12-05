cmake_minimum_required(VERSION 3.25)
project(MikuPan LANGUAGES C CXX)

if (NOT MSVC)
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wno-implicit-function-declaration -fno-fast-math -fno-trapping-math -Wno-int-conversion")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fpermissive -fms-extensions")
endif()

if(WIN32)
    set(CMAKE_EXE_LINKER_FLAGS "-static")
    set(APP_ICON_RESOURCE_WINDOWS "${CMAKE_CURRENT_SOURCE_DIR}/extern/icon.rc")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # The Steam Runtime 3 SDK's gcc-14 has a newer C++ runtime than older
    # distros carry, so link it in. Keep glibc dynamic: SDL dlopens the GPU
    # drivers and windowing libraries through it.
    string(APPEND CMAKE_EXE_LINKER_FLAGS " -static-libstdc++ -static-libgcc")
endif()

option(MIKUPAN_BUILD_TOOLS "Build the offline asset tools (sgdstitch)." OFF)

if(ANDROID)
    set(MIKUPAN_ANDROID_PAGE_SIZE "16384"
            CACHE STRING "Maximum Android ELF page size for native shared libraries.")
    set(MIKUPAN_ANDROID_PAGE_SIZE_LINK_FLAGS
            "-Wl,-z,max-page-size=${MIKUPAN_ANDROID_PAGE_SIZE}")
    foreach(linker_flag_var
            CMAKE_EXE_LINKER_FLAGS
            CMAKE_SHARED_LINKER_FLAGS
            CMAKE_MODULE_LINKER_FLAGS)
        set(${linker_flag_var}
                "${${linker_flag_var}} ${MIKUPAN_ANDROID_PAGE_SIZE_LINK_FLAGS}")
    endforeach()
endif()

set(BUILD_SHARED_LIBS OFF)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

list(PREPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/MikuPan)

include(sdl3)
include(rmlui)
include(cimgui)
include(implot)
include(spdlog)
include(cglm)
include(ffmpeg)
include(save_zlib)
include(inipp)
include(shadercross)

include(mikupan_sources)

set(MIKUPAN_CXX_SOURCES)
foreach(mikupan_source IN LISTS MIKUPAN_SOURCES)
    if(mikupan_source MATCHES "^(src|sdk)/.*\\.cpp$"
            AND NOT mikupan_source IN_LIST MIKUPAN_NATIVE_CXX_SOURCES)
        list(APPEND MIKUPAN_CXX_SOURCES "${mikupan_source}")
    endif()
endforeach()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${MIKUPAN_CXX_SOURCES} PROPERTIES
            COMPILE_OPTIONS "-fpermissive;-Wno-narrowing;-Wno-write-strings")
elseif(MSVC)
    # /permissive eases braced narrowing etc.; /Zc:strictStrings- re-allows
    # string-literal -> char* (hundreds of fields in src/data/*.h struct tables).
    # NOTE: void* -> T* has no MSVC flag — those are cast in code.
    set_source_files_properties(${MIKUPAN_CXX_SOURCES} PROPERTIES
            COMPILE_OPTIONS "/permissive;/Zc:strictStrings-")
endif()

# --- Build version info (git tag + commit) -------------------------------------
set(MIKUPAN_GENERATED_DIR ${CMAKE_BINARY_DIR}/generated)
set(MIKUPAN_VERSION_HEADER ${MIKUPAN_GENERATED_DIR}/mikupan_version.h)
file(MAKE_DIRECTORY ${MIKUPAN_GENERATED_DIR})

add_custom_target(mikupan_version
        COMMAND ${CMAKE_COMMAND}
        -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/cmake/mikupan_version.h.in
        -DDST=${MIKUPAN_VERSION_HEADER}
        -DGIT_DIR=${CMAKE_CURRENT_SOURCE_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenerateVersion.cmake
        BYPRODUCTS ${MIKUPAN_VERSION_HEADER}
        COMMENT "Updating MikuPan build version info"
)

# Keep the regional code and data isolated while sharing third-party libraries.
function(mikupan_add_engine region data_directory factory)
    set(engine MikuPan${region})
    set(data_include "${MIKUPAN_GENERATED_DIR}/${region}/data_include")
    file(MAKE_DIRECTORY "${data_include}/data")
    file(GLOB_RECURSE data_headers CONFIGURE_DEPENDS "${data_directory}/*.h")
    set(data_outputs)
    foreach(header IN LISTS data_headers)
        file(RELATIVE_PATH relative "${data_directory}" "${header}")
        set(output "${data_include}/data/${relative}")
        get_filename_component(directory "${output}" DIRECTORY)
        add_custom_command(OUTPUT "${output}"
                COMMAND ${CMAKE_COMMAND} -E make_directory "${directory}"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${header}" "${output}"
                DEPENDS "${header}" VERBATIM)
        list(APPEND data_outputs "${output}")
    endforeach()
    add_custom_target(${engine}_data DEPENDS ${data_outputs})
    add_library(${engine} STATIC ${MIKUPAN_SOURCES} src/mikupan/host/engine.cpp)
    add_dependencies(${engine} mikupan_version ${engine}_data compile_shaders)
    if(TARGET ffmpeg_build)
        add_dependencies(${engine} ffmpeg_build)
    endif()
    target_compile_definitions(${engine} PRIVATE
            MIKUPAN_NAMESPACE=Engine${region}
            MIKUPAN_ENGINE_FACTORY=${factory}
            SDL_MAIN_NOIMPL=1)
    if(region STREQUAL "EU")
        target_compile_definitions(${engine} PRIVATE BUILD_EU_VERSION=1)
    endif()
    target_include_directories(${engine} PRIVATE
            "${data_include}" sdk src src/iop extern
            "${MIKUPAN_GENERATED_DIR}" ${SDL3_INCLUDE_DIR} "${FFMPEG_ROOT}/include")
    target_link_libraries(${engine} PRIVATE
            ZLIB::ZLIBSTATIC RmlUi::RmlUi cimgui implot SDL3::SDL3
            spdlog::spdlog cglm ${MIKUPAN_FFMPEG_LIBS} inipp::inipp)
endfunction()

mikupan_add_engine(US "${CMAKE_CURRENT_SOURCE_DIR}/src/data" GetUsEngine)
mikupan_add_engine(EU "${CMAKE_CURRENT_SOURCE_DIR}/src/data_eu" GetEuEngine)

set(MIKUPAN_HOST_SOURCES
        src/mikupan/host/main.cpp
        src/mikupan/host/asset_check.cpp
        src/mikupan/io/mikupan_disc_image.cpp)
if(ANDROID)
    add_library(MikuPan SHARED ${MIKUPAN_HOST_SOURCES})
    set_target_properties(MikuPan PROPERTIES OUTPUT_NAME main)
else()
    add_executable(MikuPan ${MIKUPAN_HOST_SOURCES} ${APP_ICON_RESOURCE_WINDOWS})
endif()
add_dependencies(MikuPan mikupan_version)
target_include_directories(MikuPan PRIVATE src "${MIKUPAN_GENERATED_DIR}")
target_link_libraries(MikuPan PRIVATE MikuPanUS MikuPanEU SDL3::SDL3 spdlog::spdlog)
if(NOT MSVC)
    target_link_libraries(MikuPan PRIVATE m)
endif()
if(ANDROID)
    target_link_libraries(MikuPan PRIVATE log)
endif()

if(NOT ANDROID)
    add_custom_command(TARGET MikuPan POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/resources $<TARGET_FILE_DIR:MikuPan>/resources
    )
    if(WIN32)
        add_custom_command(TARGET MikuPan POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${FFMPEG_ROOT}/bin"
                $<TARGET_FILE_DIR:MikuPan>
        )
    endif()
endif()

if(MIKUPAN_BUILD_TOOLS AND NOT ANDROID)
    add_subdirectory(tools/sgdstitch)
endif()

include(mikupan_android)

# Optional exporter; shares the game's decoder and fingerprint format.
add_executable(MikuPanFontTool EXCLUDE_FROM_ALL
        tools/export_fonts.cpp
        src/mikupan/rendering/mikupan_font_identity.cpp
        src/mikupan/bake/mikupan_tim2.cpp)
target_compile_features(MikuPanFontTool PRIVATE cxx_std_17)
target_include_directories(MikuPanFontTool PRIVATE src)
target_link_libraries(MikuPanFontTool PRIVATE SDL3::SDL3)
