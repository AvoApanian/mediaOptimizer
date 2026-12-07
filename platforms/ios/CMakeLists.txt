cmake_minimum_required(VERSION 3.20)

project(mediaOptimizerIOS LANGUAGES C CXX)

include(ExternalProject)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
    message(FATAL_ERROR "This project must be configured for iOS.")
endif()

if(NOT CMAKE_OSX_SYSROOT MATCHES "iphone")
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
