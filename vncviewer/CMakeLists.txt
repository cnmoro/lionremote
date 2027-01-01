if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  message(FATAL_ERROR "cmake must be invoked with the top level directory")
endif()

add_executable(vncviewer
  fltk/Fl_Monitor_Arrangement.cxx
  fltk/Fl_Suggestion_Item_.cxx
  fltk/Fl_Suggestion_Window_.cxx
  fltk/Fl_Suggestion_Input.cxx
  fltk/Fl_Navigation.cxx
  fltk/Fl_Password_Input.cxx
  fltk/event_dispatch_handler.cxx
  fltk/theme.cxx
  AuthDialog.cxx
  BaseTouchHandler.cxx
  CConn.cxx
  DesktopWindow.cxx
  EmulateMB.cxx
  FileWindow.cxx
  ServerDialog.cxx
  ShortcutHandler.cxx
  Surface.cxx
  OptionsDialog.cxx
  PasswordStore.cxx
  PlatformPixelBuffer.cxx
  ScreenRate.cxx
  Viewport.cxx
  parameters.cxx
  touch.cxx
  MonitorIndicesParameter.cxx
  vncviewer.cxx)

if(HAVE_DEVICES)
  target_sources(vncviewer PRIVATE DeviceWindow.cxx)
endif()

