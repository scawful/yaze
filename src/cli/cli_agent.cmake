# Stub for the removed in-app `z3ed agent` chat loop. Deterministic ROM
# commands stay in yaze_cli_core. This target only exists so existing presets
# that still link yaze_cli_agent keep configuring.

set(YAZE_CLI_AGENT_SOURCES
  cli/handlers/agent_command_registration.cc
)

add_library(yaze_cli_agent STATIC ${YAZE_CLI_AGENT_SOURCES})

set_target_properties(yaze_cli_agent PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_include_directories(yaze_cli_agent PUBLIC
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/inc
)

target_link_libraries(yaze_cli_agent PUBLIC
  yaze_agent
  yaze_cli_core
  ${ABSL_TARGETS}
)

message(STATUS "yaze_cli_agent is a stub; in-app agent chat commands were removed")
