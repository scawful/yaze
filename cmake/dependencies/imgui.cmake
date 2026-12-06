# Dear ImGui dependency management
# Uses the bundled ImGui in ext/imgui

message(STATUS "Setting up Dear ImGui from bundled sources")

# Use the bundled ImGui from ext/imgui
set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/ext/imgui)

# Select ImGui backend sources based on SDL version
if(YAZE_USE_SDL3)
  set(IMGUI_BACKEND_SOURCES
    ${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp
  )
  if(YAZE_USE_SDL3_GPU)
    list(APPEND IMGUI_BACKEND_SOURCES ${IMGUI_DIR}/backends/imgui_impl_sdlgpu3.cpp)
  else()
    list(APPEND IMGUI_BACKEND_SOURCES ${IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
  endif()
  message(STATUS "Using ImGui SDL3 backend")
else()
  set(IMGUI_BACKEND_SOURCES
    ${IMGUI_DIR}/backends/imgui_impl_sdl2.cpp
    # yaze copy: passes SDL only each command's vertex range (idle CPU fix).
    ${CMAKE_SOURCE_DIR}/src/app/platform/imgui_impl_sdlrenderer2_yaze.cpp
  )
  message(STATUS "Using ImGui SDL2 backend")
endif()

if(YAZE_PLATFORM_IOS)
  list(APPEND IMGUI_BACKEND_SOURCES
    ${IMGUI_DIR}/backends/imgui_impl_metal.mm
  )
endif()

# Create ImGui library with core files from bundled source
add_library(ImGui STATIC
  ${IMGUI_DIR}/imgui.cpp
  ${IMGUI_DIR}/imgui_demo.cpp
  ${IMGUI_DIR}/imgui_draw.cpp
  ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  # SDL backend (version-dependent)
  ${IMGUI_BACKEND_SOURCES}
  # Null platform + renderer backend for NullWindowBackend (headless) on
  # every platform
  ${IMGUI_DIR}/backends/imgui_impl_null.cpp
  # C++ stdlib helpers (for std::string support)
  ${IMGUI_DIR}/misc/cpp/imgui_stdlib.cpp
)

target_include_directories(ImGui PUBLIC
  ${IMGUI_DIR}
  ${IMGUI_DIR}/backends
  ${CMAKE_SOURCE_DIR}/src
)

# Keep the configuration public so ImGui and its consumers use the same options.
# Use an include-relative name so the macro is identical across worktrees.
target_compile_definitions(ImGui PUBLIC
  "IMGUI_USER_CONFIG=\"app/gui/core/yaze_imconfig.h\""
  IMGUI_DISABLE_OBSOLETE_FUNCTIONS
)

option(YAZE_IMGUI_FREETYPE "Rasterize editor fonts with FreeType light hinting" OFF)
if(YAZE_IMGUI_FREETYPE)
  # Prefer the toolchain's library over legacy Intel-only macOS frameworks.
  if(APPLE)
    set(_yaze_ft_find_framework "${CMAKE_FIND_FRAMEWORK}")
    set(CMAKE_FIND_FRAMEWORK LAST)
  endif()
  find_package(Freetype REQUIRED)
  if(APPLE)
    set(CMAKE_FIND_FRAMEWORK "${_yaze_ft_find_framework}")
    unset(_yaze_ft_find_framework)
  endif()
  target_sources(ImGui PRIVATE ${IMGUI_DIR}/misc/freetype/imgui_freetype.cpp)
  target_link_libraries(ImGui PUBLIC Freetype::Freetype)
  target_compile_definitions(ImGui PUBLIC IMGUI_ENABLE_FREETYPE)
endif()

# Set C++ standard requirement (ImGui 1.90+ requires C++11, we use C++17 for consistency)
target_compile_features(ImGui PUBLIC cxx_std_17)

# Link to SDL (version-dependent)
if(YAZE_USE_SDL3)
  target_link_libraries(ImGui PUBLIC ${YAZE_SDL3_TARGETS})
else()
  target_link_libraries(ImGui PUBLIC ${YAZE_SDL2_TARGETS})
endif()

message(STATUS "Created ImGui target from bundled source at ${IMGUI_DIR}")

# Create ImGui Test Engine for test automation (if tests are enabled)
if(YAZE_BUILD_TESTS)
  set(IMGUI_TEST_ENGINE_DIR ${CMAKE_SOURCE_DIR}/ext/imgui_test_engine/imgui_test_engine)
  
  if(EXISTS ${IMGUI_TEST_ENGINE_DIR})
    set(IMGUI_TEST_ENGINE_SOURCES
      ${IMGUI_TEST_ENGINE_DIR}/imgui_te_context.cpp
      ${IMGUI_TEST_ENGINE_DIR}/imgui_te_coroutine.cpp
      ${IMGUI_TEST_ENGINE_DIR}/imgui_te_engine.cpp
      ${IMGUI_TEST_ENGINE_DIR}/imgui_te_exporters.cpp
      ${IMGUI_TEST_ENGINE_DIR}/imgui_te_perftool.cpp
      ${IMGUI_TEST_ENGINE_DIR}/imgui_te_ui.cpp
      ${IMGUI_TEST_ENGINE_DIR}/imgui_te_utils.cpp
      ${IMGUI_TEST_ENGINE_DIR}/imgui_capture_tool.cpp
    )

    # Compile the hook implementation into ImGui itself. Every executable that
    # consumes a hook-enabled ImGui archive must also own these symbols; a
    # separate downstream static library leaves non-gRPC consumers unresolved.
    target_sources(ImGui PRIVATE ${IMGUI_TEST_ENGINE_SOURCES})
    target_include_directories(ImGui PRIVATE
      ${IMGUI_TEST_ENGINE_DIR}
      ${CMAKE_SOURCE_DIR}/ext
    )
    target_compile_definitions(ImGui PUBLIC
      IMGUI_ENABLE_TEST_ENGINE=1
      IMGUI_TEST_ENGINE_ENABLE_COROUTINE_STDTHREAD_IMPL=1
    )

    # Preserve the existing target contract for tests and application
    # libraries that explicitly link ImGuiTestEngine.
    add_library(ImGuiTestEngine INTERFACE)
    target_include_directories(ImGuiTestEngine INTERFACE
      ${IMGUI_DIR}
      ${IMGUI_TEST_ENGINE_DIR}
      ${CMAKE_SOURCE_DIR}/ext
    )
    target_compile_features(ImGuiTestEngine INTERFACE cxx_std_17)
    target_link_libraries(ImGuiTestEngine INTERFACE ImGui)
    target_compile_definitions(ImGuiTestEngine INTERFACE
      IMGUI_ENABLE_TEST_ENGINE=1
      IMGUI_TEST_ENGINE_ENABLE_COROUTINE_STDTHREAD_IMPL=1
    )
    
    message(STATUS "Created ImGuiTestEngine target for test automation")
  endif()
endif()

# Export ImGui targets for use in other CMake files  
set(YAZE_IMGUI_TARGETS ImGui)

message(STATUS "Dear ImGui setup complete - YAZE_IMGUI_TARGETS = ${YAZE_IMGUI_TARGETS}")
