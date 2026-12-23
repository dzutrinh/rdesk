cmake_minimum_required(VERSION 3.20)
project(rdesk VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(TURBOJPEG REQUIRED IMPORTED_TARGET libturbojpeg)
pkg_check_modules(SODIUM REQUIRED IMPORTED_TARGET libsodium)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavutil libswscale)
find_package(SDL3 REQUIRED CONFIG)

# ---- shared code (portable: Windows + macOS) ---------------------------------
add_library(rdesk_common STATIC
  src/common/net.cpp
  src/common/jpeg.cpp
  src/common/secure.cpp
  src/common/video.cpp
)
target_include_directories(rdesk_common PUBLIC src)
target_link_libraries(rdesk_common PUBLIC PkgConfig::TURBOJPEG PkgConfig::SODIUM PkgConfig::FFMPEG)
if(WIN32)
  target_link_libraries(rdesk_common PUBLIC ws2_32)
  target_compile_definitions(rdesk_common PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(rdesk_common PUBLIC -Wall -Wextra)
endif()

# ---- host: the machine being controlled --------------------------------------
if(WIN32)
  add_executable(rdesk-host
    src/host/main.cpp
    src/host/capture_win.cpp
    src/host/input_win.cpp
    src/host/clipboard_win.cpp
    src/host/file_receiver.cpp
  )
  target_link_libraries(rdesk-host PRIVATE rdesk_common d3d11 dxgi)
elseif(APPLE)
  enable_language(OBJCXX)
  set(CMAKE_OBJCXX_STANDARD 20)
  set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
  add_executable(rdesk-host
    src/host/main.cpp
    src/host/capture_mac.mm
    src/host/input_mac.mm
    src/host/clipboard_mac.mm
    src/host/file_receiver.cpp
  )
  target_compile_options(rdesk-host PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_link_libraries(rdesk-host PRIVATE rdesk_common
    "-framework ScreenCaptureKit"
    "-framework CoreGraphics"
    "-framework CoreMedia"
    "-framework CoreVideo"
    "-framework Foundation"
    "-framework ApplicationServices"
    "-framework AppKit"
    "-framework Carbon"
    "-framework IOKit"
  )
endif()

# ---- viewer: the machine doing the controlling -------------------------------
add_executable(rdesk-viewer src/viewer/main.cpp src/viewer/file_sender.cpp)
target_link_libraries(rdesk-viewer PRIVATE rdesk_common SDL3::SDL3)

# ---- tests --------------------------------------------------------------------
enable_testing()
add_executable(rdesk-tests tests/sanitize_test.cpp src/host/file_receiver.cpp)
target_link_libraries(rdesk-tests PRIVATE rdesk_common)
add_test(NAME sanitize COMMAND rdesk-tests)
