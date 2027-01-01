if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  message(FATAL_ERROR "cmake must be invoked with the top level directory")
endif()

add_executable(macvncserver
  main.mm
  MacDesktop.mm
  MacInput.mm
  ScreenCapture.mm
  ${CMAKE_SOURCE_DIR}/vncviewer/osx_to_qnum.c)
set_target_properties(macvncserver PROPERTIES
  COMPILE_FLAGS "-fobjc-arc")
set_source_files_properties(
  ${CMAKE_SOURCE_DIR}/vncviewer/osx_to_qnum.c PROPERTIES
  COMPILE_FLAGS "-fno-objc-arc")
target_link_libraries(macvncserver PRIVATE rfbserver rfb network rdr core)
foreach(framework AppKit ApplicationServices Carbon CoreGraphics CoreMedia
                  CoreVideo Foundation IOKit ScreenCaptureKit)
  target_link_libraries(macvncserver PRIVATE "-framework ${framework}")
endforeach()

add_executable(vncpasswd ${CMAKE_SOURCE_DIR}/unix/vncpasswd/vncpasswd.cxx)
target_link_libraries(vncpasswd PRIVATE core rfb)

install(TARGETS macvncserver vncpasswd
        DESTINATION ${CMAKE_INSTALL_FULL_BINDIR})
