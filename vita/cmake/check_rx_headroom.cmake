# Fail the build when the RX segment leaves fewer than MIN_GAP bytes before RW.
# Invoke with: cmake -DREADELF=... -DELF=... [-DMIN_GAP=131072] -P check_rx_headroom.cmake

if(NOT READELF OR NOT ELF)
  message(FATAL_ERROR "RX headroom check needs READELF and ELF")
endif()
if(NOT EXISTS "${ELF}")
  message(FATAL_ERROR "RX headroom check: ELF not found: ${ELF}")
endif()
if(NOT MIN_GAP)
  set(MIN_GAP 131072)
endif()

execute_process(
  COMMAND "${READELF}" -l -W "${ELF}"
  OUTPUT_VARIABLE dump
  ERROR_VARIABLE err
  RESULT_VARIABLE rc
)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "RX headroom check: readelf failed (${rc}): ${err}")
endif()

set(rx_end "")
set(rw_start "")
string(REPLACE "\n" ";" lines "${dump}")
foreach(line ${lines})
  if(line MATCHES "LOAD[ \t]+(0x[0-9A-Fa-f]+)[ \t]+(0x[0-9A-Fa-f]+)[ \t]+(0x[0-9A-Fa-f]+)[ \t]+(0x[0-9A-Fa-f]+)[ \t]+(0x[0-9A-Fa-f]+)[ \t]+([RWEx ]*[RWE])[ \t]+(0x[0-9A-Fa-f]+)")
    set(vaddr "${CMAKE_MATCH_2}")
    set(memsz "${CMAKE_MATCH_5}")
    set(flags "${CMAKE_MATCH_6}")
    string(FIND "${flags}" "E" has_x)
    string(FIND "${flags}" "W" has_w)
    if(NOT has_x EQUAL -1 AND has_w EQUAL -1)
      math(EXPR end "${vaddr} + ${memsz}")
      if(rx_end STREQUAL "" OR end GREATER rx_end)
        set(rx_end "${end}")
      endif()
    elseif(NOT has_w EQUAL -1)
      math(EXPR start "${vaddr}")
      if(rw_start STREQUAL "" OR start LESS rw_start)
        set(rw_start "${start}")
      endif()
    endif()
  endif()
endforeach()

if(rx_end STREQUAL "" OR rw_start STREQUAL "")
  message(FATAL_ERROR "RX headroom check: missing RX or RW LOAD segment in ${ELF}")
endif()

math(EXPR gap "${rw_start} - ${rx_end}")
if(gap LESS "${MIN_GAP}")
  message(FATAL_ERROR
    "RX headroom check FAILED: rx_end=${rx_end}, rw_start=${rw_start}, "
    "gap=${gap} B < required ${MIN_GAP} B.")
endif()
message(STATUS "RX headroom PASS: rx_end=${rx_end}, rw_start=${rw_start}, gap=${gap} B (min ${MIN_GAP} B)")
