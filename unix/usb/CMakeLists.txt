add_executable(lionremote-usb lionremote-usb.cxx
  ${CMAKE_SOURCE_DIR}/common/rfb/UsbLinux.cxx)
target_include_directories(lionremote-usb PRIVATE ${CMAKE_SOURCE_DIR}/common)

install(TARGETS lionremote-usb DESTINATION ${CMAKE_INSTALL_FULL_LIBEXECDIR})
configure_file(lionremote-usb@.service.in lionremote-usb@.service @ONLY)
if(INSTALL_SYSTEMD_UNITS)
  install(FILES lionremote-usb.socket
    ${CMAKE_CURRENT_BINARY_DIR}/lionremote-usb@.service
    DESTINATION ${CMAKE_INSTALL_FULL_UNITDIR})
  install(FILES lionremote.sysusers DESTINATION lib/sysusers.d
    RENAME lionremote.conf)
endif()
