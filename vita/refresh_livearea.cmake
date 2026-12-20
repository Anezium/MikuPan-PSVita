# icon0.png is the separate home-screen bubble. Only refresh this game's page.
if(NOT VITA_TITLEID STREQUAL "PZEROEU01")
    return()
endif()
set(_contents "${_livearea}/livearea/contents")
# Only opt the EU borderless artwork into automatic refresh.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_contents}/template.xml")
file(READ "${_contents}/template.xml" _template)
if(NOT _template MATCHES "<livearea +style=\"ad0\"" OR
   NOT _template MATCHES "<image>bg\\.png</image>" OR
   NOT _template MATCHES "<target>psla:eboot</target>" OR
   NOT _template MATCHES ">startup\\.png</image>" OR
   _template MATCHES "<gate[ >]")
    return()
endif()
set(_revision "")
foreach(_name IN ITEMS template.xml bg.png startup.png)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_contents}/${_name}")
    file(SHA256 "${_contents}/${_name}" _sha)
    string(APPEND _revision "${_sha}")
endforeach()
string(SHA256 _receipt "${_revision}")
target_sources(${HOST_EXEC_NAME} PRIVATE platform/vita_livearea.cpp)
set_property(SOURCE platform/main_vita.cpp platform/vita_livearea.cpp
    APPEND PROPERTY COMPILE_DEFINITIONS MIKUPAN_REFRESH_LIVEAREA=1)
set_property(SOURCE platform/vita_livearea.cpp APPEND PROPERTY COMPILE_DEFINITIONS
    MIKUPAN_LIVEAREA_CONTENTS="${_revision}" MIKUPAN_LIVEAREA_RECEIPT="${_receipt}")

# Older VitaSDK installations lack this one import. Generate it locally from
# the VitaSDK 3.60 definition, without modifying the toolchain.
# https://github.com/vitasdk/vita-headers/blob/c00157c2abd6dfa05c126e7f2f4efb29e8431ba6/db/360/SceLiveAreaUtil.yml
set(_header "${VITASDK_DIR}/arm-vita-eabi/include/psp2/livearea.h")
if(EXISTS "${_header}")
    file(STRINGS "${_header}" _has_title_api REGEX "int sceLiveAreaReplaceAllForTitleSync")
endif()
target_link_libraries(${HOST_EXEC_NAME} PRIVATE SceLiveArea_stub)
if(NOT _has_title_api)
    set(_import "${CMAKE_CURRENT_BINARY_DIR}/livearea_import")
    file(CONFIGURE OUTPUT "${_import}.yml" CONTENT [=[
version: 2
firmware: 3.60
modules:
  SceLiveAreaUtil:
    nid: 0x6D180EF6
    libraries:
      SceLiveAreaUtil:
        kernel: false
        nid: 0x5303CB07
        functions:
          sceLiveAreaReplaceAllForTitleSync: 0xB0571F88
]=] @ONLY)
    set(_asm "${_import}/SceLiveAreaUtil_SceLiveAreaUtil_sceLiveAreaReplaceAllForTitleSync.S")
    add_custom_command(OUTPUT "${_import}.o"
        COMMAND "${VITASDK_DIR}/bin/vita-libs-gen" -c "${_import}.yml" "${_import}"
        COMMAND "${CMAKE_C_COMPILER}" -c -Wa,--defsym,GEN_WEAK_EXPORTS=0
                -o "${_import}.o" "${_asm}"
        DEPENDS "${_import}.yml" VERBATIM)
    target_sources(${HOST_EXEC_NAME} PRIVATE "${_import}.o")
    set_property(SOURCE platform/vita_livearea.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        MIKUPAN_LIVEAREA_COMPAT_IMPORT=1)
endif()
