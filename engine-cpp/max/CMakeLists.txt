# The Max external sus~ (ADR 0004, 0016, 0033):
#   cmake -S engine-cpp/max -B engine-cpp/build-max -DCMAKE_BUILD_TYPE=Release
#   cmake --build engine-cpp/build-max --config Release
#     macOS   -> engine-cpp/build-max/sus~.mxo (universal bundle)
#     Windows -> engine-cpp/build-max/sus~.mxe64 (x64; run from a VS developer prompt with Ninja,
#                or with the Visual Studio generator: then it lands in build-max/Release)
cmake_minimum_required(VERSION 3.24)
project(chordgen_max LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(APPLE AND NOT CMAKE_OSX_ARCHITECTURES)
  set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64")  # universal: Live on Apple silicon or Rosetta
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# Windows: the static C runtime, as the Max SDK builds externals, so Live users need no
# Visual C++ redistributable. Set before the engine is added so every library matches.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)
# Max SDK headers (Cycling '74, MIT licence), pinned.
FetchContent_Declare(max_sdk_base
  GIT_REPOSITORY https://github.com/Cycling74/max-sdk-base.git
  GIT_TAG c03a2922a2a8ff149165a1e2ea134e9321d6e202)
FetchContent_MakeAvailable(max_sdk_base)
set(C74 "${max_sdk_base_SOURCE_DIR}/c74support")

set(CHORDGEN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/.. engine)

add_library(chordgen_tilde MODULE chordgen_tilde.cpp)
target_include_directories(chordgen_tilde SYSTEM PRIVATE
  "${C74}" "${C74}/max-includes" "${C74}/msp-includes")
target_include_directories(chordgen_tilde PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(chordgen_tilde PRIVATE chordgen_engine chordgen_warnings)
if(APPLE)
  # Max resolves its API at load time (the SDK's linker list of undefined symbols).
  file(STRINGS "${max_sdk_base_SOURCE_DIR}/script/max-linker-flags.txt" C74_LINKER_FLAGS)
  separate_arguments(C74_LINKER_FLAGS UNIX_COMMAND "${C74_LINKER_FLAGS}")
  target_link_options(chordgen_tilde PRIVATE ${C74_LINKER_FLAGS})
  find_library(MSP_LIBRARY MaxAudioAPI PATHS "${C74}/msp-includes" NO_DEFAULT_PATH REQUIRED)
  target_link_libraries(chordgen_tilde PRIVATE ${MSP_LIBRARY})
  set_target_properties(chordgen_tilde PROPERTIES
    BUNDLE TRUE BUNDLE_EXTENSION mxo PREFIX "" OUTPUT_NAME "sus~"
    MACOSX_BUNDLE_INFO_PLIST "${max_sdk_base_SOURCE_DIR}/script/Info.plist.in"
    MACOSX_BUNDLE_BUNDLE_NAME "sus~" MACOSX_BUNDLE_GUI_IDENTIFIER "local.sus.tilde")
  add_custom_command(TARGET chordgen_tilde POST_BUILD
    COMMAND cp "${max_sdk_base_SOURCE_DIR}/script/PkgInfo" "$<TARGET_BUNDLE_DIR:chordgen_tilde>/Contents/PkgInfo"
    COMMAND codesign -s - -f --deep "$<TARGET_BUNDLE_DIR:chordgen_tilde>"
    VERBATIM)
elseif(WIN32)
  target_compile_definitions(chordgen_tilde PRIVATE WIN_VERSION MAXAPI_USE_MSCRT _USE_MATH_DEFINES)
  target_link_libraries(chordgen_tilde PRIVATE
    "${C74}/max-includes/x64/MaxAPI.lib" "${C74}/msp-includes/x64/MaxAudio.lib")
  set_target_properties(chordgen_tilde PROPERTIES PREFIX "" OUTPUT_NAME "sus~" SUFFIX ".mxe64")
endif()
