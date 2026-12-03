# Standalone build for the RarityScan plugin.
#
# The plugin only needs the public header-only SDK plus nlohmann/json, so it can
# be built on its own without configuring the whole Cabbird tree.
cmake_minimum_required(VERSION 3.22)
project(CabbirdRarityScan LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
set(JSON_BuildTests OFF)
set(JSON_Install OFF)
set(JSON_MultipleHeaders OFF)
FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
    URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(nlohmann_json)

set(CABBIRD_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH "Cabbird repository root")

add_library(RarityScan SHARED plugin.cpp)
target_include_directories(RarityScan PRIVATE
    "${CABBIRD_SDK_ROOT}/include"
    "${nlohmann_json_SOURCE_DIR}/include")
# Cabbird 1.1 maps plugin images into the process by hand instead of letting
# the Windows loader do it. A hand-mapped image must not carry loader-managed
# static TLS, so the compiler's thread-safe-init epoch is turned off and
# incremental linking is turned off as well: a stale .ilk can otherwise keep a
# dead .tls section alive across rebuilds. These are the same settings the SDK's
# own plugin helper applies.
target_compile_options(RarityScan PRIVATE
    /W4
    /EHsc
    /permissive-
    $<$<COMPILE_LANGUAGE:C,CXX>:/Zc:threadSafeInit->
    $<$<COMPILE_LANGUAGE:CXX>:/utf-8>)
target_link_options(RarityScan PRIVATE /INCREMENTAL:NO)
set_target_properties(RarityScan PROPERTIES
    PREFIX ""
    OUTPUT_NAME "plugin"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/package/RarityScan"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/package/RarityScan")
