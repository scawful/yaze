# Yet Another Zelda3 Editor
# by scawful
cmake_minimum_required(VERSION 3.16)

include(cmake/build_ownership.cmake)

# Set minimum policy version for subdirectories to allow older dependencies like yaml-cpp
# This allows cmake_minimum_required in subdirectories to use versions < 3.5
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "Minimum policy version for subdirectories")

# Set policies for compatibility
cmake_policy(SET CMP0091 NEW)
# CMP0091 allows CMAKE_MSVC_RUNTIME_LIBRARY to be set by presets
# Windows presets specify dynamic CRT (/MD) to avoid linking issues
cmake_policy(SET CMP0048 NEW)
cmake_policy(SET CMP0077 NEW)

include(cmake/version.cmake)

project(yaze VERSION ${YAZE_VERSION}
             DESCRIPTION "Yet Another Zelda3 Editor"
             LANGUAGES CXX C)

if(APPLE AND NOT EMSCRIPTEN)
    enable_language(OBJC)
    enable_language(OBJCXX)
endif()

# Set language standards early so dependencies (e.g., Abseil) build with them.
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Include build options first
include(cmake/options.cmake)

# Bundled gRPC links BoringSSL assembly targets into native binaries. Enable
# ASM at the top level so CMake initializes the language rules before those
# transitive targets are generated. Windows BoringSSL uses ASM_NASM instead.
if(YAZE_ENABLE_GRPC AND NOT EMSCRIPTEN AND NOT WIN32)
    enable_language(ASM)
endif()

# Enable sccache/ccache for faster rebuilds if available.
# Turn this off for CodeQL: its extractor traces real compiler calls, and a
# cache hit skips the compiler, so the file drops out of the analysis. The
# launcher is set with set() below, so -DCMAKE_CXX_COMPILER_LAUNCHER= on the
# command line cannot override it; this option is the switch.
option(YAZE_USE_COMPILER_CACHE
       "Use sccache or ccache as the compiler launcher when one is found" ON)
# SDL2 finds ccache and sets launchers for its own targets (SDL_CCACHE,
# default ON), so the option has to reach it as well. Mirroring it in both
# directions keeps a reconfigured build dir consistent.
set(SDL_CCACHE ${YAZE_USE_COMPILER_CACHE}
    CACHE BOOL "Use ccache for SDL2's targets (follows YAZE_USE_COMPILER_CACHE)"
    FORCE)
if(YAZE_USE_COMPILER_CACHE)
  find_program(SCCACHE_FOUND sccache)
  if(SCCACHE_FOUND)
      message(STATUS "✓ sccache found, enabling for faster builds")
      set(CMAKE_CXX_COMPILER_LAUNCHER sccache)
      set(CMAKE_C_COMPILER_LAUNCHER sccache)
  else()
      find_program(CCACHE_FOUND ccache)
      if(CCACHE_FOUND)
          message(STATUS "✓ ccache found, enabling for faster builds")
          set(CMAKE_CXX_COMPILER_LAUNCHER ccache)
          set(CMAKE_C_COMPILER_LAUNCHER ccache)
      endif()
  endif()
else()
  message(STATUS "Compiler cache disabled (YAZE_USE_COMPILER_CACHE=OFF)")
endif()

# Version is defined in project() above - use those variables
# CMake automatically sets: yaze_VERSION, yaze_VERSION_MAJOR, yaze_VERSION_MINOR, yaze_VERSION_PATCH
# These YAZE_VERSION_* aliases are for compatibility with existing code
set(YAZE_VERSION_MAJOR ${yaze_VERSION_MAJOR})
set(YAZE_VERSION_MINOR ${yaze_VERSION_MINOR})
set(YAZE_VERSION_PATCH ${yaze_VERSION_PATCH})

# Suppress deprecation warnings from submodules
set(CMAKE_WARN_DEPRECATED OFF CACHE BOOL "Suppress deprecation warnings")