if(WIN32 AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
  set_target_properties(vncviewer PROPERTIES WIN32_EXECUTABLE TRUE)
endif()

if(WIN32)
  # Since vncviewer.rc is generated, local includes will be looking
  # in the wrong directory. We need to help it out.
  target_include_directories(vncviewer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
  configure_file(vncviewer.rc.in vncviewer.rc)
  target_sources(vncviewer PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/vncviewer.rc)
endif()

if(WIN32)
  target_sources(vncviewer PRIVATE Win32TouchHandler.cxx win32.cxx)
  target_sources(vncviewer PRIVATE KeyboardWin32.cxx keysym2ucs.c)
  target_sources(vncviewer PRIVATE Surface_Win32.cxx)
elseif(APPLE)
  target_sources(vncviewer PRIVATE cocoa.mm)
  target_sources(vncviewer PRIVATE KeyboardMacOS.mm osx_to_qnum.c keysym2ucs.c)
  target_sources(vncviewer PRIVATE Surface_OSX.cxx)
else()
  target_sources(vncviewer PRIVATE x11.cxx)

  # The icons of the windows are in the program, so that they are there
  # without installation as well
  set(ICONS "")
  set(ICON_LIST "")
  foreach(res 128 64 48 32 24 22 16)
    set(ICON ../media/icons/lionremote_${res}.png)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${ICON})
    file(READ ${ICON} ICON_DATA HEX)
    string(REGEX REPLACE "(..)" "0x\\1," ICON_DATA "${ICON_DATA}")
    string(APPEND ICONS "static const unsigned char icon_${res}[] = {${ICON_DATA}};\n")
    string(APPEND ICON_LIST "  {icon_${res}, sizeof(icon_${res})},\n")
  endforeach()
  file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/icons.h CONTENT
"${ICONS}
static const struct { const unsigned char* data; int size; } window_icons[] = {
${ICON_LIST}};
")
  target_include_directories(vncviewer PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
  target_sources(vncviewer PRIVATE GestureHandler.cxx XInputTouchHandler.cxx)
  target_sources(vncviewer PRIVATE KeyboardX11.cxx xkb_to_qnum.c)
  target_sources(vncviewer PRIVATE Surface_X11.cxx)
endif()

if(HAVE_AUDIO)
  target_sources(vncviewer PRIVATE AudioOutput.cxx)
  if(WIN32)
    target_sources(vncviewer PRIVATE AudioOutputWin32.cxx)
  elseif(APPLE)
    target_sources(vncviewer PRIVATE AudioOutputMac.cxx)
    target_link_libraries(vncviewer PRIVATE "-framework AudioToolbox"
                          "-framework CoreAudio")
  else()
    target_sources(vncviewer PRIVATE AudioOutputPulse.cxx)
    target_include_directories(vncviewer SYSTEM PRIVATE ${PULSE_INCLUDE_DIRS})
    target_link_libraries(vncviewer PRIVATE ${PULSE_LIBRARIES})
  endif()
endif()

target_include_directories(vncviewer SYSTEM PUBLIC ${FLTK_INCLUDE_DIR})
target_link_libraries(vncviewer PRIVATE rfbclient rfb network rdr core)
target_link_libraries(vncviewer PRIVATE ${FLTK_LIBRARIES})

if(GNUTLS_FOUND)
  target_include_directories(vncviewer SYSTEM PUBLIC ${GNUTLS_INCLUDE_DIR})
  target_link_libraries(vncviewer PRIVATE ${GNUTLS_LIBRARIES})
  # FIXME: Hack to block it marking gnutls_free() as dllimport
  if(WIN32 AND BUILD_STATIC)
    target_compile_definitions(vncviewer PRIVATE GNUTLS_INTERNAL_BUILD)
  endif()
endif()

if(WIN32)
  target_link_libraries(vncviewer PRIVATE msimg32 winmm advapi32)
elseif(APPLE)
  target_link_libraries(vncviewer PRIVATE "-framework Cocoa")
  target_link_libraries(vncviewer PRIVATE "-framework Carbon")
  target_link_libraries(vncviewer PRIVATE "-framework IOKit")
  target_link_libraries(vncviewer PRIVATE "-framework Security")
else()
  target_include_directories(vncviewer SYSTEM PUBLIC ${X11_INCLUDE_DIR})

  target_link_libraries(vncviewer PRIVATE ${CMAKE_DL_LIBS})
  target_link_libraries(vncviewer PRIVATE ${X11_X11_LIB})
  target_link_libraries(vncviewer PRIVATE ${X11_Xext_LIB})
  target_link_libraries(vncviewer PRIVATE ${X11_Xi_LIB})
  target_link_libraries(vncviewer PRIVATE ${X11_Xrender_LIB})

  if(X11_Xrandr_LIB)
    target_link_libraries(vncviewer PRIVATE ${X11_Xrandr_LIB})
  endif()
endif()

install(TARGETS vncviewer DESTINATION ${CMAKE_INSTALL_FULL_BINDIR})
if(UNIX)
  install(FILES vncviewer.man DESTINATION ${CMAKE_INSTALL_FULL_MANDIR}/man1 RENAME vncviewer.1)

  file(STRINGS ${CMAKE_SOURCE_DIR}/po/LINGUAS LINGUAS)
  set(po_FILES "")
  foreach(lang ${LINGUAS})
    list(APPEND po_FILES "${CMAKE_SOURCE_DIR}/po/${lang}.po")
  endforeach()

  configure_file(vncviewer.desktop.in.in vncviewer.desktop.in)
  find_program(INTLTOOL_MERGE_EXECUTABLE intltool-merge)
  if("${GETTEXT_VERSION_STRING}" VERSION_GREATER 0.18.99)
    add_custom_command(OUTPUT vncviewer.desktop
      COMMAND ${GETTEXT_MSGFMT_EXECUTABLE}
                --desktop --template vncviewer.desktop.in
                -d ${CMAKE_SOURCE_DIR}/po -o vncviewer.desktop
      DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/vncviewer.desktop.in
              ${po_FILES}
    )
  elseif(INTLTOOL_MERGE_EXECUTABLE)
    add_custom_command(OUTPUT vncviewer.desktop
      COMMAND sed -e 's/^Name/_Name/'
                -e 's/^GenericName/_GenericName/'
                -e 's/^Comment/_Comment/'
                vncviewer.desktop.in > vncviewer.desktop.intl
      COMMAND ${INTLTOOL_MERGE_EXECUTABLE}
                -d ${CMAKE_SOURCE_DIR}/po
                vncviewer.desktop.intl vncviewer.desktop
      DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/vncviewer.desktop.in
              ${po_FILES}
    )
  else()
    add_custom_command(OUTPUT vncviewer.desktop
      COMMAND cp vncviewer.desktop.in vncviewer.desktop
      DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/vncviewer.desktop.in
    )
  endif()
  add_custom_target(desktop ALL DEPENDS vncviewer.desktop)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/vncviewer.desktop DESTINATION ${CMAKE_INSTALL_FULL_DATADIR}/applications)

  if("${GETTEXT_VERSION_STRING}" VERSION_GREATER 0.19.6)
    add_custom_command(OUTPUT io.github.cnmoro.lionremote.metainfo.xml
      COMMAND ${GETTEXT_MSGFMT_EXECUTABLE}
                --xml --template ${CMAKE_CURRENT_SOURCE_DIR}/io.github.cnmoro.lionremote.metainfo.xml.in
                -d ${CMAKE_SOURCE_DIR}/po -o io.github.cnmoro.lionremote.metainfo.xml
      DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/io.github.cnmoro.lionremote.metainfo.xml.in
              ${po_FILES}
    )
  elseif(INTLTOOL_MERGE_EXECUTABLE)
    add_custom_command(OUTPUT io.github.cnmoro.lionremote.metainfo.xml
      COMMAND sed -e 's@<name>@<_name>@\;s@</name>@</_name>@'
                  -e 's@<summary>@<_summary>@\;s@</summary>@</_summary>@'
                  -e 's@<caption>@<_caption>@\;s@</caption>@</_caption>@'
                  -e 's@<p>@<_p>@g\;s@</p>@</_p>@g'
                ${CMAKE_CURRENT_SOURCE_DIR}/io.github.cnmoro.lionremote.metainfo.xml.in > io.github.cnmoro.lionremote.metainfo.xml.intl
      COMMAND ${INTLTOOL_MERGE_EXECUTABLE}
                -x ${CMAKE_SOURCE_DIR}/po
                io.github.cnmoro.lionremote.metainfo.xml.intl io.github.cnmoro.lionremote.metainfo.xml
      DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/io.github.cnmoro.lionremote.metainfo.xml.in
              ${po_FILES}
    )
  else()
    add_custom_command(OUTPUT io.github.cnmoro.lionremote.metainfo.xml
      COMMAND cp ${CMAKE_CURRENT_SOURCE_DIR}/io.github.cnmoro.lionremote.metainfo.xml.in io.github.cnmoro.lionremote.metainfo.xml
      DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/io.github.cnmoro.lionremote.metainfo.xml.in
    )
  endif()
  add_custom_target(appstream ALL DEPENDS io.github.cnmoro.lionremote.metainfo.xml)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/io.github.cnmoro.lionremote.metainfo.xml DESTINATION ${CMAKE_INSTALL_FULL_DATADIR}/metainfo)

  foreach(res 16 22 24 32 48 64 128)
    install(FILES ../media/icons/lionremote_${res}.png DESTINATION ${CMAKE_INSTALL_FULL_DATADIR}/icons/hicolor/${res}x${res}/apps RENAME lionremote.png)
  endforeach()
  install(FILES ../media/icons/lionremote.svg DESTINATION ${CMAKE_INSTALL_FULL_DATADIR}/icons/hicolor/scalable/apps)
endif()
