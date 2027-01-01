if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  message(FATAL_ERROR "cmake must be invoked with the top level directory")
endif()

add_executable(virtual-display-setup WIN32
  displaysetup.cxx
  displaysetup.rc)

set_source_files_properties(displaysetup.rc PROPERTIES OBJECT_DEPENDS
                            ${CMAKE_CURRENT_SOURCE_DIR}/displaysetup.manifest)

# The service is copied elsewhere, without any DLLs
target_link_options(virtual-display-setup PRIVATE -static -municode)
target_link_libraries(virtual-display-setup PRIVATE
                      setupapi newdev cfgmgr32 advapi32 shell32 ole32 uuid)

install(TARGETS virtual-display-setup
  RUNTIME DESTINATION ${CMAKE_INSTALL_FULL_BINDIR}
)
