cmake_minimum_required(VERSION 3.20)

project(mediaOptimizerIOS LANGUAGES C CXX OBJCXX)

include(ExternalProject)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_OBJCXX_STANDARD 17)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_EXTENSIONS OFF)

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
    message(FATAL_ERROR "This project must be configured for iOS.")
endif()

string(TOLOWER "${CMAKE_OSX_SYSROOT}" IOS_SDK_PATH_LOWER)

if(NOT IOS_SDK_PATH_LOWER MATCHES "iphone")
    message(FATAL_ERROR "An iOS SDK must be selected.")
endif()

message(STATUS "Target: iOS")
message(STATUS "SDK: ${CMAKE_OSX_SYSROOT}")
message(STATUS "Architecture: ${CMAKE_OSX_ARCHITECTURES}")
message(STATUS "Deployment target: ${CMAKE_OSX_DEPLOYMENT_TARGET}")

# --------------------------------------------------
# libjpeg-turbo
# --------------------------------------------------

set(JPEG_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/libjpeg-turbo")
set(JPEG_INSTALL_DIR "${CMAKE_BINARY_DIR}/_deps/jpeg-install")

if(NOT EXISTS "${JPEG_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "libjpeg-turbo source directory not found.")
endif()

ExternalProject_Add(libjpeg_turbo_external
    SOURCE_DIR "${JPEG_SOURCE_DIR}"
    BINARY_DIR "${CMAKE_BINARY_DIR}/_deps/jpeg-build"
    INSTALL_DIR "${JPEG_INSTALL_DIR}"

    CMAKE_GENERATOR "${CMAKE_GENERATOR}"

    CMAKE_ARGS
        -DCMAKE_SYSTEM_NAME=iOS
        -DCMAKE_SYSTEM_PROCESSOR=arm64
        -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
        -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
        -DCMAKE_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}
        -DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}
        -DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}
        -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>
        -DCMAKE_BUILD_TYPE=Release
        -DENABLE_SHARED=OFF
        -DENABLE_STATIC=ON
        -DWITH_SIMD=OFF
        -DWITH_TURBOJPEG=OFF
        -DWITH_TOOLS=OFF
        -DWITH_TESTS=OFF
        -DWITH_FUZZ=OFF

    BUILD_COMMAND
        ${CMAKE_COMMAND} --build <BINARY_DIR> --config Release --parallel

    INSTALL_COMMAND
        ${CMAKE_COMMAND} --install <BINARY_DIR> --config Release

    UPDATE_COMMAND ""
)

file(MAKE_DIRECTORY "${JPEG_INSTALL_DIR}/include")

add_library(jpeg_static_ios STATIC IMPORTED GLOBAL)

set_target_properties(jpeg_static_ios PROPERTIES
    IMPORTED_LOCATION "${JPEG_INSTALL_DIR}/lib/libjpeg.a"
    INTERFACE_INCLUDE_DIRECTORIES "${JPEG_INSTALL_DIR}/include"
)


# --------------------------------------------------
# libpng
# --------------------------------------------------

set(PNG_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/libpng")
set(PNG_INSTALL_DIR "${CMAKE_BINARY_DIR}/_deps/png-install")

if(NOT EXISTS "${PNG_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "libpng source directory not found.")
endif()

ExternalProject_Add(libpng_external
    SOURCE_DIR "${PNG_SOURCE_DIR}"
    BINARY_DIR "${CMAKE_BINARY_DIR}/_deps/png-build"
    INSTALL_DIR "${PNG_INSTALL_DIR}"

    CMAKE_GENERATOR "${CMAKE_GENERATOR}"

    CMAKE_ARGS
        -DCMAKE_SYSTEM_NAME=iOS
        -DCMAKE_SYSTEM_PROCESSOR=arm64
        -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
        -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
        -DCMAKE_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}
        -DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}
        -DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}
        -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>
        -DCMAKE_BUILD_TYPE=Release
        -DZLIB_INCLUDE_DIR=${CMAKE_OSX_SYSROOT}/usr/include
        -DZLIB_LIBRARY_RELEASE=${CMAKE_OSX_SYSROOT}/usr/lib/libz.tbd
        -DPNG_SHARED=OFF
        -DPNG_STATIC=ON
        -DPNG_TESTS=OFF
        -DPNG_TOOLS=OFF
        -DPNG_FRAMEWORK=OFF
        -DPNG_HARDWARE_OPTIMIZATIONS=OFF

    BUILD_COMMAND
        ${CMAKE_COMMAND} --build <BINARY_DIR> --config Release --parallel

    INSTALL_COMMAND
        ${CMAKE_COMMAND} --install <BINARY_DIR> --config Release

    UPDATE_COMMAND ""

    BUILD_BYPRODUCTS
        "${PNG_INSTALL_DIR}/lib/libpng16.a"
)

