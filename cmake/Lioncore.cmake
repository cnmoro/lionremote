# The streaming engine in lion/core is written in Blood (https://blood-lang.org)
# and reaches C++ through a C header and a library.
#
# Sets LIONCORE_INCLUDE_DIR, LIONCORE_LIBRARIES and the target lioncore.
# Pass -DLIONCORE_DIR=<dir> to use a library that was built before; the
# directory holds lioncore.h and the library.

set(LIONCORE_DIR "" CACHE PATH "Directory with a prebuilt lioncore")
set(LIONCORE_SOURCE_DIR ${CMAKE_SOURCE_DIR}/lion/core)
set(LIONCORE_AVX2 0)
if(UNIX AND NOT APPLE AND NOT ANDROID AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
  set(LIONCORE_AVX2 1)
endif()

if(WIN32)
  # Blood only makes shared libraries on Windows
  set(LIONCORE_KIND cdylib)
  set(LIONCORE_FILE lioncore.dll)
else()
  set(LIONCORE_KIND staticlib)
  set(LIONCORE_FILE liblioncore.a)
endif()

if(WIN32 AND NOT LIONCORE_DIR)
  message(FATAL_ERROR "Build lioncore with lion/build-lioncore.ps1 first and pass -DLIONCORE_DIR")
endif()

if(LIONCORE_DIR)
  add_custom_target(lioncore)
  set(LIONCORE_INCLUDE_DIR ${LIONCORE_DIR})
  set(LIONCORE_LIBRARIES ${LIONCORE_DIR}/${LIONCORE_FILE})
  if(LIONCORE_AVX2 AND EXISTS ${LIONCORE_DIR}/liblioncore_avx2.a)
    list(APPEND LIONCORE_LIBRARIES ${LIONCORE_DIR}/liblioncore_avx2.a)
    set(LIONCORE_AVX2_STATIC 1)
  endif()
else()
  find_program(BLOOD_EXECUTABLE blood REQUIRED
               HINTS $ENV{HOME}/.blood/bin)
  # Any x86-64 CPU since 2009. The default would need AVX2.
  set(LIONCORE_CPU "")
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(LIONCORE_CPU "BLOOD_CPU=x86-64-v2")
  endif()
  set(LIONCORE_TARGET "")
  if(ANDROID)
    set(LIONCORE_TARGET --target android-arm64)
    set(LIONCORE_CPU "ANDROID_NDK_HOME=${ANDROID_NDK}")
  endif()
  set(LIONCORE_INCLUDE_DIR ${CMAKE_BINARY_DIR}/lioncore)
  file(MAKE_DIRECTORY ${LIONCORE_INCLUDE_DIR})
  file(GLOB LIONCORE_SOURCES CONFIGURE_DEPENDS
       ${LIONCORE_SOURCE_DIR}/*.blood)
  add_custom_command(
    OUTPUT ${LIONCORE_INCLUDE_DIR}/${LIONCORE_FILE}
           ${LIONCORE_INCLUDE_DIR}/lioncore.h
    COMMAND ${CMAKE_COMMAND} -E env ${LIONCORE_CPU} ${BLOOD_EXECUTABLE}
            build lioncore.abi --release --opt 3 ${LIONCORE_TARGET}
            --emit ${LIONCORE_KIND}
            --emit-header ${LIONCORE_INCLUDE_DIR}/lioncore.h
            -o ${LIONCORE_INCLUDE_DIR}/${LIONCORE_FILE}
    DEPENDS ${LIONCORE_SOURCES}
    WORKING_DIRECTORY ${LIONCORE_SOURCE_DIR}
    COMMENT "Building lioncore (Blood)")
  add_custom_target(lioncore
    DEPENDS ${LIONCORE_INCLUDE_DIR}/${LIONCORE_FILE})
  if(LIONCORE_AVX2)
    set(LIONCORE_AVX2_SRC ${LIONCORE_INCLUDE_DIR}/avx2-src)
    file(MAKE_DIRECTORY ${LIONCORE_AVX2_SRC})
    set(LIONCORE_AVX2_FILE ${LIONCORE_INCLUDE_DIR}/liblioncore_avx2.a)
    set(LIONCORE_AVX2_RAW ${LIONCORE_INCLUDE_DIR}/liblioncore_avx2_raw.a)
    find_program(LIONCORE_LD NAMES ld)
    find_program(LIONCORE_OBJCOPY NAMES objcopy)
    find_program(LIONCORE_AR NAMES ar)
    find_program(LIONCORE_NM NAMES nm)
    add_custom_command(
      OUTPUT ${LIONCORE_AVX2_FILE}
             ${LIONCORE_INCLUDE_DIR}/lioncore_avx2.h
      BYPRODUCTS ${LIONCORE_AVX2_RAW}
      COMMAND ${CMAKE_COMMAND} -DSRC=${LIONCORE_SOURCE_DIR}
              -DDST=${LIONCORE_AVX2_SRC}
              -P ${CMAKE_SOURCE_DIR}/cmake/PrepareLioncoreAvx2.cmake
      COMMAND ${CMAKE_COMMAND} -E env "BLOOD_CPU=x86-64-v3"
              ${BLOOD_EXECUTABLE}
              build lioncore_avx2.abi --release --opt 3
              --emit staticlib -o ${LIONCORE_AVX2_RAW}
      COMMAND ${CMAKE_COMMAND}
              -DRAW=${LIONCORE_AVX2_RAW}
              -DOUT=${LIONCORE_AVX2_FILE}
              -DLD=${LIONCORE_LD}
              -DOBJCOPY=${LIONCORE_OBJCOPY}
              -DAR=${LIONCORE_AR}
              -DNM=${LIONCORE_NM}
              -P ${CMAKE_SOURCE_DIR}/cmake/FinalizeLioncoreAvx2.cmake
      COMMAND ${CMAKE_COMMAND} -DHEADER=${LIONCORE_INCLUDE_DIR}/lioncore.h
              -DOUT=${LIONCORE_INCLUDE_DIR}/lioncore_avx2.h
              -P ${CMAKE_SOURCE_DIR}/cmake/GenerateLioncoreAvx2Header.cmake
      DEPENDS ${LIONCORE_INCLUDE_DIR}/lioncore.h
              ${LIONCORE_INCLUDE_DIR}/${LIONCORE_FILE}
              ${LIONCORE_SOURCES}
              ${CMAKE_SOURCE_DIR}/cmake/PrepareLioncoreAvx2.cmake
              ${CMAKE_SOURCE_DIR}/cmake/FinalizeLioncoreAvx2.cmake
              ${CMAKE_SOURCE_DIR}/cmake/GenerateLioncoreAvx2Header.cmake
      WORKING_DIRECTORY ${LIONCORE_AVX2_SRC}
      COMMENT "Building lioncore AVX2 (Blood)")
    add_custom_target(lioncore_avx2 DEPENDS ${LIONCORE_AVX2_FILE})
    add_dependencies(lioncore lioncore_avx2)
    set(LIONCORE_AVX2_STATIC 1)
  endif()
endif()

if(WIN32)
  # The linker wants an import library, see lion/build-lioncore.ps1
  set(LIONCORE_LIBRARIES ${LIONCORE_INCLUDE_DIR}/lioncore.lib)
  install(FILES ${LIONCORE_INCLUDE_DIR}/${LIONCORE_FILE}
          DESTINATION ${CMAKE_INSTALL_FULL_BINDIR})
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    find_file(LIONCORE_AVX2_DLL lioncore_avx2.dll
              PATHS ${LIONCORE_INCLUDE_DIR} NO_DEFAULT_PATH)
    if(LIONCORE_AVX2_DLL)
      install(FILES ${LIONCORE_AVX2_DLL}
              DESTINATION ${CMAKE_INSTALL_FULL_BINDIR})
    endif()
  endif()
else()
  set(LIONCORE_LIBRARIES ${LIONCORE_INCLUDE_DIR}/${LIONCORE_FILE})
  if(LIONCORE_AVX2)
    list(APPEND LIONCORE_LIBRARIES ${LIONCORE_AVX2_FILE})
  endif()
endif()
