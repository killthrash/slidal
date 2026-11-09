include(FetchContent)

set(SLINT_FEATURE_RENDERER_SKIA ON)
set(SLINT_FEATURE_RENDERER_FEMTOVG OFF)
if (CMAKE_BUILD_TYPE STREQUAL "Debug")
  set(SLINT_FEATURE_MCP ON)
  set(SLINT_FEATURE_SYSTEM_TESTING ON)
  set(SLINT_FEATURE_LIVE_PREVIEW ON)
else()
  set(SLINT_FEATURE_MCP OFF)
  set(SLINT_FEATURE_SYSTEM_TESTING OFF)
  set(SLINT_FEATURE_LIVE_PREVIEW OFF)
  set(SLINT_FEATURE_INTERPRETER OFF)
endif()

FetchContent_Declare(
  Slint
  GIT_REPOSITORY https://github.com/slint-ui/slint.git
  # `release/1` will auto-upgrade to the latest Slint >= 1.0.0 and < 2.0.0
  # `release/1.0` will auto-upgrade to the latest Slint >= 1.0.0 and < 1.1.0
  GIT_TAG release/1
  SOURCE_SUBDIR api/cpp
  GIT_SHALLOW    TRUE
)
set(BUILD_SHARED_LIBS ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(Slint)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

if (TARGET slint_cpp)
    corrosion_add_target_rustflags(slint_cpp "-Ctarget-feature=+crt-static")
endif()

get_target_property(SLIDAL_SLINT_FEATURES Slint::Slint SLINT_ENABLED_FEATURES)
if (CMAKE_BUILD_TYPE STREQUAL "Debug")
  if (NOT "MCP" IN_LIST SLIDAL_SLINT_FEATURES)
    message(FATAL_ERROR "Debug build requires a Slint with the MCP feature enabled; got: ${SLIDAL_SLINT_FEATURES}")
  endif()
  foreach(slidal_slint_crate slint_cpp slint-cpp slint-compiler slint_compiler)
    if (TARGET ${slidal_slint_crate})
      set_property(TARGET ${slidal_slint_crate} PROPERTY INTERFACE_CORROSION_CARGO_PROFILE release)
    endif()
  endforeach()
elseif ("MCP" IN_LIST SLIDAL_SLINT_FEATURES)
  message(FATAL_ERROR "Release build must not embed the Slint MCP debug server; got: ${SLIDAL_SLINT_FEATURES}")
endif()

set(SAUCER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SAUCER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(NUGET NUGET-NOTFOUND CACHE FILEPATH "" FORCE)

FetchContent_Declare(
    saucer
    GIT_REPOSITORY https://github.com/saucer/saucer.git
    GIT_TAG        v8.0.5
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(saucer)

set(CPR_CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
set(CPR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CPR_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(CURL_ZLIB ON CACHE STRING "" FORCE)
set(CURL_ENABLE_EXPORT_TARGET OFF CACHE BOOL "" FORCE)

set(ZLIB_COMPAT ON CACHE INTERNAL "" FORCE)
FetchContent_Declare(
    zlib
    URL https://github.com/zlib-ng/zlib-ng/archive/2.3.3.tar.gz
    URL_HASH SHA256=f9c65aa9c852eb8255b636fd9f07ce1c406f061ec19a2e7d508b318ca0c907d1
)
FetchContent_MakeAvailable(zlib)
set(ZLIB_INCLUDE_DIR "${zlib_BINARY_DIR}" CACHE PATH "" FORCE)
set(ZLIB_LIBRARY zlib-ng CACHE FILEPATH "" FORCE)
add_library(ZLIB::ZLIB ALIAS zlib-ng)

FetchContent_Declare(
    cpr
    GIT_REPOSITORY https://github.com/libcpr/cpr.git
    GIT_TAG        1.15.1
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES ""
)

FetchContent_MakeAvailable(cpr)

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
    GIT_TAG        v1.3.1
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(keychain)

FetchContent_Declare(
    simdjson
    GIT_REPOSITORY https://github.com/simdjson/simdjson.git
    GIT_TAG        v5.1.1
    GIT_SHALLOW    TRUE
)

set(SIMDJSON_DEVELOPER_MODE OFF CACHE INTERNAL "" FORCE)
FetchContent_MakeAvailable(simdjson)

set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    mbedtls
    URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.2.0/mbedtls-4.2.0.tar.bz2
    URL_HASH SHA256=2bed9d713b4668f76553b097e72b8aa30bc8f112a940d7ae228d524bbde6ffea
)

FetchContent_MakeAvailable(mbedtls)

FetchContent_Declare(
    pugixml
    GIT_REPOSITORY https://github.com/zeux/pugixml.git
    GIT_TAG        v1.16
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(pugixml)

add_library(faad STATIC
    third_party/faad/libfaad/asc.c
    third_party/faad/libfaad/bits.c
    third_party/faad/libfaad/coupling.c
    third_party/faad/libfaad/decoder.c
    third_party/faad/libfaad/dequant.c
    third_party/faad/libfaad/huffman.c
    third_party/faad/libfaad/imdct.c
    third_party/faad/libfaad/ps.c
    third_party/faad/libfaad/sbr.c
    third_party/faad/libfaad/sbr_dec_tables.c
    third_party/faad/libfaad/stereo.c
    third_party/faad/libfaad/syntax.c
    third_party/faad/libfaad/tns.c
    third_party/faad/common/fft.c
    third_party/faad/common/sbr_tables.c
    third_party/faad/common/sfb_tables.c)
target_include_directories(faad PUBLIC third_party/faad/include)
target_include_directories(faad PRIVATE third_party/faad/libfaad third_party/faad/common)
target_compile_definitions(faad PRIVATE COMMON_PREFIX=faad_)
set_property(TARGET faad PROPERTY C_STANDARD 11)

set(BUILD_APPS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    Bento4
    GIT_REPOSITORY https://github.com/axiomatic-systems/Bento4.git
    GIT_TAG        v1.6.0-641
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(Bento4)
