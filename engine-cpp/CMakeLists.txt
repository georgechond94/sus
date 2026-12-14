cmake_minimum_required(VERSION 3.24)
project(chordgen_engine VERSION 0.0.1 LANGUAGES CXX)

option(CHORDGEN_BUILD_TESTS "Build the engine unit tests" ${PROJECT_IS_TOP_LEVEL})
option(CHORDGEN_BUILD_PYTHON "Build the pybind11 module used by the harness" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(FetchContent)
set(FETCHCONTENT_QUIET ON)

# nlohmann/json (MIT). Used for vocab/model files and fixtures; never on the audio thread.
FetchContent_Declare(nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
  DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_MakeAvailable(nlohmann_json)

# Warnings as errors, applied to our own targets only.
add_library(chordgen_warnings INTERFACE)
if(MSVC)
  target_compile_options(chordgen_warnings INTERFACE /W4 /WX /permissive- /utf-8)
else()
  target_compile_options(chordgen_warnings INTERFACE
    -Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wsign-conversion
    -Wnon-virtual-dtor -Wold-style-cast -Wimplicit-fallthrough)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # Newer clangs enable this under -Wconversion; enable it everywhere to match CI.
    target_compile_options(chordgen_warnings INTERFACE -Wimplicit-int-float-conversion)
  endif()
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # GCC 15 reports false array-bounds errors inside libstdc++'s std::sort on small fixed
    # arrays (a known GCC issue); the same code is checked by Clang and MSVC and by tests.
    target_compile_options(chordgen_warnings INTERFACE -Wno-array-bounds -Wno-stringop-overflow
      -Wno-cpp)  # GCC 16: <ciso646> #warning reached through dependency headers
  endif()
endif()

add_library(chordgen_engine STATIC
  core/chord.cpp
  core/format.cpp
  core/json.cpp
  core/sha256.cpp
  core/tokenizer.cpp
  voicing/tones.cpp
  voicing/voicing.cpp
  rhythm/pattern_json.cpp
  rhythm/rhythm.cpp
  generator/model.cpp
  generator/features.cpp
  generator/composer.cpp
  generator/taste.cpp
  device/paths.cpp
  device/fallback.cpp
  device/rhythm_table.cpp
  device/player.cpp
  device/expression.cpp
  device/recognize.cpp
  device/core.cpp)
add_library(chordgen::engine ALIAS chordgen_engine)
target_include_directories(chordgen_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
find_package(Threads REQUIRED)
target_link_libraries(chordgen_engine PUBLIC Threads::Threads)
target_link_libraries(chordgen_engine
  PUBLIC nlohmann_json::nlohmann_json
  PRIVATE chordgen_warnings)
set_target_properties(chordgen_engine PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(APPLE)
  target_link_libraries(chordgen_engine PUBLIC "-framework Accelerate")
endif()

if(CHORDGEN_BUILD_TESTS)
  add_executable(chordgen_model_parity tools/model_parity.cpp)
  target_link_libraries(chordgen_model_parity PRIVATE chordgen_engine chordgen_warnings)
  add_executable(chordgen_device_smoke tools/device_smoke.cpp)
  target_link_libraries(chordgen_device_smoke PRIVATE chordgen_engine chordgen_warnings)
  add_executable(chordgen_device_bench tools/device_bench.cpp)
  target_link_libraries(chordgen_device_bench PRIVATE chordgen_engine chordgen_warnings)

  FetchContent_Declare(Catch2
    URL https://github.com/catchorg/Catch2/archive/refs/tags/v3.7.1.tar.gz
    URL_HASH SHA256=c991b247a1a0d7bb9c39aa35faf0fe9e19764213f28ffba3109388e62ee0269c
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
  FetchContent_MakeAvailable(Catch2)

  enable_testing()
  add_executable(chordgen_tests
    tests/test_chord.cpp
    tests/test_tokenizer.cpp
    tests/test_sha256.cpp
    tests/test_voicing.cpp
    tests/test_rhythm.cpp
    tests/test_model.cpp
    tests/test_features.cpp
    tests/test_composer.cpp
    tests/test_taste.cpp
    tests/test_paths.cpp
    tests/test_fallback.cpp
    tests/test_inversions.cpp
    tests/test_rhythm_table.cpp
    tests/test_player.cpp
    tests/test_core.cpp
    tests/test_expression.cpp
  tests/test_recognize.cpp
    tests/test_host_clock.cpp
    tests/test_base64.cpp)
  target_link_libraries(chordgen_tests PRIVATE chordgen_engine Catch2::Catch2WithMain chordgen_warnings)
  # Tests and tools keep a DeviceCore (1.8 MB) or a Player's triple buffer (1.5 MB) on the main
  # thread's stack: fine with 8 MB on macOS and Linux, an overflow with Windows' 1 MB default.
  # The device itself allocates them on the heap, and its own threads stay well under 512 KB.
  if(MSVC)
    foreach(t chordgen_tests chordgen_device_smoke chordgen_device_bench chordgen_model_parity)
      target_link_options(${t} PRIVATE /STACK:16777216)
    endforeach()
  endif()
  target_compile_definitions(chordgen_tests PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>
    CHORDGEN_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../tests/golden"
    CHORDGEN_PATTERN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../presets/patterns")
  list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
  include(Catch)
  catch_discover_tests(chordgen_tests)
endif()

if(CHORDGEN_BUILD_PYTHON)
  # pybind11 (BSD-3). The harness imports the module from build/python/.
  find_package(Python 3.11 REQUIRED COMPONENTS Interpreter Development.Module)
  FetchContent_Declare(pybind11
    URL https://github.com/pybind/pybind11/archive/refs/tags/v2.13.6.tar.gz
    URL_HASH SHA256=e08cb87f4773da97fa7b5f035de8763abc656d87d5773e62f6da0587d1f0ec20
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
  FetchContent_MakeAvailable(pybind11)
  pybind11_add_module(chordgen_engine_py python/bindings.cpp)
  set_target_properties(chordgen_engine_py PROPERTIES
    OUTPUT_NAME chordgen_engine
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/python)
  target_link_libraries(chordgen_engine_py PRIVATE chordgen_engine)
endif()
