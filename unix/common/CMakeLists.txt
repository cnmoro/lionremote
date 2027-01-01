if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  message(FATAL_ERROR "cmake must be invoked with the top level directory")
endif()

add_library(unixcommon STATIC
  randr.cxx)

target_include_directories(unixcommon PUBLIC ${CMAKE_SOURCE_DIR}/unix/common)
target_link_libraries(unixcommon PRIVATE core rfb)

if(HAVE_PULSE)
  target_sources(unixcommon PRIVATE PulseSource.cxx)
  target_include_directories(unixcommon SYSTEM PRIVATE ${PULSE_INCLUDE_DIRS})
  target_link_libraries(unixcommon PRIVATE rfbserver ${PULSE_LIBRARIES})
endif()

if(UNIX)
  libtool_create_control_file(unixcommon)
endif()

if(NOT WIN32)
  set_target_properties(unixcommon
    PROPERTIES COMPILE_FLAGS -fPIC)
endif()
