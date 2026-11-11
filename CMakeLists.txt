cmake_minimum_required(VERSION 3.21)
project(slidal LANGUAGES C CXX)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE INTERNAL "" FORCE)

include(third_party/CMakeLists.txt)

add_executable(slidal WIN32
    src/main.cpp
    src/controllers/app-window-controller.cpp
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
    src/core/audio/aac_decoder.cpp
    src/core/audio/fmp4_demux.cpp
    src/core/audio/fmp4_decoder.cpp
    src/core/video/frame_swizzle.cpp
    src/core/settings/settings_store.cpp
    src/core/recents_store.cpp)

cmake_host_system_information(RESULT HOST_LOGICAL_CORES QUERY NUMBER_OF_LOGICAL_CORES)

if(NOT HOST_LOGICAL_CORES OR HOST_LOGICAL_CORES LESS 1)
    set(HOST_LOGICAL_CORES 4)
endif()

slint_target_sources(slidal ui/app-window.slint COMPILATION_UNITS ${HOST_LOGICAL_CORES})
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

target_link_libraries(slidal PRIVATE Slint::Slint saucer::saucer ap4 cpr::cpr ada::ada simdjson::simdjson keychain mbedtls pugixml::pugixml faad)

# On Windows, copy the Slint DLL next to the application binary so that it's found.
if (WIN32)
    add_custom_command(TARGET slidal POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:slint_cpp-shared>" "$<TARGET_FILE_DIR:slidal>")
    target_sources(slidal PRIVATE src/core/clipboard_win.cpp src/core/app_paths_win.cpp src/core/text_collation_win.cpp src/core/file_picker_win.cpp src/core/webview_runtime_win.cpp src/core/media/media_controls_win.cpp src/core/power/power_monitor_win.cpp src/core/audio/default_device_monitor_win.cpp src/core/video/video_engine_win.cpp src/core/single_instance_win.cpp)
    target_link_libraries(slidal PRIVATE comctl32 dwmapi shell32 advapi32 windowsapp powrprof gdi32 user32 ole32 mfplat mfuuid d3d11 dxgi)
endif()

add_executable(api_probe src/tools/api_probe.cpp src/core/tidal/models.cpp src/core/tidal/lyrics.cpp src/core/tidal/token_store.cpp src/core/tidal/auth.cpp src/core/tidal/url_policy.cpp src/core/tidal/json_api.cpp src/core/tidal/collaboration.cpp src/core/tidal/playback.cpp src/core/audio/stream_source.cpp src/core/audio/dash_stream.cpp src/core/audio/fmp4_demux.cpp src/core/video/frame_swizzle.cpp src/core/video/video_engine_win.cpp src/core/app_paths_win.cpp src/core/image/image_store.cpp src/core/text_collation_win.cpp)
target_compile_definitions(api_probe PRIVATE NOMINMAX)
target_compile_options(api_probe PRIVATE /utf-8 /permissive-)
target_include_directories(api_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
target_link_libraries(api_probe PRIVATE ap4 cpr::cpr ada::ada simdjson::simdjson keychain mbedtls pugixml::pugixml faad)
if (WIN32)
    target_link_libraries(api_probe PRIVATE mfplat mfuuid d3d11 dxgi ole32 windowscodecs)
endif()
