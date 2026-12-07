# ==============================================================================
# Yaze Emulator Libraries
# ==============================================================================
# Split into three layers so headless CLI/agent/test consumers never pull in
# ImGui, yaze_gui, yaze_app_core_lib, or yaze_emulator_ui:
#   - yaze_emulator_core: headless SNES/CPU/PPU/APU/DMA/Mesen/Debug engine
#   - yaze_emulator:      interactive Emulator frontend, input backends, gRPC adapters
#   - yaze_emulator_ui:   ImGui debugger/disassembly/emulator UI panels
# ==============================================================================

# Link to SDL (version-dependent)
if(YAZE_USE_SDL3)
  set(SDL_TARGETS ${YAZE_SDL3_TARGETS})
else()
  set(SDL_TARGETS ${YAZE_SDL2_TARGETS})
endif()

# Headless emulator core (no ImGui / yaze_gui / yaze_app_core_lib dependencies)
add_library(yaze_emulator_core STATIC ${YAZE_APP_EMU_SRC})

target_precompile_headers(yaze_emulator_core PRIVATE
  "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/src/yaze_pch.h>"
)

target_include_directories(yaze_emulator_core PUBLIC
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/src/app
  ${CMAKE_SOURCE_DIR}/inc
  ${SDL2_INCLUDE_DIR}
  ${PROJECT_BINARY_DIR}
)

target_link_libraries(yaze_emulator_core PUBLIC
  yaze_util
  yaze_common
  yaze_core_lib
  yaze_rom
  yaze_zelda3
  ${ABSL_TARGETS}
  ${SDL_TARGETS}
)

if(WIN32)
  # MesenSocketClient uses Winsock directly. Keep the platform dependency on
  # the target that owns those calls so standalone consumers and tests link.
  target_link_libraries(yaze_emulator_core PUBLIC ws2_32)
endif()

if(YAZE_ENABLE_JSON AND TARGET nlohmann_json::nlohmann_json)
  target_link_libraries(yaze_emulator_core PUBLIC nlohmann_json::nlohmann_json)
endif()

set_target_properties(yaze_emulator_core PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

# Interactive emulator frontend (Emulator shell, input backends, gRPC adapters)
set(_YAZE_EMU_FRONTEND_SOURCES ${YAZE_EMU_FRONTEND_SRC})
if(YAZE_ENABLE_GRPC)
  list(APPEND _YAZE_EMU_FRONTEND_SOURCES
    app/emu/internal_emulator_adapter.cc
    app/emu/mesen/mesen_emulator_adapter.cc
  )
endif()

add_library(yaze_emulator STATIC ${_YAZE_EMU_FRONTEND_SOURCES})

target_precompile_headers(yaze_emulator PRIVATE
  "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/src/yaze_pch.h>"
)

target_include_directories(yaze_emulator PUBLIC
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/src/app
  ${CMAKE_SOURCE_DIR}/inc
  ${SDL2_INCLUDE_DIR}
  ${PROJECT_BINARY_DIR}
)

target_link_libraries(yaze_emulator PUBLIC
  yaze_emulator_core
  yaze_util
  yaze_common
  yaze_app_core_lib
  ${ABSL_TARGETS}
  ${SDL_TARGETS}
)

# Emulator UI library (depends on app core and GUI)
add_library(yaze_emulator_ui STATIC ${YAZE_EMU_GUI_SRC})

target_precompile_headers(yaze_emulator_ui PRIVATE
  "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/src/yaze_pch.h>"
)

target_include_directories(yaze_emulator_ui PUBLIC
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/src/app
  ${CMAKE_SOURCE_DIR}/inc
  ${SDL2_INCLUDE_DIR}
  ${PROJECT_BINARY_DIR}
)

target_link_libraries(yaze_emulator_ui PUBLIC
  yaze_emulator_core
  yaze_emulator
  yaze_app_core_lib
  yaze_gui
  ${ABSL_TARGETS}
  ${SDL_TARGETS}
)

set_target_properties(yaze_emulator PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

set_target_properties(yaze_emulator_ui PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

# Platform-specific and SDL version compile definitions
foreach(_emu_target IN ITEMS yaze_emulator_core yaze_emulator)
  if(UNIX AND NOT APPLE)
    target_compile_definitions(${_emu_target} PRIVATE linux stricmp=strcasecmp)
  elseif(YAZE_PLATFORM_MACOS)
    target_compile_definitions(${_emu_target} PRIVATE MACOS)
  elseif(YAZE_PLATFORM_IOS)
    target_compile_definitions(${_emu_target} PRIVATE YAZE_IOS)
  elseif(WIN32)
    target_compile_definitions(${_emu_target} PRIVATE WINDOWS)
  endif()

  if(YAZE_USE_SDL3)
    target_compile_definitions(${_emu_target} PRIVATE YAZE_USE_SDL3=1 YAZE_SDL3=1)
  else()
    target_compile_definitions(${_emu_target} PRIVATE YAZE_SDL2=1)
  endif()
endforeach()

# Handle circular dependency: interactive emulator.cc calls UI functions
target_link_libraries(yaze_emulator PUBLIC yaze_emulator_ui)

# If adapters are included, we need generated proto headers
if(YAZE_ENABLE_GRPC)
  if(TARGET yaze_proto_gen)
    add_dependencies(yaze_emulator yaze_proto_gen)
    target_include_directories(yaze_emulator PRIVATE ${CMAKE_BINARY_DIR}/gens)
  endif()
endif()

message(STATUS "✓ yaze_emulator_core + yaze_emulator libraries configured")
