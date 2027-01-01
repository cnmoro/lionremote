add_library(lionremote SHARED
  AudioPlayer.cxx
  Client.cxx
  Display.cxx
  jni.cxx)

target_link_libraries(lionremote PRIVATE rfbclient rfb network rdr core
                      ${GNUTLS_LIBRARIES} GLESv3 EGL mediandk nativewindow
                      jnigraphics aaudio log android)
target_link_options(lionremote PRIVATE -Wl,--exclude-libs,ALL
                    -Wl,--gc-sections -Wl,-z,max-page-size=16384)
