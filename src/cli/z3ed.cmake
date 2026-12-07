# This file defines the z3ed command-line tool.

# Define base source files
set(Z3ED_BASE_SOURCES
  cli/cli_main.cc
  cli/util/autocomplete.cc
)

# Add WASM terminal bridge for Emscripten builds
if(EMSCRIPTEN)
  list(APPEND Z3ED_BASE_SOURCES
    cli/wasm_terminal_bridge.cc
    cli/wasm_z3ed_stub.cc
  )
endif()

add_executable(z3ed ${Z3ED_BASE_SOURCES})

if(APPLE)
  set_target_properties(z3ed PROPERTIES
    INSTALL_RPATH "@executable_path/../Frameworks"
  )
endif()

target_compile_definitions(z3ed PRIVATE
  $<$<NOT:$<CONFIG:Release>>:YAZE_ASSETS_PATH="${CMAKE_SOURCE_DIR}/assets">
)

# Stage the complete runtime asset tree for z3ed self-tests and direct use from
# a build directory. Release packages install the same tree separately.
if(EXISTS ${CMAKE_SOURCE_DIR}/assets)
  file(COPY ${CMAKE_SOURCE_DIR}/assets/ DESTINATION "${CMAKE_BINARY_DIR}/assets/")
  add_custom_command(TARGET z3ed POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/assets $<TARGET_FILE_DIR:z3ed>/assets
    COMMENT "Copying runtime assets for z3ed"
  )
endif()

target_include_directories(z3ed PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(z3ed PRIVATE
    yaze_cli_core
    ${ABSL_TARGETS}
)

if(YAZE_ENABLE_AGENT_CLI)
  target_link_libraries(z3ed PRIVATE yaze_cli_agent)
  target_compile_definitions(z3ed PRIVATE YAZE_ENABLE_AGENT_CLI)
endif()

if(Z3ED_AI)
    target_link_libraries(z3ed PRIVATE yaml-cpp)
endif()

if(YAZE_WITH_GRPC)
  message(STATUS "Adding headless gRPC proto client support to z3ed CLI")
  # Link generated proto/gRPC stubs only (no ImGuiTestEngine or GUI gRPC servers)
  target_link_libraries(z3ed PRIVATE yaze_proto_lib)
endif()

# Link standalone file dialog / macOS bundle path helpers (zero ImGui/editor
# deps) needed by yaze_util::GetResourcePath and yaze_zelda3.
if(APPLE AND TARGET yaze_apple_file_dialog)
  target_link_libraries(z3ed PRIVATE yaze_apple_file_dialog)
elseif(TARGET yaze_nfd_file_dialog)
  target_link_libraries(z3ed PRIVATE yaze_nfd_file_dialog)
endif()

# Add Emscripten-specific flags for WASM builds
if(EMSCRIPTEN)
  message(STATUS "Configuring z3ed for WASM terminal mode")
  # The WASM terminal bridge (cli/wasm_terminal_bridge.cc) drives the editor and
  # the browser AI/networking stack, so the Emscripten z3ed must link those
  # graphs even though the native CLI deliberately omits the editor graph.
  target_link_libraries(z3ed PRIVATE yaze_editor yaze_agent)
  if(TARGET yaze_net)
    target_link_libraries(z3ed PRIVATE yaze_net)
  endif()
  # Export the actual C functions from wasm_terminal_bridge.cc
  set_target_properties(z3ed PROPERTIES
    LINK_FLAGS "-s EXPORTED_FUNCTIONS='[\"_main\",\"_Z3edProcessCommand\",\"_Z3edIsReady\",\"_Z3edGetCompletions\",\"_Z3edSetApiKey\",\"_Z3edConfigureAI\",\"_Z3edLoadRomData\",\"_Z3edGetRomInfo\",\"_Z3edQueryResource\"]' -s EXPORTED_RUNTIME_METHODS='[\"ccall\",\"cwrap\",\"stringToUTF8\",\"UTF8ToString\"]' -s MODULARIZE=1 -s EXPORT_NAME='Z3edTerminal' --bind"
  )
  target_compile_definitions(z3ed PRIVATE YAZE_WASM_TERMINAL_MODE)
endif()