# Add cmake directory to module path
set(CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake" ${CMAKE_MODULE_PATH})

# Platform detection
if(APPLE)
    if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        set(YAZE_PLATFORM_IOS ON)
    else()
        set(YAZE_PLATFORM_MACOS ON)
    endif()
elseif(CMAKE_SYSTEM_NAME MATCHES "Linux")
    set(YAZE_PLATFORM_LINUX ON)
elseif(CMAKE_SYSTEM_NAME MATCHES "Windows")
    set(YAZE_PLATFORM_WINDOWS ON)
endif()

# macOS: ensure SDK C and C++ headers are searched before /usr/local/include
# so that <cmath>, <cstring>, etc. get the SDK's <math.h>, <string.h> and not
# Homebrew's /usr/local/include (avoids isfinite/isinf/isnan/signbit conflicts).
if(YAZE_PLATFORM_MACOS AND NOT CMAKE_TOOLCHAIN_FILE MATCHES "llvm-brew")
    set(_yaze_sdk_path "${CMAKE_OSX_SYSROOT}")
    if(NOT _yaze_sdk_path)
        execute_process(
            COMMAND xcrun --show-sdk-path
            OUTPUT_VARIABLE _yaze_sdk_path
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
    endif()
    if(_yaze_sdk_path)
        set(CMAKE_INCLUDE_DIRECTORIES_BEFORE ON)
        set(_yaze_sdk_c "${_yaze_sdk_path}/usr/include")
        set(_yaze_sdk_cxx "${_yaze_sdk_path}/usr/include/c++/v1")
        if(EXISTS "${_yaze_sdk_c}")
            include_directories(BEFORE SYSTEM "${_yaze_sdk_c}")
            message(STATUS "✓ SDK C headers first: ${_yaze_sdk_c}")
        endif()
        if(EXISTS "${_yaze_sdk_cxx}")
            include_directories(BEFORE SYSTEM "${_yaze_sdk_cxx}")
            message(STATUS "✓ C++ stdlib headers first: ${_yaze_sdk_cxx}")
        endif()
    endif()
    unset(_yaze_sdk_path)
    unset(_yaze_sdk_c)
    unset(_yaze_sdk_cxx)
endif()

# Include utility functions
include(cmake/utils.cmake)

# Set up dependencies using CPM.cmake
include(cmake/dependencies.cmake)

# Additional configuration options
option(YAZE_SUPPRESS_WARNINGS "Suppress compiler warnings (use -v preset suffix for verbose)" ON)
set(YAZE_TEST_ROM_VANILLA_PATH "" CACHE STRING "Path to vanilla test ROM file")
set(YAZE_TEST_ROM_US_PATH "" CACHE STRING "Path to US test ROM file")
set(YAZE_TEST_ROM_JP_PATH "" CACHE STRING "Path to JP test ROM file")
set(YAZE_TEST_ROM_EU_PATH "" CACHE STRING "Path to EU test ROM file")
set(YAZE_TEST_ROM_EXPANDED_PATH "" CACHE STRING "Path to expanded test ROM file")
set(YAZE_TEST_ROM_PATH "" CACHE STRING "Legacy path to test ROM file (vanilla)")

# Export compile commands for clangd/LSP
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Setup compiler flags and common interface target
yaze_add_compiler_flags()

# Configure yaze_config.h
configure_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/src/yaze_config.h.in
  ${CMAKE_CURRENT_BINARY_DIR}/yaze_config.h
  @ONLY
)

# yaze_build_commit.h: the source commit, refreshed on every build (the file is
# rewritten only when HEAD moves, so unchanged builds recompile nothing).
find_package(Git QUIET)
add_custom_target(yaze_build_commit
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
    -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/yaze_build_commit.h
    -DGIT_EXECUTABLE=${GIT_EXECUTABLE}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/write_build_commit.cmake
  BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/yaze_build_commit.h
  VERBATIM
)

# Separate compile-time build identity (kept independent of CPack PROJECT_VERSION)
if(DEFINED ENV{YAZE_GIT_SHA} AND NOT "$ENV{YAZE_GIT_SHA}" STREQUAL "")
  set(YAZE_GIT_SHA "$ENV{YAZE_GIT_SHA}")
  set(YAZE_HAS_EXPLICIT_GIT_SHA ON)
elseif(DEFINED YAZE_GIT_SHA AND NOT "${YAZE_GIT_SHA}" STREQUAL "")
  set(YAZE_HAS_EXPLICIT_GIT_SHA ON)
else()
  if(GIT_EXECUTABLE)
    execute_process(
      COMMAND ${GIT_EXECUTABLE} -C ${CMAKE_CURRENT_SOURCE_DIR} rev-parse --short=9 HEAD
      OUTPUT_VARIABLE _yaze_git_short_sha
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
      RESULT_VARIABLE _yaze_git_sha_rc
    )
    if(_yaze_git_sha_rc EQUAL 0 AND NOT "${_yaze_git_short_sha}" STREQUAL "")
      set(YAZE_GIT_SHA "${_yaze_git_short_sha}")
    endif()
  endif()
endif()
if(NOT DEFINED YAZE_GIT_SHA OR "${YAZE_GIT_SHA}" STREQUAL "")
  set(YAZE_GIT_SHA "unknown")
endif()
string(REPLACE "\"" "" YAZE_GIT_SHA "${YAZE_GIT_SHA}")

if(DEFINED ENV{YAZE_BUILD_CHANNEL} AND NOT "$ENV{YAZE_BUILD_CHANNEL}" STREQUAL "")
  set(YAZE_BUILD_CHANNEL "$ENV{YAZE_BUILD_CHANNEL}")
elseif(NOT DEFINED YAZE_BUILD_CHANNEL OR "${YAZE_BUILD_CHANNEL}" STREQUAL "")
  if(DEFINED YAZE_VERSION_SUFFIX AND NOT "${YAZE_VERSION_SUFFIX}" STREQUAL "")
    string(REGEX REPLACE "^[-_+.]+" "" _yaze_suffix_channel "${YAZE_VERSION_SUFFIX}")
    if(NOT "${_yaze_suffix_channel}" STREQUAL "")
      set(YAZE_BUILD_CHANNEL "${_yaze_suffix_channel}")
    endif()
  endif()
endif()
if(NOT DEFINED YAZE_BUILD_CHANNEL OR "${YAZE_BUILD_CHANNEL}" STREQUAL "")
  set(YAZE_BUILD_CHANNEL "dev")
endif()
string(REPLACE "\"" "" YAZE_BUILD_CHANNEL "${YAZE_BUILD_CHANNEL}")

if(DEFINED ENV{YAZE_BUILD_TIMESTAMP} AND NOT "$ENV{YAZE_BUILD_TIMESTAMP}" STREQUAL "")
  set(YAZE_BUILD_TIMESTAMP "$ENV{YAZE_BUILD_TIMESTAMP}")
elseif(NOT DEFINED YAZE_BUILD_TIMESTAMP OR "${YAZE_BUILD_TIMESTAMP}" STREQUAL "")
  string(TIMESTAMP YAZE_BUILD_TIMESTAMP "%Y-%m-%dT%H:%M:%SZ" UTC)
endif()
string(REPLACE "\"" "" YAZE_BUILD_TIMESTAMP "${YAZE_BUILD_TIMESTAMP}")

# Only build_identity.cc consumes release stamps. Passing them to every
# compilation invalidated the entire native cache on each channel update.
configure_file(src/util/yaze_build_identity_config.h.in
               ${CMAKE_CURRENT_BINARY_DIR}/yaze_build_identity_config.h @ONLY)

# Output directories
include(GNUInstallDirs)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_LIBDIR})
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_LIBDIR})
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_BINDIR})
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(BUILD_SHARED_LIBS OFF)

