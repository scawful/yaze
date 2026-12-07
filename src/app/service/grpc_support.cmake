# ==============================================================================
# Yaze gRPC Support Library
# ==============================================================================
# This library consolidates ALL gRPC/protobuf usage to eliminate Windows
# linker errors (LNK1241, LNK2005). All protobuf definitions and gRPC
# service implementations are contained here, with other libraries linking
# to this single source of truth.
#
# Dependencies: yaze_util, yaze_common, yaze_zelda3, yaze_gfx, yaze_gui, yaze_emulator
# Note: yaze_app_core_lib is NOT a dependency to avoid dependency cycles
# ==============================================================================

set(
  YAZE_GRPC_SOURCES
  # Core gRPC services
  app/service/unified_grpc_server.cc
  app/service/canvas_automation_service.cc
  app/service/imgui_test_harness_service.cc
  app/service/widget_discovery_service.cc
  app/service/rom_service_impl.cc
  app/service/emulator_service_impl.cc
  app/service/visual_service_impl.cc

  # Test infrastructure
  app/testing/test_recorder.cc
  app/testing/test_script_parser.cc
)

add_library(yaze_grpc_support STATIC ${YAZE_GRPC_SOURCES})

target_precompile_headers(yaze_grpc_support PRIVATE
  "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/src/yaze_pch.h>"
)

if(WIN32)
  set(_YAZE_GRPC_WIN_COMPAT "${CMAKE_SOURCE_DIR}/src/util/grpc_win_compat.h")
  target_compile_options(yaze_grpc_support PRIVATE
    "$<$<CXX_COMPILER_ID:MSVC>:/FI${_YAZE_GRPC_WIN_COMPAT}>"
    "$<$<CXX_COMPILER_ID:Clang>:-include${_YAZE_GRPC_WIN_COMPAT}>"
    "$<$<CXX_COMPILER_ID:GNU>:-include${_YAZE_GRPC_WIN_COMPAT}>"
  )
endif()

target_include_directories(yaze_grpc_support PUBLIC
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/src/app
  ${CMAKE_SOURCE_DIR}/ext
  ${CMAKE_SOURCE_DIR}/ext/imgui
  ${CMAKE_SOURCE_DIR}/ext/imgui_test_engine
  ${CMAKE_SOURCE_DIR}/inc
  ${SDL2_INCLUDE_DIR}
  ${PROJECT_BINARY_DIR}
)

# Link required yaze libraries (avoid yaze_app_core_lib to break dependency cycle)
# The cycle was: yaze_agent -> yaze_grpc_support -> yaze_app_core_lib -> yaze_editor -> yaze_agent
target_link_libraries(yaze_grpc_support PUBLIC
  yaze_util
  yaze_common
  yaze_emulator
  yaze_screenshot_support
  ${ABSL_TARGETS}
  ${YAZE_SDL2_TARGETS}
)

# The remote GUI harness must compile its real ImGui Test Engine path in
# developer/test builds. Without this target-local definition the service
# silently compiles the success-returning stub path even though the engine is
# available elsewhere in the process.
if(TARGET ImGuiTestEngine)
  target_link_libraries(yaze_grpc_support PUBLIC ImGuiTestEngine)
  target_compile_definitions(yaze_grpc_support PRIVATE
    YAZE_ENABLE_IMGUI_TEST_ENGINE=1
  )
endif()

# Add JSON support
if(YAZE_ENABLE_JSON)
  target_link_libraries(yaze_grpc_support PUBLIC nlohmann_json::nlohmann_json)
  target_compile_definitions(yaze_grpc_support PUBLIC YAZE_WITH_JSON)
endif()

# Resolve gRPC targets (FetchContent builds expose bare names, vcpkg uses
# the gRPC:: namespace). Fallback gracefully.
set(_YAZE_GRPCPP_TARGET grpc++)
if(TARGET gRPC::grpc++)
  set(_YAZE_GRPCPP_TARGET gRPC::grpc++)
endif()

set(_YAZE_GRPCPP_REFLECTION_TARGET grpc++_reflection)
if(TARGET gRPC::grpc++_reflection)
  set(_YAZE_GRPCPP_REFLECTION_TARGET gRPC::grpc++_reflection)
endif()

if(NOT TARGET ${_YAZE_GRPCPP_TARGET})
  message(FATAL_ERROR "gRPC C++ target not available (checked ${_YAZE_GRPCPP_TARGET})")
endif()
if(NOT TARGET ${_YAZE_GRPCPP_REFLECTION_TARGET})
  message(FATAL_ERROR "gRPC reflection target not available (checked ${_YAZE_GRPCPP_REFLECTION_TARGET})")
endif()

# Create a separate OBJECT library for proto files to break dependency cycles
# This allows yaze_agent to depend on the protos without depending on yaze_grpc_support
add_library(yaze_proto_gen OBJECT)

if(WIN32)
  target_compile_options(yaze_proto_gen PRIVATE
    "$<$<CXX_COMPILER_ID:MSVC>:/FI${_YAZE_GRPC_WIN_COMPAT}>"
    "$<$<CXX_COMPILER_ID:Clang>:-include${_YAZE_GRPC_WIN_COMPAT}>"
    "$<$<CXX_COMPILER_ID:GNU>:-include${_YAZE_GRPC_WIN_COMPAT}>"
  )
