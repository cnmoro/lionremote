# The native part of the Android app. It is only built by android/app, which
# sets ANDROID_DEPS to what lion/deps/android.sh made.

set(ANDROID_DEPS "" CACHE PATH "Static libraries made by lion/deps/android.sh")
if(NOT EXISTS ${ANDROID_DEPS}/lib/libgnutls.a)
  message(FATAL_ERROR "ANDROID_DEPS has to be a directory made by lion/deps/android.sh")
endif()

set(deps ${ANDROID_DEPS}/lib)

# It is a part of libc here
add_library(pthread INTERFACE)

set(ZLIB_LIBRARIES z)
set(PIXMAN_INCLUDE_DIRS ${ANDROID_DEPS}/include/pixman-1)
set(PIXMAN_LIBRARIES ${deps}/libpixman-1.a)
set(JPEG_INCLUDE_DIR ${ANDROID_DEPS}/include)
set(JPEG_LIBRARIES ${deps}/libjpeg.a)
set(AVUTIL_INCLUDE_DIRS ${ANDROID_DEPS}/include)
set(AVUTIL_LIBRARIES ${deps}/libavutil.a m)
set(AVCODEC_INCLUDE_DIRS ${ANDROID_DEPS}/include)
set(AVCODEC_LIBRARIES ${deps}/libavcodec.a ${AVUTIL_LIBRARIES})
set(NETTLE_INCLUDE_DIRS ${ANDROID_DEPS}/include)
set(NETTLE_LIBRARIES ${deps}/libnettle.a)
set(HOGWEED_LIBRARIES ${deps}/libhogweed.a ${deps}/libnettle.a ${deps}/libgmp.a)
set(GNUTLS_INCLUDE_DIR ${ANDROID_DEPS}/include)
set(GNUTLS_LIBRARIES ${deps}/libgnutls.a ${HOGWEED_LIBRARIES})
set(LIBUSB_INCLUDE_DIRS ${ANDROID_DEPS}/include/libusb-1.0)
set(LIBUSB_LIBRARIES ${deps}/libusb-1.0.a)

set(NETTLE_FOUND 1)
set(GNUTLS_FOUND 1)
set(HAVE_NETTLE 1)
set(HAVE_GNUTLS 1)
set(HAVE_VIDEO 1)
set(HAVE_DEVICES 1)

include(${CMAKE_SOURCE_DIR}/cmake/Lioncore.cmake)

configure_file(config.h.in config.h)
add_definitions(-DHAVE_CONFIG_H)
include_directories(${CMAKE_BINARY_DIR})

add_subdirectory(common)
add_subdirectory(android/native)