# Handle dependencies

# Project Files
add_subdirectory(src)

# Tools
if(YAZE_BUILD_TOOLS)
  message(STATUS "Building development tools")
  add_subdirectory(tools)
endif()

# Tests
if(YAZE_BUILD_TESTS)
  enable_testing()
  add_subdirectory(test)
endif()

# Code quality targets
#
# .clang-format-version pins the clang-format major that CI, pre-commit, the git
# hooks, and these targets all use. Discovery prefers the suffixed binary for
# that major and falls back to an unsuffixed one, which only warns: a different
# major can format the same .clang-format differently than CI does.
set(YAZE_CLANG_FORMAT_VERSION "")
set(YAZE_CLANG_FORMAT_MAJOR "")
if(EXISTS "${CMAKE_SOURCE_DIR}/.clang-format-version")
  file(READ "${CMAKE_SOURCE_DIR}/.clang-format-version" YAZE_CLANG_FORMAT_VERSION)
  string(STRIP "${YAZE_CLANG_FORMAT_VERSION}" YAZE_CLANG_FORMAT_VERSION)
  string(REGEX MATCH "^[0-9]+" YAZE_CLANG_FORMAT_MAJOR "${YAZE_CLANG_FORMAT_VERSION}")
endif()

if(YAZE_ENABLE_CLANG_TIDY)
  if(NOT YAZE_CLANG_TIDY_EXE)
    set(YAZE_CLANG_TIDY_NAMES clang-tidy)
    if(YAZE_CLANG_FORMAT_MAJOR)
      list(PREPEND YAZE_CLANG_TIDY_NAMES "clang-tidy-${YAZE_CLANG_FORMAT_MAJOR}")
    endif()
    find_program(YAZE_CLANG_TIDY_EXE NAMES ${YAZE_CLANG_TIDY_NAMES})
  endif()

  if(YAZE_CLANG_TIDY_EXE)
    message(STATUS "✓ clang-tidy enabled: ${YAZE_CLANG_TIDY_EXE}")
    set(CMAKE_CXX_CLANG_TIDY "${YAZE_CLANG_TIDY_EXE}")
  else()
    message(WARNING "clang-tidy requested but not found")
  endif()
