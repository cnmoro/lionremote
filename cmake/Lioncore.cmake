# The streaming engine in lion/core is written in Blood (https://blood-lang.org)
# and reaches C++ through a C header and a library.
#
# Sets LIONCORE_INCLUDE_DIR, LIONCORE_LIBRARIES and the target lioncore.
# Pass -DLIONCORE_DIR=<dir> to use a library that was built before; the
# directory holds lioncore.h and the library.

set(LIONCORE_DIR "" CACHE PATH "Directory with a prebuilt lioncore")
set(LIONCORE_SOURCE_DIR ${CMAKE_SOURCE_DIR}/lion/core)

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
endif()

if(WIN32)
  # The linker wants an import library, see lion/build-lioncore.ps1
  set(LIONCORE_LIBRARIES ${LIONCORE_INCLUDE_DIR}/lioncore.lib)
  install(FILES ${LIONCORE_INCLUDE_DIR}/${LIONCORE_FILE}
          DESTINATION ${CMAKE_INSTALL_FULL_BINDIR})
else()
  set(LIONCORE_LIBRARIES ${LIONCORE_INCLUDE_DIR}/${LIONCORE_FILE})
endif()
