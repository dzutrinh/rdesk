cmake_minimum_required(VERSION 3.20)
project(rdesk VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(APPLE)
  enable_language(OBJCXX)
  set(CMAKE_OBJCXX_STANDARD 20)
  set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(TURBOJPEG REQUIRED IMPORTED_TARGET libturbojpeg)
pkg_check_modules(SODIUM REQUIRED IMPORTED_TARGET libsodium)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavutil libswscale)
find_package(SDL3 REQUIRED CONFIG)

# Dear ImGui (GUI app). Pinned release; fetched at configure time.
include(FetchContent)
FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG        v1.92.9
  GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(imgui)
add_library(imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp
)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_link_libraries(imgui PUBLIC SDL3::SDL3)

# ---- shared code (portable: Windows + macOS) ---------------------------------
add_library(rdesk_common STATIC
  src/common/net.cpp
  src/common/jpeg.cpp
  src/common/secure.cpp
  src/common/video.cpp
  src/common/clip_transfer.cpp
  src/common/discovery.cpp
  src/host/file_receiver.cpp
)
if(WIN32)
  target_sources(rdesk_common PRIVATE src/common/clipfiles_win.cpp)
elseif(APPLE)
  target_sources(rdesk_common PRIVATE src/common/clipfiles_mac.mm src/common/paths_mac.mm)
  target_compile_options(rdesk_common PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_link_libraries(rdesk_common PUBLIC "-framework AppKit")
else()
  target_sources(rdesk_common PRIVATE src/common/clipfiles_none.cpp)
endif()
target_include_directories(rdesk_common PUBLIC src)
target_link_libraries(rdesk_common PUBLIC PkgConfig::TURBOJPEG PkgConfig::SODIUM PkgConfig::FFMPEG)
if(WIN32)
  target_link_libraries(rdesk_common PUBLIC ws2_32 ole32 shell32 uuid)
  target_compile_definitions(rdesk_common PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(rdesk_common PUBLIC -Wall -Wextra)
endif()

# ---- host: the machine being controlled --------------------------------------
if(WIN32)
  add_library(rdesk_host STATIC
    src/host/host_server.cpp
    src/host/capture_win.cpp
    src/host/input_win.cpp
    src/host/clipboard_win.cpp
  )
  target_link_libraries(rdesk_host PUBLIC rdesk_common d3d11 dxgi)
  add_executable(rdesk-host src/host/main.cpp)
  target_link_libraries(rdesk-host PRIVATE rdesk_host)
elseif(APPLE)
  add_library(rdesk_host STATIC
    src/host/host_server.cpp
    src/host/capture_mac.mm
    src/host/input_mac.mm
    src/host/clipboard_mac.mm
  )
  target_compile_options(rdesk_host PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_link_libraries(rdesk_host PUBLIC rdesk_common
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
  add_executable(rdesk-host src/host/main.cpp)
  target_link_libraries(rdesk-host PRIVATE rdesk_host)
endif()

# ---- viewer: the machine doing the controlling -------------------------------
add_library(rdesk_viewer STATIC src/viewer/viewer_session.cpp src/viewer/file_sender.cpp)
target_link_libraries(rdesk_viewer PUBLIC rdesk_common SDL3::SDL3)
if(APPLE)
  target_sources(rdesk_viewer PRIVATE src/viewer/menu_keys_mac.mm)
  target_compile_options(rdesk_viewer PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_link_libraries(rdesk_viewer PUBLIC "-framework AppKit")
else()
  target_sources(rdesk_viewer PRIVATE src/viewer/menu_keys_none.cpp)
endif()
add_executable(rdesk-viewer src/viewer/main.cpp)
target_link_libraries(rdesk-viewer PRIVATE rdesk_viewer)

# ---- tests --------------------------------------------------------------------
enable_testing()
add_executable(rdesk-tests tests/sanitize_test.cpp)
target_link_libraries(rdesk-tests PRIVATE rdesk_common)
add_test(NAME sanitize COMMAND rdesk-tests)

# ---- rdesk: the GUI app (share this computer + control others) ----------------
add_executable(rdesk WIN32 MACOSX_BUNDLE
  src/app/main.cpp src/app/home.cpp src/app/settings.cpp src/app/ui.cpp)
target_link_libraries(rdesk PRIVATE rdesk_viewer imgui)
if(APPLE)
  # rdesk.app: with an identity of its own, it gets its own permissions instead of Terminal's.
  set(RDESK_SIGN_IDENTITY "-" CACHE STRING
      "Certificate in the keychain that signs rdesk.app. \"-\" signs without one: then macOS wants every new build approved again")
  set(plist ${CMAKE_CURRENT_BINARY_DIR}/Info.plist)
  set(icon ${CMAKE_CURRENT_SOURCE_DIR}/src/app/icon/rdesk.icns)
  configure_file(src/app/Info.plist.in ${plist})
  set_target_properties(rdesk PROPERTIES MACOSX_BUNDLE_INFO_PLIST ${plist} LINK_DEPENDS "${plist};${icon}")
  add_custom_command(TARGET rdesk POST_BUILD
    # CMake writes it too, but not again after someone moved the app to Applications.
    COMMAND ${CMAKE_COMMAND} -E copy ${plist} $<TARGET_BUNDLE_CONTENT_DIR:rdesk>
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_BUNDLE_CONTENT_DIR:rdesk>/Resources
    COMMAND ${CMAKE_COMMAND} -E copy ${icon} $<TARGET_BUNDLE_CONTENT_DIR:rdesk>/Resources
    # A half-signed app must not stay behind: Ninja could take it for finished.
    COMMAND sh -c "codesign --force --sign \"$1\" \"$2\" || { rm -rf \"$2\"; exit 1; }"
            sign ${RDESK_SIGN_IDENTITY} $<TARGET_BUNDLE_DIR:rdesk>
    COMMENT "Signing rdesk.app" VERBATIM)
elseif(WIN32)
  target_sources(rdesk PRIVATE src/app/rdesk.rc)  # the icon
  set_source_files_properties(src/app/rdesk.rc PROPERTIES
    OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/app/icon/rdesk.ico)
endif()
if(TARGET rdesk_host)
  target_sources(rdesk PRIVATE src/app/tray.cpp)
  if(APPLE)
    target_sources(rdesk PRIVATE src/app/tray_icon_mac.mm)
    target_compile_options(rdesk PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  else()
    target_sources(rdesk PRIVATE src/app/tray_icon_sdl.cpp)
  endif()
  target_link_libraries(rdesk PRIVATE rdesk_host)
  target_compile_definitions(rdesk PRIVATE RDESK_HAS_HOST=1)
else()
  target_compile_definitions(rdesk PRIVATE RDESK_HAS_HOST=0)
endif()

# ---- Windows: a folder that starts with a double click -----------------------
# cmake --install build --prefix dist  →  dist/rdesk.exe (+ CLI tools) and every MSYS2 DLL they
# load, so nothing needs C:\msys64\mingw64\bin on PATH. Windows' own DLLs stay out.
if(WIN32)
  get_filename_component(RDESK_MINGW_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)
  install(TARGETS rdesk rdesk-host rdesk-viewer
    RUNTIME_DEPENDENCIES
      PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-"
      POST_EXCLUDE_REGEXES "[/\\\\][Ww][Ii][Nn][Dd][Oo][Ww][Ss][/\\\\]"
      DIRECTORIES "${RDESK_MINGW_BIN}"
    RUNTIME DESTINATION .)
endif()