endif()

set(YAZE_CLANG_FORMAT_NAMES clang-format)
if(YAZE_CLANG_FORMAT_MAJOR)
  list(PREPEND YAZE_CLANG_FORMAT_NAMES "clang-format-${YAZE_CLANG_FORMAT_MAJOR}")
endif()

find_program(CLANG_FORMAT
  NAMES ${YAZE_CLANG_FORMAT_NAMES}
  HINTS "${HOMEBREW_LLVM_PREFIX}/bin" # Prefer clang-format from Homebrew LLVM
  NO_DEFAULT_PATH
)
if(NOT CLANG_FORMAT) # Fallback to generic search if not found in Homebrew prefix
  find_program(CLANG_FORMAT NAMES ${YAZE_CLANG_FORMAT_NAMES})
endif()
if(CLANG_FORMAT)
  execute_process(
    COMMAND "${CLANG_FORMAT}" --version
    OUTPUT_VARIABLE YAZE_CLANG_FORMAT_BANNER
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
  string(REGEX MATCH "version ([0-9]+)" YAZE_CLANG_FORMAT_MATCH "${YAZE_CLANG_FORMAT_BANNER}")
  if(YAZE_CLANG_FORMAT_MAJOR AND CMAKE_MATCH_1 AND
     NOT CMAKE_MATCH_1 STREQUAL YAZE_CLANG_FORMAT_MAJOR)
    message(WARNING
      "clang-format major ${CMAKE_MATCH_1} found at ${CLANG_FORMAT}; this repo pins "
      "major ${YAZE_CLANG_FORMAT_MAJOR} (.clang-format-version). yaze-format output "
      "may differ from CI.")
  endif()

  # inc/ is intentionally out of scope: those public C headers are not formatted
  # to .clang-format yet, and CI only checks src/ and test/.
  file(GLOB_RECURSE ALL_SOURCE_FILES
       "${CMAKE_SOURCE_DIR}/src/*.cc"
       "${CMAKE_SOURCE_DIR}/src/*.h"
       "${CMAKE_SOURCE_DIR}/test/*.cc"
       "${CMAKE_SOURCE_DIR}/test/*.h")

  add_custom_target(yaze-format
    COMMAND ${CLANG_FORMAT} -i --style=file ${ALL_SOURCE_FILES}
    COMMENT "Running clang-format on source files"
  )

  add_custom_target(yaze-format-check
    COMMAND ${CLANG_FORMAT} --dry-run --Werror --style=file ${ALL_SOURCE_FILES}
    COMMENT "Checking code format"
  )
endif()

# Packaging configuration
if(NOT YAZE_PLATFORM_IOS)
  include(cmake/packaging/cpack.cmake)
endif()

add_custom_target(build_cleaner
  COMMAND ${CMAKE_COMMAND} -E echo "Running scripts/build_cleaner.py --dry-run"
  COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_SOURCE_DIR} ${Python3_EXECUTABLE} scripts/build_cleaner.py --dry-run
  COMMENT "Validate CMake source lists and includes"
)
