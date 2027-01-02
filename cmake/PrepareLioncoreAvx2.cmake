# Copies the Blood sources for a second, AVX2-tuned build. Only the exported
# C names get a prefix, so both versions can be linked or loaded together.
#
#   cmake -DSRC=<lion/core> -DDST=<build dir> -P PrepareLioncoreAvx2.cmake

if(NOT SRC OR NOT DST)
  message(FATAL_ERROR "SRC and DST are required")
endif()

file(REMOVE_RECURSE "${DST}")
file(MAKE_DIRECTORY "${DST}")
file(GLOB sources "${SRC}/*.blood")
foreach(source ${sources})
  file(COPY "${source}" DESTINATION "${DST}")
endforeach()

# Rename the module namespace as well: Blood's internal symbols are derived
# from it, and two static libraries in one binary must not share them.
foreach(source ${sources})
  get_filename_component(name "${source}" NAME)
  file(READ "${DST}/${name}" text)
  string(REPLACE "namespace lioncore" "namespace lioncore_avx2" text "${text}")
  string(REPLACE "lioncore." "lioncore_avx2." text "${text}")
  if(name STREQUAL "abi.blood" OR name STREQUAL "lcevc_abi.blood")
    string(REPLACE "@export(\"lc_" "@export(\"lc_avx2_" text "${text}")
  endif()
  file(WRITE "${DST}/${name}" "${text}")
endforeach()
