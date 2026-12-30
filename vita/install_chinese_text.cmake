# Keep the disc input outside Git. Source builds omit it by default.
set(MIKUPAN_VITA_CN_SEED "" CACHE FILEPATH "Optional verified ChineseText.bin for the EU transition VPK")
if(MIKUPAN_VITA_CN_SEED)
    if(NOT MIKUPAN_REGION STREQUAL "EU" OR NOT MIKUPAN_PLATFORM STREQUAL "vita")
        message(FATAL_ERROR "Chinese text installation requires the EU Vita target")
    endif()
    if(VITA_VERSION VERSION_GREATER_EQUAL "02.31")
        message(FATAL_ERROR "Temporary Chinese text delivery has ended. Clear MIKUPAN_VITA_CN_SEED and use the updated data packs.")
    endif()
    set(_cn_seed_generator "${PORT_ROOT}/tools/embed_chinese_text.py")
    set(_cn_seed_include "${GENERATED_DIR}/private_chinese_text.inc")
    add_custom_command(OUTPUT "${_cn_seed_include}"
        COMMAND "${Python3_EXECUTABLE}" -B "${_cn_seed_generator}" "${MIKUPAN_VITA_CN_SEED}" "${_cn_seed_include}"
        DEPENDS "${_cn_seed_generator}" "${MIKUPAN_VITA_CN_SEED}"
        COMMENT "Validating and compressing the Chinese text pack"
        VERBATIM)
    target_sources(${HOST_EXEC_NAME} PRIVATE "${_cn_seed_include}")
    set_property(SOURCE platform/vita_user_migration.cpp platform/vita_diag.c
        APPEND PROPERTY COMPILE_DEFINITIONS MIKUPAN_INSTALL_CHINESE_TEXT=1)
    message(STATUS "EU transition VPK installs Chinese text on first launch")
endif()