file(MAKE_DIRECTORY "${PNG_INSTALL_DIR}/include")

add_library(png_static_ios STATIC IMPORTED GLOBAL)

set_target_properties(png_static_ios PROPERTIES
    IMPORTED_LOCATION "${PNG_INSTALL_DIR}/lib/libpng16.a"
    INTERFACE_INCLUDE_DIRECTORIES "${PNG_INSTALL_DIR}/include"
    INTERFACE_LINK_LIBRARIES z
)

# --------------------------------------------------
# iOS JPEG sources
# --------------------------------------------------

add_library(mediaOptimizer_ios_jpeg STATIC
    src/codecs/jpeg.cpp
    src/codecs/metadata_jpeg.cpp
)

add_dependencies(mediaOptimizer_ios_jpeg libjpeg_turbo_external)

target_include_directories(mediaOptimizer_ios_jpeg
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(mediaOptimizer_ios_jpeg
    PRIVATE
        jpeg_static_ios
        m
)

set_target_properties(mediaOptimizer_ios_jpeg PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/artifacts"
    ARCHIVE_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/artifacts"
)

message(STATUS "iOS JPEG target configured successfully.")

# --------------------------------------------------
# iOS PNG sources
# --------------------------------------------------

add_library(mediaOptimizer_ios_png STATIC
    src/metadata_png.cpp
    src/png.cpp
)

add_dependencies(mediaOptimizer_ios_png
    libpng_external
)

target_include_directories(mediaOptimizer_ios_png
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(mediaOptimizer_ios_png
    PRIVATE
        png_static_ios
        z
)

set_target_properties(mediaOptimizer_ios_png PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/artifacts"
    ARCHIVE_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/artifacts"
)

message(STATUS "iOS PNG target configured successfully.")


# --------------------------------------------------
# libwebp
# --------------------------------------------------

set(WEBP_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/libwebp")
set(WEBP_INSTALL_DIR "${CMAKE_BINARY_DIR}/_deps/webp-install")

if(NOT EXISTS "${WEBP_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "libwebp source directory not found.")
endif()

ExternalProject_Add(libwebp_external
    SOURCE_DIR "${WEBP_SOURCE_DIR}"
    BINARY_DIR "${CMAKE_BINARY_DIR}/_deps/webp-build"
    INSTALL_DIR "${WEBP_INSTALL_DIR}"

    CMAKE_GENERATOR "${CMAKE_GENERATOR}"

    CMAKE_ARGS
        -DCMAKE_SYSTEM_NAME=iOS
        -DCMAKE_SYSTEM_PROCESSOR=arm64
        -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
        -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
        -DCMAKE_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}
        -DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}
        -DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}
        -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>
        -DCMAKE_INSTALL_LIBDIR=lib
        -DCMAKE_INSTALL_INCLUDEDIR=include
        -DCMAKE_BUILD_TYPE=Release
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON
        -DBUILD_SHARED_LIBS=OFF
        -DWEBP_LINK_STATIC=ON
        -DWEBP_ENABLE_SIMD=ON
        -DWEBP_BUILD_ANIM_UTILS=OFF
        -DWEBP_BUILD_CWEBP=OFF
        -DWEBP_BUILD_DWEBP=OFF
        -DWEBP_BUILD_GIF2WEBP=OFF
        -DWEBP_BUILD_IMG2WEBP=OFF
        -DWEBP_BUILD_VWEBP=OFF
        -DWEBP_BUILD_WEBPINFO=OFF
        -DWEBP_BUILD_LIBWEBPMUX=OFF
        -DWEBP_BUILD_WEBPMUX=OFF
        -DWEBP_BUILD_EXTRAS=OFF
        -DWEBP_BUILD_FUZZTEST=OFF

    BUILD_COMMAND
        ${CMAKE_COMMAND} --build <BINARY_DIR> --config Release --parallel

    INSTALL_COMMAND
        ${CMAKE_COMMAND} --install <BINARY_DIR> --config Release

    UPDATE_COMMAND ""

    BUILD_BYPRODUCTS
        "${WEBP_INSTALL_DIR}/lib/libsharpyuv.a"
        "${WEBP_INSTALL_DIR}/lib/libwebp.a"
        "${WEBP_INSTALL_DIR}/lib/libwebpdemux.a"
)

file(MAKE_DIRECTORY "${WEBP_INSTALL_DIR}/include")

add_library(sharpyuv_static_ios STATIC IMPORTED GLOBAL)

set_target_properties(sharpyuv_static_ios PROPERTIES
    IMPORTED_LOCATION "${WEBP_INSTALL_DIR}/lib/libsharpyuv.a"
    INTERFACE_INCLUDE_DIRECTORIES "${WEBP_INSTALL_DIR}/include"
)

add_library(webp_static_ios STATIC IMPORTED GLOBAL)

set_target_properties(webp_static_ios PROPERTIES
    IMPORTED_LOCATION "${WEBP_INSTALL_DIR}/lib/libwebp.a"
    INTERFACE_INCLUDE_DIRECTORIES "${WEBP_INSTALL_DIR}/include"
    INTERFACE_LINK_LIBRARIES sharpyuv_static_ios
)

add_library(webpdemux_static_ios STATIC IMPORTED GLOBAL)

set_target_properties(webpdemux_static_ios PROPERTIES
    IMPORTED_LOCATION "${WEBP_INSTALL_DIR}/lib/libwebpdemux.a"
    INTERFACE_INCLUDE_DIRECTORIES "${WEBP_INSTALL_DIR}/include"
    INTERFACE_LINK_LIBRARIES webp_static_ios
)

# --------------------------------------------------
# iOS WebP sources
# --------------------------------------------------

add_library(mediaOptimizer_ios_webp STATIC
    src/codecs/webp.cpp
    src/codecs/metadata_webp.cpp
)

add_dependencies(mediaOptimizer_ios_webp
    libwebp_external
)

target_include_directories(mediaOptimizer_ios_webp
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(mediaOptimizer_ios_webp
    PRIVATE
        webpdemux_static_ios
        webp_static_ios
        sharpyuv_static_ios
)

set_target_properties(mediaOptimizer_ios_webp PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/artifacts"
    ARCHIVE_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/artifacts"
)

message(STATUS "iOS WebP target configured successfully.")

# --------------------------------------------------
# Complete iOS image optimizer
# --------------------------------------------------

add_library(mediaOptimizer_ios STATIC
    src/ios_image_optimizer.cpp
    src/image_resize.cpp
    src/ios_video_optimizer.mm
)

set_source_files_properties(src/ios_video_optimizer.mm PROPERTIES
    COMPILE_FLAGS "-fobjc-arc"
)

find_library(AVFOUNDATION_FRAMEWORK AVFoundation REQUIRED)
find_library(COREMEDIA_FRAMEWORK CoreMedia REQUIRED)
find_library(COREVIDEO_FRAMEWORK CoreVideo REQUIRED)
find_library(COREIMAGE_FRAMEWORK CoreImage REQUIRED)
find_library(COREGRAPHICS_FRAMEWORK CoreGraphics REQUIRED)
find_library(VIDEOTOOLBOX_FRAMEWORK VideoToolbox REQUIRED)
find_library(AUDIOTOOLBOX_FRAMEWORK AudioToolbox REQUIRED)
find_library(FOUNDATION_FRAMEWORK Foundation REQUIRED)

add_library(mediaOptimizer::ios ALIAS mediaOptimizer_ios)

add_dependencies(mediaOptimizer_ios
    mediaOptimizer_ios_jpeg
    mediaOptimizer_ios_png
    mediaOptimizer_ios_webp
)

target_include_directories(mediaOptimizer_ios
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(mediaOptimizer_ios
    PRIVATE
        mediaOptimizer_ios_jpeg
        mediaOptimizer_ios_png
        mediaOptimizer_ios_webp
        ${AVFOUNDATION_FRAMEWORK}
        ${COREMEDIA_FRAMEWORK}
        ${COREVIDEO_FRAMEWORK}
        ${COREIMAGE_FRAMEWORK}
        ${COREGRAPHICS_FRAMEWORK}
        ${VIDEOTOOLBOX_FRAMEWORK}
        ${AUDIOTOOLBOX_FRAMEWORK}
        ${FOUNDATION_FRAMEWORK}
)

set_target_properties(mediaOptimizer_ios PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/artifacts"
    ARCHIVE_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/artifacts"
)

message(STATUS "Complete iOS image optimizer configured successfully.")

# --------------------------------------------------
# iOS Video Runtime Test App
# --------------------------------------------------

find_library(UIKIT_FRAMEWORK UIKit REQUIRED)

set(IOS_VIDEO_TEST_FIXTURE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/esh.mp4"
)

set_source_files_properties(
    "${IOS_VIDEO_TEST_FIXTURE}"
    PROPERTIES
        MACOSX_PACKAGE_LOCATION Resources
)

add_executable(mediaOptimizer_ios_video_test MACOSX_BUNDLE
    tests/video_runtime_test.mm
    "${IOS_VIDEO_TEST_FIXTURE}"
)

set_source_files_properties(
    tests/video_runtime_test.mm
    PROPERTIES
        COMPILE_FLAGS "-fobjc-arc"
)

set_target_properties(mediaOptimizer_ios_video_test PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/Info.plist"
    XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED "NO"
)

target_link_libraries(mediaOptimizer_ios_video_test
    PRIVATE
        mediaOptimizer_ios
        ${UIKIT_FRAMEWORK}
)

message(STATUS "iOS video runtime test app configured successfully.")
