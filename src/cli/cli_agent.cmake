# Registers `z3ed agent backends` and `z3ed agent ask`. The handler
# implementations live in yaze_agent so unit tests can call them without the
# z3ed executable. Browser builds keep the registration stub.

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

message(STATUS "yaze_cli_agent registers agent-backends and agent-ask")
