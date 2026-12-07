# ==============================================================================
# YAZE GFX Library: Tiered Graphics Architecture
#
# This file implements a layered graphics library to avoid circular dependencies
# and improve build times.
#
# IMPORTANT FOR BUILD_CLEANER:
# - Source lists marked with "build_cleaner:auto-maintain" are managed automatically
# - Paths MUST be relative to SOURCE_ROOT (src/) for consistency
# - All other sections (macros, link structure) are manually configured
# ==============================================================================

# ==============================================================================
# Helper Macro to Configure a GFX Library
# ==============================================================================
macro(configure_gfx_library name)
  target_precompile_headers(${name} PRIVATE
    "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/src/yaze_pch.h>"
  )
  target_include_directories(${name} PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/inc
    ${PROJECT_BINARY_DIR}
  )
  target_link_libraries(${name} PUBLIC
    yaze_util
    yaze_common
  )
  set_target_properties(${name} PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
  )
  if(UNIX AND NOT APPLE)
    target_compile_definitions(${name} PRIVATE linux stricmp=strcasecmp)
  elseif(YAZE_PLATFORM_MACOS)
    target_compile_definitions(${name} PRIVATE MACOS)
  elseif(YAZE_PLATFORM_IOS)
    target_compile_definitions(${name} PRIVATE YAZE_IOS)
  elseif(WIN32)
    target_compile_definitions(${name} PRIVATE WINDOWS)
  endif()
endmacro()

# ==============================================================================
# SOURCE LISTS (auto-maintained by build_cleaner.py)
# Paths are relative to src/ directory
# ==============================================================================

# build_cleaner:auto-maintain
set(GFX_TYPES_SRC
  app/gfx/types/sheet_role_palette_table.cc
  app/gfx/types/snes_color.cc
  app/gfx/types/snes_palette.cc
  app/gfx/types/snes_tile.cc
)

# build_cleaner:auto-maintain
# Renderer backend: SDL2 or SDL3 (mutually exclusive)
if(YAZE_USE_SDL3)
  set(GFX_BACKEND_SRC
    app/gfx/backend/sdl3_renderer.cc
  )
else()
  set(GFX_BACKEND_SRC
    app/gfx/backend/sdl2_renderer.cc
  )
endif()

if(APPLE)
  list(APPEND GFX_BACKEND_SRC
    app/gfx/backend/metal_renderer.mm
  )
endif()

# build_cleaner:auto-maintain
set(GFX_RESOURCE_SRC
  app/gfx/resource/memory_pool.cc
)

# build_cleaner:auto-maintain
set(GFX_CORE_SRC
  app/gfx/core/bitmap.cc
  app/gfx/render/background_buffer.cc
  app/gfx/resource/arena.cc
)

# build_cleaner:auto-maintain
set(GFX_UTIL_SRC
  app/gfx/util/bpp_format_manager.cc
  app/gfx/util/compression.cc
  app/gfx/util/palette_manager.cc
  app/gfx/util/scad_format.cc
  app/gfx/util/zspr_loader.cc
)

# build_cleaner:auto-maintain
set(GFX_RENDER_SRC
  app/gfx/render/atlas_renderer.cc
  app/gfx/render/texture_atlas.cc
  app/gfx/render/tilemap.cc
)

# build_cleaner:auto-maintain
set(GFX_DEBUG_SRC
  app/gfx/debug/graphics_optimizer.cc
  app/gfx/debug/performance/performance_profiler.cc
  zelda3/dungeon/palette_debug.cc
)

# ==============================================================================
# LIBRARY DEFINITIONS AND LINK STRUCTURE (manually configured)
# DO NOT AUTO-MAINTAIN - Dependency order is critical to avoid circular deps
# ==============================================================================

# Layer 1: Foundation types (no dependencies)
add_library(yaze_gfx_types STATIC ${GFX_TYPES_SRC})
configure_gfx_library(yaze_gfx_types)
# SnesColor/SnesPalette use header-only ImVec4/ImVec2 POD types from imgui.h
# without linking ImGui/ImGuiTestEngine into headless core or CLI binaries.
target_include_directories(yaze_gfx_types PUBLIC
  ${CMAKE_SOURCE_DIR}/ext/imgui
)
target_compile_definitions(yaze_gfx_types PUBLIC
  "IMGUI_USER_CONFIG=\"app/gui/core/yaze_imconfig.h\""
  IMGUI_DISABLE_OBSOLETE_FUNCTIONS
)
# Debug: message(STATUS "YAZE_SDL2_TARGETS for gfx_types: '${YAZE_SDL2_TARGETS}'")
target_link_libraries(yaze_gfx_types PUBLIC ${YAZE_SDL2_TARGETS})

# Layer 2: Backend (depends on types)
add_library(yaze_gfx_backend STATIC ${GFX_BACKEND_SRC})
configure_gfx_library(yaze_gfx_backend)
target_link_libraries(yaze_gfx_backend PUBLIC 
  yaze_gfx_types 
  ${YAZE_SDL2_TARGETS}
)

# Layer 3a: Resource management (depends on backend)
add_library(yaze_gfx_resource STATIC ${GFX_RESOURCE_SRC})
configure_gfx_library(yaze_gfx_resource)
target_link_libraries(yaze_gfx_resource PUBLIC yaze_gfx_backend)

# Layer 3b: Rendering (depends on types, NOT on core to avoid circular dep)
add_library(yaze_gfx_render STATIC ${GFX_RENDER_SRC})
configure_gfx_library(yaze_gfx_render)
target_link_libraries(yaze_gfx_render PUBLIC
  yaze_gfx_types
  yaze_gfx_backend
  yaze_gfx_util
  ${YAZE_SDL2_TARGETS}
)

# Layer 3c: Debug tools (depends on types, resource, and render for AtlasRenderer)
add_library(yaze_gfx_debug STATIC ${GFX_DEBUG_SRC})
configure_gfx_library(yaze_gfx_debug)
target_link_libraries(yaze_gfx_debug PUBLIC
  yaze_gfx_types
  yaze_gfx_resource
  yaze_gfx_render
  ${YAZE_SDL2_TARGETS}
)

# Layer 4: Core bitmap (depends on render, debug)
add_library(yaze_gfx_core STATIC ${GFX_CORE_SRC})
configure_gfx_library(yaze_gfx_core)
target_link_libraries(yaze_gfx_core PUBLIC
  yaze_gfx_types
  yaze_gfx_render
  yaze_gfx_debug
)

# Layer 5: Utilities (depends on core)
add_library(yaze_gfx_util STATIC ${GFX_UTIL_SRC})
configure_gfx_library(yaze_gfx_util)
target_link_libraries(yaze_gfx_util PUBLIC yaze_gfx_core)

# Aggregate INTERFACE library for easy linking
add_library(yaze_gfx INTERFACE)
target_link_libraries(yaze_gfx INTERFACE
  yaze_gfx_types
  yaze_gfx_backend
  yaze_gfx_resource
  yaze_gfx_render
  yaze_gfx_debug
  yaze_gfx_core
  yaze_gfx_util
)

# Conditionally add PNG support
if(PNG_FOUND)
  target_include_directories(yaze_gfx INTERFACE ${PNG_INCLUDE_DIRS})
  target_link_libraries(yaze_gfx INTERFACE ${PNG_LIBRARIES})
endif()

message(STATUS "✓ yaze_gfx library configured with tiered architecture")
