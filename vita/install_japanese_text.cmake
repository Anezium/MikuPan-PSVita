# This input is private. The ordinary build contains no disc payload.
set(MIKUPAN_VITA_JP_SEED "" CACHE FILEPATH "Optional verified JapaneseText.bin for a private EU transition build")
if(MIKUPAN_VITA_JP_SEED)
    if(NOT MIKUPAN_REGION STREQUAL "EU" OR NOT MIKUPAN_PLATFORM STREQUAL "vita")
        message(FATAL_ERROR "Japanese text installation requires the EU Vita target")
    endif()
    if(VITA_VERSION VERSION_GREATER_EQUAL "01.24")
        message(FATAL_ERROR "Temporary Japanese text delivery has ended. Clear MIKUPAN_VITA_JP_SEED and use the updated data packs.")
    endif()
    set(_seed_generator "${PORT_ROOT}/tools/embed_japanese_text.py")
    set(_seed_include "${GENERATED_DIR}/private_japanese_text.inc")
    add_custom_command(OUTPUT "${_seed_include}"
        COMMAND "${Python3_EXECUTABLE}" -B "${_seed_generator}" "${MIKUPAN_VITA_JP_SEED}" "${_seed_include}"
        DEPENDS "${_seed_generator}" "${MIKUPAN_VITA_JP_SEED}"
        COMMENT "Validating and compressing the private Japanese text pack"
        VERBATIM)
    target_sources(${HOST_EXEC_NAME} PRIVATE "${_seed_include}")
    set_property(SOURCE platform/vita_user_migration.cpp platform/vita_diag.c
        APPEND PROPERTY COMPILE_DEFINITIONS MIKUPAN_INSTALL_JAPANESE_TEXT=1)
    message(STATUS "Private EU build: installs Japanese text on first launch")
endif()
