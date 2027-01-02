if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  message(FATAL_ERROR "cmake must be invoked with the top level directory")
endif()

add_library(rfb STATIC
  AccessRights.cxx
  Blacklist.cxx
  Congestion.cxx
  ComparingUpdateTracker.cxx
  Cursor.cxx
  FileSystem.cxx
  FileTransfer.cxx
  d3des.c
  JpegCompressor.cxx
  JpegDecompressor.cxx
  KeyRemapper.cxx
  KeysymStr.c
  PixelBuffer.cxx
  PixelFormat.cxx
  ScreenSet.cxx
  Security.cxx
  UpdateTracker.cxx
  encodings.cxx
  obfuscate.cxx)

target_include_directories(rfb PUBLIC ${CMAKE_SOURCE_DIR}/common)
target_include_directories(rfb SYSTEM PUBLIC ${JPEG_INCLUDE_DIR})
target_link_libraries(rfb PRIVATE core rdr)
target_link_libraries(rfb PRIVATE ${JPEG_LIBRARIES})
if(WIN32)
  target_link_libraries(rfb PRIVATE wtsapi32 shell32 ole32 uuid advapi32)
else()
  target_link_libraries(rfb PRIVATE pthread)
endif()

add_library(rfbserver STATIC
  ClientParams.cxx
  EncodeManager.cxx
  Encoder.cxx
  HextileEncoder.cxx
  JPEGEncoder.cxx
  RREEncoder.cxx
  RawEncoder.cxx
  SConnection.cxx
  SMsgReader.cxx
  SMsgWriter.cxx
  ServerCore.cxx
  SecurityServer.cxx
  SSecurityPlain.cxx
  SSecurityStack.cxx
  SSecurityVncAuth.cxx
  SSecurityVeNCrypt.cxx
  TightEncoder.cxx
  TightJPEGEncoder.cxx
  VNCSConnectionST.cxx
  VNCServerST.cxx
  ZRLEEncoder.cxx)

target_include_directories(rfbserver PUBLIC ${CMAKE_SOURCE_DIR}/common)
target_link_libraries(rfbserver PRIVATE core rdr network rfb)

add_library(rfbclient STATIC
  CConnection.cxx
  CMsgReader.cxx
  CMsgWriter.cxx
  CSecurityPlain.cxx
  CSecurityStack.cxx
  CSecurityVeNCrypt.cxx
  CSecurityVncAuth.cxx
  CopyRectDecoder.cxx
  DecodeManager.cxx
  Decoder.cxx
  HextileDecoder.cxx
  JPEGDecoder.cxx
  RREDecoder.cxx
  RawDecoder.cxx
  SecurityClient.cxx
  ServerParams.cxx
  TightDecoder.cxx
  ZRLEDecoder.cxx)

target_include_directories(rfbclient PUBLIC ${CMAKE_SOURCE_DIR}/common)
target_link_libraries(rfbclient PRIVATE core rdr rfb)

# libstdc++ doesn't implicitly include this, although it is very much
# required when using any of the C++ threading features (at least on
# systems where pthread is a separate library, e.g. glibc < 2.34)
if(UNIX)
  target_link_libraries(rfbclient PRIVATE pthread)
endif()

if(HAVE_VIDEO)
  target_sources(rfbserver PRIVATE AudioSource.cxx LcevcVideoEncoder.cxx
                 VideoEncoder.cxx VideoStream.cxx)
  target_sources(rfbclient PRIVATE LionVideoDecoder.cxx)
  target_sources(rfb PRIVATE Stripes.cxx VideoUdp.cxx LioncoreDispatch.cxx)
  if(LIONCORE_AVX2_STATIC)
    target_compile_definitions(rfb PRIVATE LIONCORE_AVX2_STATIC=1)
  endif()
  add_dependencies(rfb lioncore)
  target_include_directories(rfb SYSTEM PUBLIC ${LIONCORE_INCLUDE_DIR})
  target_link_libraries(rfb PRIVATE ${LIONCORE_LIBRARIES})
  if(NETTLE_FOUND)
    target_include_directories(rfb SYSTEM PUBLIC ${NETTLE_INCLUDE_DIRS})
    target_link_libraries(rfb PRIVATE ${NETTLE_LIBRARIES})
  endif()
  if(WIN32)
    target_link_libraries(rfb PRIVATE ws2_32 winmm)
  endif()
  foreach(lib rfbserver rfbclient)
    add_dependencies(${lib} lioncore)
    target_include_directories(${lib} SYSTEM PUBLIC
                               ${AVCODEC_INCLUDE_DIRS}
                               ${AVUTIL_INCLUDE_DIRS}
                               ${LIONCORE_INCLUDE_DIR})
    target_link_libraries(${lib} PRIVATE ${LIONCORE_LIBRARIES}
                          ${AVCODEC_LIBRARIES} ${AVUTIL_LIBRARIES})
    if(UNIX)
      target_link_libraries(${lib} PRIVATE pthread m)
    endif()
  endforeach()
  if(ANDROID)
    target_sources(rfbclient PRIVATE MediaCodecDecoder.cxx
                   MediaCodecStream.cxx)
    target_link_libraries(rfbclient PRIVATE mediandk)
  endif()
  if(APPLE)
    target_sources(rfbserver PRIVATE VideoToolboxEncoder.cxx)
    target_link_libraries(rfbserver PRIVATE "-framework VideoToolbox"
                          "-framework CoreMedia" "-framework CoreVideo"
                          "-framework CoreFoundation")
  endif()