endif()
target_add_protobuf(yaze_proto_gen
  ${PROJECT_SOURCE_DIR}/src/protos/rom_service.proto
  ${PROJECT_SOURCE_DIR}/src/protos/canvas_automation.proto
  ${PROJECT_SOURCE_DIR}/src/protos/imgui_test_harness.proto
  ${PROJECT_SOURCE_DIR}/src/protos/emulator_service.proto
  ${PROJECT_SOURCE_DIR}/src/protos/visual_service.proto
)

# Link proto gen to protobuf and ensure gRPC headers are on include path
target_link_libraries(yaze_proto_gen PUBLIC ${YAZE_PROTOBUF_TARGETS})
target_include_directories(
  yaze_proto_gen
  PUBLIC
    ${_YAZE_GRPC_INCLUDE_DIR}
    $<TARGET_PROPERTY:${_YAZE_GRPCPP_TARGET},INTERFACE_INCLUDE_DIRECTORIES>
)

# Package proto objects into a single static lib to avoid duplicate symbols.
# Headless CLI targets (yaze_cli_core, z3ed, yaze_test_cli) link only this
# library so they never pull in ImGuiTestEngine or GUI gRPC server services.
add_library(yaze_proto_lib STATIC)
target_sources(yaze_proto_lib PRIVATE $<TARGET_OBJECTS:yaze_proto_gen>)
target_include_directories(
  yaze_proto_lib
  PUBLIC
    ${CMAKE_BINARY_DIR}/gens
    ${_YAZE_GRPC_INCLUDE_DIR}
    ${_gRPC_PROTOBUF_WELLKNOWN_INCLUDE_DIR}
    $<TARGET_PROPERTY:${_YAZE_GRPCPP_TARGET},INTERFACE_INCLUDE_DIRECTORIES>
)
target_link_libraries(yaze_proto_lib PUBLIC
  ${_YAZE_GRPCPP_TARGET}
  ${YAZE_PROTOBUF_TARGETS}
)
set_target_properties(yaze_proto_lib PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

# Some system gRPC configs omit libgrpc++ in INTERFACE_LINK_LIBRARIES.
# Add an explicit fallback for system builds to avoid undefined symbols.
if((YAZE_PREFER_SYSTEM_GRPC OR YAZE_USE_SYSTEM_DEPS) AND NOT WIN32)
  get_target_property(_is_imported ${_YAZE_GRPCPP_TARGET} IMPORTED)
  if(_is_imported)
    find_library(_YAZE_GRPCPP_LIB NAMES grpc++ grpc++_unsecure)
    if(_YAZE_GRPCPP_LIB)
      target_link_libraries(yaze_proto_lib PUBLIC ${_YAZE_GRPCPP_LIB})
    else()
      message(WARNING "System gRPC detected but libgrpc++ not found in link path")
    endif()
  endif()
endif()

target_include_directories(yaze_grpc_support PUBLIC
  ${CMAKE_BINARY_DIR}/gens
  ${_YAZE_GRPC_INCLUDE_DIR}
  ${_gRPC_PROTOBUF_WELLKNOWN_INCLUDE_DIR}
)

if(TARGET yaze_emulator)
  add_dependencies(yaze_emulator yaze_proto_gen)
  target_link_libraries(yaze_emulator PUBLIC yaze_proto_lib)
endif()

if(TARGET yaze_cli_core)
  add_dependencies(yaze_cli_core yaze_proto_gen)
  target_link_libraries(yaze_cli_core PUBLIC yaze_proto_lib)
endif()

# Link gRPC and protobuf libraries (single point of linking)
target_link_libraries(yaze_grpc_support PUBLIC
  yaze_proto_lib
  ${_YAZE_GRPCPP_TARGET}
  ${_YAZE_GRPCPP_REFLECTION_TARGET}
  ${YAZE_PROTOBUF_TARGETS}
)

set_target_properties(yaze_grpc_support PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

# Ensure proto generation completes before any target that consumes the headers.
if(TARGET yaze_app_core_lib)
  add_dependencies(yaze_app_core_lib yaze_proto_gen)
endif()
if(TARGET yaze_app_objcxx)
  add_dependencies(yaze_app_objcxx yaze_proto_gen)
endif()

# Platform-specific compile definitions
if(UNIX AND NOT APPLE)
  target_compile_definitions(yaze_grpc_support PRIVATE linux stricmp=strcasecmp)
elseif(YAZE_PLATFORM_MACOS)
  target_compile_definitions(yaze_grpc_support PRIVATE MACOS)
elseif(YAZE_PLATFORM_IOS)
  target_compile_definitions(yaze_grpc_support PRIVATE YAZE_IOS)
elseif(WIN32)
  target_compile_definitions(yaze_grpc_support PRIVATE WINDOWS)
endif()

message(STATUS "✓ yaze_grpc_support library configured (consolidated gRPC/protobuf)")
