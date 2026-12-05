cmake_minimum_required(VERSION 3.24)
project(mxl-talktome-bridge VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TTB_BUILD_TESTS "Build unit tests" ON)
option(TTB_WITH_NMOS "Link Sony nmos-cpp" OFF)
set(NMOS_CPP_DIR "" CACHE PATH "Path to sony/nmos-cpp Development/")

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(OPUS REQUIRED IMPORTED_TARGET opus)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)

# Everything that needs neither MXL nor nmos-cpp: unit-testable without the media stack.
add_library(ttb-core STATIC
    src/util/sha1.cpp
    src/util/uuid.cpp
    src/util/logging.cpp
    src/util/net.cpp
    src/config/config.cpp
    src/config/store.cpp
    src/ttm/http.cpp
    src/ttm/sse.cpp
    src/ttm/api.cpp
    src/rtp/rtp.cpp
    src/rtp/h264.cpp
    src/audio/opus.cpp
    src/audio/jitter.cpp
    src/tally/tsl.cpp
    src/tally/talktome_tally.cpp
    src/bridge/volume.cpp
    src/nmos/ids.cpp
    src/media/format.cpp
)
target_include_directories(ttb-core PUBLIC src third_party)
target_link_libraries(ttb-core PUBLIC Threads::Threads PkgConfig::OPUS PkgConfig::CURL)
target_compile_options(ttb-core PRIVATE -Wall -Wextra -Wno-unused-parameter)

if(TTB_BUILD_TESTS)
    enable_testing()
    add_executable(unit-tests
        tests/unit/test_main.cpp
        tests/unit/test_config.cpp
        tests/unit/test_sse.cpp
        tests/unit/test_api.cpp
        tests/unit/test_rtp.cpp
        tests/unit/test_jitter.cpp
        tests/unit/test_tally.cpp
        tests/unit/test_h264.cpp
        tests/unit/test_volume.cpp
    )
    target_link_libraries(unit-tests PRIVATE ttb-core)
    add_test(NAME unit-tests COMMAND unit-tests)
endif()

find_package(mxl CONFIG)
if(mxl_FOUND)
    add_library(ttb-media STATIC
        src/mxl/domain.cpp
        src/mxl/domain_files.cpp
        src/bridge/media.cpp
        src/bridge/port.cpp
        src/bridge/bridge.cpp
        src/ops/httpserver.cpp
        src/ops/api.cpp
        src/video/feed.cpp
    )
    target_link_libraries(ttb-media PUBLIC ttb-core mxl::mxl)
    target_compile_definitions(ttb-media PUBLIC TTB_WITH_MXL=1)
    # Feed video (F5) needs FFmpeg (libavcodec with h264_nvenc and/or libopenh264, libswscale).
    pkg_check_modules(FFMPEG IMPORTED_TARGET libavcodec libavutil libswscale)
    if(FFMPEG_FOUND)
        target_link_libraries(ttb-media PUBLIC PkgConfig::FFMPEG)
        target_compile_definitions(ttb-media PRIVATE TTB_WITH_VIDEO=1)
    else()
        message(STATUS "FFmpeg not found: building without feed video")
    endif()
    target_compile_options(ttb-media PRIVATE -Wall -Wextra -Wno-unused-parameter)

    add_executable(mxl-talktome-bridge src/main.cpp src/nmos/node.cpp)
    target_link_libraries(mxl-talktome-bridge PRIVATE ttb-media)
    target_compile_options(mxl-talktome-bridge PRIVATE -Wall -Wextra -Wno-unused-parameter)

    if(TTB_WITH_NMOS)
        if(NOT NMOS_CPP_DIR)
            message(FATAL_ERROR "TTB_WITH_NMOS=ON requires -DNMOS_CPP_DIR")
        endif()
        set(NMOS_CPP_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(NMOS_CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(NMOS_CPP_USE_SUPPLIED_JSON_SCHEMA_VALIDATOR ON CACHE BOOL "" FORCE)
        set(NMOS_CPP_USE_SUPPLIED_JWT_CPP ON CACHE BOOL "" FORCE)
        set(CMAKE_CXX_STANDARD 17)
        add_subdirectory(${NMOS_CPP_DIR} ${CMAKE_BINARY_DIR}/nmos-cpp EXCLUDE_FROM_ALL)
        set(CMAKE_CXX_STANDARD 20)
        target_compile_definitions(mxl-talktome-bridge PRIVATE TTB_WITH_NMOS=1)
        target_link_libraries(mxl-talktome-bridge PRIVATE nmos-cpp::nmos-cpp)
        # nmos-cpp needs C++17 for its headers; only node.cpp includes them.
        set_source_files_properties(src/nmos/node.cpp PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON COMPILE_OPTIONS "-w")
    endif()
    # Test helper for the acceptance tests: tone bursts into an MXL flow, delay and gaps out of one.
    add_executable(ttb-flow-tool tests/tools/flow_tool.cpp)
    target_link_libraries(ttb-flow-tool PRIVATE ttb-media)
    install(TARGETS mxl-talktome-bridge ttb-flow-tool RUNTIME DESTINATION bin)
else()
    message(STATUS "mxl not found; building unit tests only")
endif()