endif()

if(HAVE_DEVICES)
  target_sources(rfb PRIVATE
    DeviceChannel.cxx DeviceClient.cxx DeviceForwarder.cxx Usb.cxx UsbEmulated.cxx UsbGiver.cxx UsbTaker.cxx)
  if(WIN32)
    target_sources(rfb PRIVATE UsbIp.cxx UsbWindows.cxx)
    target_link_libraries(rfb PRIVATE ws2_32 setupapi shell32 advapi32)
  else()
    target_sources(rfb PRIVATE UsbLibusb.cxx)
    target_include_directories(rfb SYSTEM PRIVATE ${LIBUSB_INCLUDE_DIRS})
    target_link_libraries(rfb PRIVATE ${LIBUSB_LIBRARIES})
  endif()
  if(UNIX AND NOT APPLE AND NOT ANDROID)
    target_sources(rfb PRIVATE UsbLinux.cxx)
  endif()
  target_include_directories(rfb SYSTEM PUBLIC ${NETTLE_INCLUDE_DIRS})
  target_link_libraries(rfb PRIVATE ${NETTLE_LIBRARIES})
  if(UNIX)
    target_link_libraries(rfb PRIVATE pthread)
  endif()
endif()

if(HAVE_H264)
  target_sources(rfbclient PRIVATE
                 H264Decoder.cxx H264DecoderContext.cxx)
  if (AVCODEC_FOUND AND AVUTIL_FOUND AND SWSCALE_FOUND)
    target_sources(rfbclient PRIVATE H264LibavDecoderContext.cxx)
    target_include_directories(rfbclient SYSTEM PUBLIC
                               ${AVCODEC_INCLUDE_DIRS}
                               ${AVUTIL_INCLUDE_DIRS}
                               ${SWSCALE_INCLUDE_DIRS})
    target_link_libraries(rfbclient PRIVATE ${AVCODEC_LIBRARIES}
                          ${AVUTIL_LIBRARIES} ${SWSCALE_LIBRARIES})
  endif()
  if(WIN32)
    target_sources(rfbclient PRIVATE H264WinDecoderContext.cxx)
    target_link_libraries(rfbclient PRIVATE ole32 mfplat mfuuid wmcodecdspuuid)
  endif()
  target_include_directories(rfbclient SYSTEM PUBLIC ${H264_INCLUDE_DIRS})
  target_link_libraries(rfbclient PRIVATE ${H264_LIBRARIES})
endif()

if(WIN32)
  target_include_directories(rfbserver PUBLIC ${CMAKE_SOURCE_DIR}/win)
  target_sources(rfbserver PRIVATE WinPasswdValidator.cxx)
endif(WIN32)

if(PAM_FOUND)
  target_sources(rfbserver PRIVATE UnixPasswordValidator.cxx)
  target_include_directories(rfbserver SYSTEM PRIVATE ${PAM_INCLUDE_DIRS})
  target_link_libraries(rfbserver PRIVATE ${PAM_LIBRARIES})
endif()

if(GNUTLS_FOUND)
  target_sources(rfbserver PRIVATE SSecurityTLS.cxx)
  target_sources(rfbclient PRIVATE CSecurityTLS.cxx)
  target_include_directories(rfbserver SYSTEM PUBLIC ${GNUTLS_INCLUDE_DIR})
  target_include_directories(rfbclient SYSTEM PUBLIC ${GNUTLS_INCLUDE_DIR})
  target_link_libraries(rfbserver PRIVATE ${GNUTLS_LIBRARIES})
  target_link_libraries(rfbclient PRIVATE ${GNUTLS_LIBRARIES})
  # FIXME: Hack to block it marking gnutls_free() as dllimport
  if(WIN32 AND BUILD_STATIC)
    target_compile_definitions(rfbserver PRIVATE GNUTLS_INTERNAL_BUILD)
    target_compile_definitions(rfbclient PRIVATE GNUTLS_INTERNAL_BUILD)
  endif()
endif()

if (NETTLE_FOUND)
  target_sources(rfbserver PRIVATE SSecurityRSAAES.cxx)
  target_sources(rfbclient PRIVATE CSecurityDH.cxx
                 CSecurityMSLogonII.cxx CSecurityRSAAES.cxx)
  target_include_directories(rfbserver SYSTEM PUBLIC ${NETTLE_INCLUDE_DIRS})
  target_include_directories(rfbclient SYSTEM PUBLIC ${NETTLE_INCLUDE_DIRS})
  target_link_libraries(rfbserver PRIVATE ${HOGWEED_LIBRARIES} ${NETTLE_LIBRARIES})
  target_link_libraries(rfbclient PRIVATE ${HOGWEED_LIBRARIES} ${NETTLE_LIBRARIES})
endif()

if(UNIX)
  libtool_create_control_file(rfb)
  libtool_create_control_file(rfbserver)
  libtool_create_control_file(rfbclient)
endif()
