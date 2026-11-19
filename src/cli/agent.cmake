set(_YAZE_NEEDS_AGENT FALSE)

# yaze_agent keeps the external CLI harness (SubprocessRunner), one
# OpenAI-compatible local server client, the editor control HTTP server, and
# the proposal registry used by the proposal drawer.

set(YAZE_AGENT_CORE_SOURCES
  cli/service/ai/ai_service.cc
  cli/service/ai/subprocess_runner.cc
  cli/service/ai/cli_harness_service.cc
  cli/service/ai/openai_compatible_client.cc
  cli/service/ai/agent_backend_registry.cc
  cli/handlers/agent/agent_backend_commands.cc
  cli/service/planning/proposal_registry.cc
  cli/service/planning/tile16_proposal_generator.cc
  cli/service/api/http_server.cc
  cli/service/api/api_handlers.cc
  cli/service/api/bonjour_publisher.cc
)

if(EMSCRIPTEN)
  # Browser builds do not spawn local CLIs or listen with cpp-httplib.
  set(YAZE_AGENT_CORE_SOURCES
    cli/service/ai/ai_service.cc
    cli/service/planning/proposal_registry.cc
    cli/service/planning/tile16_proposal_generator.cc
  )
  add_library(yaze_agent STATIC ${YAZE_AGENT_CORE_SOURCES})
  target_link_libraries(yaze_agent PUBLIC
    yaze_cli_core
    yaze_common
    yaze_util
    yaze_app_core_lib
    yaze_zelda3
    ${ABSL_TARGETS}
  )
  if(YAZE_ENABLE_JSON)
    target_link_libraries(yaze_agent PUBLIC nlohmann_json::nlohmann_json)
    target_compile_definitions(yaze_agent PUBLIC YAZE_WITH_JSON)
  endif()
  target_include_directories(yaze_agent PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/inc
  )
  set_target_properties(yaze_agent PROPERTIES POSITION_INDEPENDENT_CODE ON)
  message(STATUS "yaze_agent configured for WASM without in-app AI providers")
  return()
endif()

if(YAZE_ENABLE_AGENT_CLI AND (YAZE_BUILD_CLI OR YAZE_BUILD_Z3ED))
  set(_YAZE_NEEDS_AGENT TRUE)
endif()
if(YAZE_BUILD_AGENT_UI)
  set(_YAZE_NEEDS_AGENT TRUE)
endif()
if(YAZE_BUILD_TESTS AND NOT YAZE_MINIMAL_BUILD)
  set(_YAZE_NEEDS_AGENT TRUE)
endif()
if(YAZE_ENABLE_HTTP_API)
  set(_YAZE_NEEDS_AGENT TRUE)
endif()

if(NOT _YAZE_NEEDS_AGENT)
  add_library(yaze_agent INTERFACE)
  message(STATUS "yaze_agent stubbed out (agent CLI/UI disabled)")
  return()
endif()

add_library(yaze_agent STATIC ${YAZE_AGENT_CORE_SOURCES})

target_link_libraries(yaze_agent PUBLIC
  yaze_cli_core
  yaze_common
  yaze_util
  yaze_gfx
  yaze_gui
  yaze_app_core_lib
  yaze_zelda3
  yaze_emulator
  ${ABSL_TARGETS}
)

if(APPLE)
  target_link_libraries(yaze_agent PUBLIC "-framework Security" "-framework CoreFoundation")
endif()

if(NOT EMSCRIPTEN AND YAZE_HTTPLIB_TARGETS)
  target_link_libraries(yaze_agent PUBLIC ${YAZE_HTTPLIB_TARGETS})
endif()

target_include_directories(yaze_agent
  PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/inc
    ${CMAKE_SOURCE_DIR}/src/cli/handlers
    ${CMAKE_BINARY_DIR}/gens
)

if(SDL2_INCLUDE_DIR)
  target_include_directories(yaze_agent PUBLIC ${SDL2_INCLUDE_DIR})
endif()

if(YAZE_ENABLE_JSON)
  target_link_libraries(yaze_agent PUBLIC nlohmann_json::nlohmann_json)
  target_compile_definitions(yaze_agent PUBLIC YAZE_WITH_JSON)
endif()

set_target_properties(yaze_agent PROPERTIES POSITION_INDEPENDENT_CODE ON)
