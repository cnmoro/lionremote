# Merges the Blood archive into one relocatable object and prefixes every
# internal global symbol except the lc_avx2_* exports, so the AVX2 library can
# be linked next to the portable one without symbol clashes.
#
#   cmake -DRAW=<raw.a> -DOUT=<out.a> -DLD=ld -DOBJCOPY=objcopy -DAR=ar -DNM=nm
#         -P FinalizeLioncoreAvx2.cmake

foreach(var RAW OUT LD OBJCOPY AR NM)
  if(NOT ${var})
    message(FATAL_ERROR "${var} is required")
  endif()
endforeach()

get_filename_component(dir "${OUT}" DIRECTORY)
set(combined "${dir}/avx2-combined.o")
set(renamed "${dir}/avx2-renamed.o")
set(symbols "${dir}/avx2-redefine.txt")
set(map "")

execute_process(COMMAND "${LD}" -r -o "${combined}"
                        --whole-archive "${RAW}" --no-whole-archive
                RESULT_VARIABLE rc)
if(rc)
  message(FATAL_ERROR "ld -r failed: ${rc}")
endif()

execute_process(COMMAND "${NM}" -g --defined-only "${combined}"
                OUTPUT_VARIABLE listing
                RESULT_VARIABLE rc)
if(rc)
  message(FATAL_ERROR "nm failed: ${rc}")
endif()

string(REPLACE "\n" ";" lines "${listing}")
foreach(line ${lines})
  if(line MATCHES "^[0-9a-fA-F]+ [A-Za-z] ([^ ]+)$")
    set(name "${CMAKE_MATCH_1}")
    if(NOT name MATCHES "^lc_avx2_")
      string(APPEND map "${name} avx2_${name}\n")
    endif()
  endif()
endforeach()
file(WRITE "${symbols}" "${map}")

execute_process(COMMAND "${OBJCOPY}" "--redefine-syms=${symbols}"
                        "${combined}" "${renamed}"
                RESULT_VARIABLE rc)
if(rc)
  message(FATAL_ERROR "objcopy failed: ${rc}")
endif()

file(REMOVE "${OUT}")
execute_process(COMMAND "${AR}" rcs "${OUT}" "${renamed}"
                RESULT_VARIABLE rc)
if(rc)
  message(FATAL_ERROR "ar failed: ${rc}")
endif()
file(REMOVE "${combined}" "${renamed}" "${symbols}")
