cmake_minimum_required(VERSION 3.21)
project(slidal LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE INTERNAL "" FORCE)

set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)

include(FetchContent)

find_package(Slint QUIET)
if (NOT Slint_FOUND)
  message("Slint could not be located in the CMake module search path. Downloading it from Git and building it locally")
  FetchContent_Declare(
    Slint
    GIT_REPOSITORY https://github.com/slint-ui/slint.git
    # `release/1` will auto-upgrade to the latest Slint >= 1.0.0 and < 2.0.0
    # `release/1.0` will auto-upgrade to the latest Slint >= 1.0.0 and < 1.1.0
    GIT_TAG release/1
    SOURCE_SUBDIR api/cpp
    GIT_SHALLOW    TRUE
  )
  FetchContent_MakeAvailable(Slint)
endif (NOT Slint_FOUND)

set(SAUCER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SAUCER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(NUGET NUGET-NOTFOUND CACHE FILEPATH "" FORCE)

FetchContent_Declare(
    saucer
    GIT_REPOSITORY https://github.com/saucer/saucer.git
    GIT_TAG master
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(saucer)

set(CPR_CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
set(CPR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CPR_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(CURL_ZLIB ON CACHE STRING "" FORCE)
set(CURL_ENABLE_EXPORT_TARGET OFF CACHE BOOL "" FORCE)

set(ZLIB_COMPAT ON CACHE INTERNAL "" FORCE)
set(ZLIBNG_ENABLE_TESTS OFF CACHE INTERNAL "" FORCE)
set(ZLIB_ENABLE_TESTS OFF CACHE INTERNAL "" FORCE)
FetchContent_Declare(
    zlib
    GIT_REPOSITORY https://github.com/zlib-ng/zlib-ng.git
    GIT_TAG        2.1.3
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(zlib)
set(ZLIB_INCLUDE_DIR "${zlib_BINARY_DIR}" CACHE PATH "" FORCE)
set(ZLIB_LIBRARY zlib CACHE FILEPATH "" FORCE)
add_library(ZLIB::ZLIB ALIAS zlib)

FetchContent_Declare(
    cpr
    GIT_REPOSITORY https://github.com/libcpr/cpr.git
    GIT_TAG master
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES ""
)

FetchContent_MakeAvailable(cpr)

if (TARGET libcurl_static)
    add_dependencies(libcurl_static zlib)
endif()
target_compile_definitions(cpr PUBLIC CURL_STATICLIB)

FetchContent_Declare(
    ada
    GIT_REPOSITORY https://github.com/ada-url/ada.git
    GIT_TAG v4.0.0
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(ada)

set(BUILD_TESTS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    keychain
    GIT_REPOSITORY https://github.com/hrantzsch/keychain.git
    GIT_TAG        master
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(keychain)

FetchContent_Declare(
    simdjson
    GIT_REPOSITORY https://github.com/simdjson/simdjson.git
    GIT_TAG        v5.0.5
    GIT_SHALLOW    TRUE
)

set(SIMDJSON_DEVELOPER_MODE OFF CACHE INTERNAL "")
FetchContent_MakeAvailable(simdjson)

set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    mbedtls
    URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.2.0/mbedtls-4.2.0.tar.bz2
)

FetchContent_MakeAvailable(mbedtls)

FetchContent_Declare(
    pugixml
    GIT_REPOSITORY https://github.com/zeux/pugixml.git
    GIT_TAG        master
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(pugixml)

add_executable(slidal
    src/main.cpp
    src/controllers/app-window-controller.cpp
    src/core/clipboard.cpp
    src/core/tidal/auth.cpp
    src/core/tidal/token_store.cpp
    src/core/tidal/url_policy.cpp
    src/core/tidal/json_api.cpp
    src/core/tidal/models.cpp
    src/core/tidal/client.cpp
    src/core/tidal/favorites.cpp
    src/core/tidal/collaboration.cpp
    src/core/tidal/lyrics.cpp
    src/core/tidal/playback.cpp
    src/core/audio/stream_source.cpp
    src/core/audio/dash_stream.cpp
    src/core/audio/flac_decoder.cpp
    src/core/audio/audio_engine.cpp
    src/core/image/image_store.cpp
    src/controllers/cover_loader.cpp
    src/controllers/dynamic_feed_loader.cpp
    src/controllers/library_controller.cpp
    src/controllers/library_pages_controller.cpp
    src/controllers/album_controller.cpp
    src/controllers/artist_controller.cpp
    src/controllers/search_controller.cpp
    src/controllers/player_controller.cpp
    src/controllers/lyrics_controller.cpp
    src/controllers/playlist_controller.cpp
    src/controllers/settings_controller.cpp
    src/core/audio/aac_mft.cpp
    src/core/audio/fmp4_demux.cpp
    src/core/audio/fmp4_decoder.cpp
    src/core/video/video_engine.cpp
    src/core/video/frame_swizzle.cpp
    src/core/app_paths.cpp
    src/core/settings/settings_store.cpp)

slint_target_sources(slidal ui/app-window.slint)
set_property(TARGET slidal PROPERTY SLINT_EMBED_RESOURCES embed-files)

target_precompile_headers(slidal PRIVATE
    <algorithm>
    <chrono>
    <memory>
    <string>
    <unordered_map>
    <vector>
    <slint.h>
    <cpr/cpr.h>
    <simdjson.h>)

target_compile_definitions(slidal PRIVATE NOMINMAX)
target_compile_options(slidal PRIVATE /utf-8 /permissive- /MP)
target_include_directories(slidal PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
target_link_libraries(slidal PRIVATE Slint::Slint saucer::saucer cpr::cpr ada simdjson::simdjson keychain mbedtls pugixml::pugixml ole32 mfplat mfuuid d3d11 dxgi)

# On Windows, copy the Slint DLL next to the application binary so that it's found.
if (WIN32)
    target_sources(slidal PRIVATE src/core/text_collation_win.cpp src/core/file_picker_win.cpp src/core/media/media_controls_win.cpp src/core/power/power_monitor_win.cpp src/core/audio/default_device_monitor_win.cpp)
    target_link_libraries(slidal PRIVATE comctl32 shell32 windowsapp powrprof)
    add_custom_command(TARGET slidal POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_RUNTIME_DLLS:slidal> $<TARGET_FILE_DIR:slidal> COMMAND_EXPAND_LISTS)
endif()

add_executable(api_probe src/tools/api_probe.cpp src/core/tidal/models.cpp src/core/tidal/lyrics.cpp src/core/tidal/token_store.cpp src/core/tidal/auth.cpp src/core/tidal/url_policy.cpp src/core/tidal/json_api.cpp src/core/tidal/collaboration.cpp src/core/tidal/playback.cpp src/core/audio/stream_source.cpp src/core/video/frame_swizzle.cpp src/core/video/video_engine.cpp src/core/app_paths.cpp src/core/image/image_store.cpp src/core/text_collation_win.cpp)
target_compile_definitions(api_probe PRIVATE NOMINMAX)
target_compile_options(api_probe PRIVATE /utf-8 /permissive-)
target_include_directories(api_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
target_link_libraries(api_probe PRIVATE cpr::cpr ada::ada simdjson::simdjson keychain mbedtls pugixml::pugixml mfplat mfuuid d3d11 dxgi ole32 windowscodecs)

add_executable(rb_selftest src/tools/rb_selftest.cpp)
target_compile_definitions(rb_selftest PRIVATE NOMINMAX)
target_compile_options(rb_selftest PRIVATE /utf-8 /permissive-)
target_include_directories(rb_selftest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
