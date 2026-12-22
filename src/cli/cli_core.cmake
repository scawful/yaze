# Core CLI library (command registry + handlers)

set(_YAZE_CLI_COMMAND_HANDLERS
  cli/handlers/command_handlers.cc
)
if(EMSCRIPTEN)
  set(_YAZE_CLI_COMMAND_HANDLERS
    cli/handlers/command_handlers_browser.cc
  )
endif()

# The CLI sources yaze_editor calls directly. yaze_editor links only this
# library, so a GUI build with the agent stack disabled does not compile every
# z3ed command. Keep this list closed over its own cli/ includes.
set(YAZE_CLI_EDITOR_SHARED_SOURCES
  cli/flags.cc
  cli/handlers/game/dungeon_census_commands.cc
  cli/handlers/game/dungeon_commands.cc
  cli/handlers/game/dungeon_edit_commands.cc
  cli/handlers/game/dungeon_edit_commands_entrances.cc
  cli/handlers/game/dungeon_edit_commands_objects.cc
  cli/handlers/game/dungeon_edit_commands_palettes_doors.cc
  cli/handlers/game/dungeon_edit_commands_pots.cc
  cli/handlers/game/dungeon_edit_commands_sprites.cc
  cli/handlers/game/dungeon_design_audit_commands.cc
  cli/handlers/game/dungeon_fun_metrics_commands.cc
  cli/handlers/game/dungeon_expanded_commands.cc
  cli/handlers/game/dungeon_find_commands.cc
  cli/handlers/game/dungeon_render_object_plan.cc
  cli/handlers/game/dungeon_room_states_commands.cc
  cli/handlers/game/sprite_sheet_catalog.cc
  cli/handlers/game/dungeon_sprite_audits.cc
  cli/handlers/game/spriteset_slot.cc
  cli/handlers/game/oracle_doctor_commands.cc
  cli/handlers/game/overworld_inspect.cc
  cli/handlers/game/overworld_tile16_refs.cc
  cli/handlers/game/overworld_tile_reference.cc
  cli/handlers/game/progression_commands.cc
  cli/handlers/tools/dungeon_doctor_commands.cc
  cli/handlers/tools/message_doctor_commands.cc
  cli/handlers/tools/overworld_connectivity.cc
  cli/handlers/tools/overworld_doctor_commands.cc
  cli/handlers/tools/overworld_validate_commands.cc
  cli/handlers/game/minecart_commands.cc
  cli/handlers/game/oracle_menu_commands.cc
  cli/handlers/game/oracle_smoke_check_commands.cc
  cli/handlers/rom/mock_rom.cc
  cli/service/agent/tools/project_graph_tool.cc
  cli/service/resources/command_context.cc
  cli/service/resources/command_handler.cc
  cli/service/rom/rom_sandbox_manager.cc
)

add_library(yaze_cli_editor_shared STATIC ${YAZE_CLI_EDITOR_SHARED_SOURCES})

set_target_properties(yaze_cli_editor_shared PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_include_directories(yaze_cli_editor_shared PUBLIC
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/inc
  ${CMAKE_BINARY_DIR}/gens
)

target_link_libraries(yaze_cli_editor_shared PUBLIC
  yaze_common
  yaze_util
  yaze_core_lib
  yaze_rom
  yaze_zelda3
  yaze_hack_oracle
  yaze_emulator_core
  ${ABSL_TARGETS}
)

if(YAZE_ENABLE_JSON)
  target_link_libraries(yaze_cli_editor_shared PUBLIC nlohmann_json::nlohmann_json)
endif()

set(YAZE_CLI_CORE_SOURCES
  cli/cli.cc
  cli/global_flags.cc
  cli/subcommand_routes.cc
  cli/util/ansi_style.cc
  cli/service/command_registry.cc
  cli/service/usage_schema.cc
  cli/service/resources/resource_catalog.cc
  cli/service/resources/resource_context_builder.cc
  cli/handlers/mesen_handlers.cc
  ${_YAZE_CLI_COMMAND_HANDLERS}

  cli/handlers/graphics/gfx.cc
  cli/handlers/graphics/hex_commands.cc
  cli/handlers/graphics/palette.cc
  cli/handlers/graphics/palette_commands.cc
  cli/handlers/graphics/sprite_commands.cc

  cli/handlers/game/annotation_commands.cc
  cli/handlers/game/atlas_commands.cc
  cli/handlers/game/gameplay_regression.cc
  cli/handlers/game/playtest_report_commands.cc
  cli/handlers/game/dialogue_commands.cc
  cli/handlers/game/dungeon_collision_commands.cc
  cli/handlers/game/dungeon_room_diff_commands.cc
  cli/handlers/game/dungeon_graph_commands.cc
  cli/handlers/game/dungeon_group_commands.cc
  cli/handlers/game/dungeon_map_commands.cc
  cli/handlers/game/dungeon_abyss_gbc_commands.cc
  cli/handlers/game/dungeon_render_commands.cc
  cli/handlers/game/dungeon_tile8_catalog.cc
  cli/handlers/game/dungeon_tile8_report.cc
  cli/handlers/game/dungeon_tile8_trace.cc
  cli/handlers/game/dungeon_wall_profile_commands.cc
  cli/handlers/game/dungeon_door_stamp_audit_commands.cc
  cli/handlers/game/dungeon_compose_walls.cc
  cli/handlers/game/dungeon_room_patterns.cc
  cli/handlers/game/dungeon_tile_type_commands.cc
  cli/handlers/game/dungeon_stream_plan_commands.cc
  cli/handlers/game/message.cc

  # Headless rendering (used by dungeon-render command and HTTP render endpoint)
  app/service/headless_overlay_renderer.cc
  app/service/render_service.cc
  cli/handlers/game/message_commands.cc
  cli/handlers/game/music_commands.cc
  cli/handlers/game/overworld_commands.cc
  cli/handlers/game/terrain_catalog_commands.cc
  cli/handlers/game/overworld_graph_commands.cc
  cli/handlers/game/overworld_tile16_catalog_commands.cc
  cli/handlers/game/overworld_tile16_inventory_commands.cc
  cli/handlers/game/overworld_tile16_reuse_audit.cc
  cli/handlers/game/overworld_structure_audits.cc
  cli/handlers/game/overworld_tile_catalog_commands.cc
  cli/handlers/game/overworld_map_diff_commands.cc
  cli/handlers/game/overworld_render_commands.cc
  cli/handlers/game/overworld_scratch_commands.cc
  cli/handlers/game/sprite_render_commands.cc
  cli/handlers/game/sprite_frame_ownership.cc
  cli/handlers/game/dungeon_action_review.cc
  cli/handlers/game/overworld_copy_writer_commands.cc
  cli/handlers/game/overworld_walk_commands.cc
  cli/handlers/game/overworld_overlap_commands.cc
  cli/handlers/game/overworld_board_commands.cc
  cli/handlers/game/overworld_expanded_table_audit_commands.cc
  cli/handlers/game/overworld_sprite_edit_commands.cc
  cli/handlers/game/overworld_preview_pack_commands.cc
  cli/handlers/graphics/kit_page_import_commands.cc
  cli/handlers/graphics/gfx_source_import_commands.cc

  cli/handlers/net/net_commands.cc

  cli/handlers/rom/project_bundle_archive_commands.cc
  cli/handlers/rom/project_bundle_verify_commands.cc
  cli/handlers/rom/project_commands.cc
  cli/handlers/rom/project_plan_commands.cc
  cli/handlers/rom/private_rom_preview.cc
  cli/handlers/rom/proposal_preview_commands.cc
  cli/handlers/rom/review_proposal_commands.cc
  cli/handlers/rom/rom_commands.cc

  cli/handlers/tools/dungeon_object_validate_commands.cc
  cli/handlers/tools/graphics_doctor_commands.cc
  cli/handlers/graphics/gfx_catalog_search.cc
  cli/handlers/graphics/gfx_sheet_inventory_commands.cc
  cli/handlers/graphics/game_primitive_commands.cc
  cli/handlers/graphics/gfx_sheet_window_commands.cc
  cli/handlers/graphics/graphics_context_commands.cc
  cli/handlers/graphics/gfx_sheet_png_commands.cc
  cli/handlers/graphics/gfx_tilemap_render_command.cc
  cli/handlers/tools/gui_commands.cc
  cli/handlers/tools/hex_inspector_commands.cc
  cli/handlers/game/oracle_alloc_commands.cc
  cli/handlers/game/overworld_area_split_commands.cc
  cli/handlers/tools/overworld_allocation_commands.cc
  cli/handlers/tools/overworld_exit_camera_audit_commands.cc
  cli/handlers/tools/overworld_grouping_preflight_commands.cc
  cli/handlers/tools/resource_commands.cc
  cli/handlers/tools/rom_compare_commands.cc
  cli/handlers/tools/rom_doctor_commands.cc
  cli/handlers/tools/sprite_doctor_commands.cc
  cli/handlers/tools/test_cli_commands.cc
  cli/handlers/tools/test_helpers_commands.cc

  cli/service/gui/canvas_automation_client.cc
  cli/service/gui/gui_automation_client.cc
  cli/service/net/z3ed_network_client.cc
  cli/service/testing/test_suite_loader.cc
  cli/service/testing/test_suite_reporter.cc
  cli/service/testing/test_suite_writer.cc
  cli/service/testing/test_workflow_generator.cc
)

# iOS force-loads the bundled static archive; message_data.cc is already
# compiled into yaze_editor, so including it here causes duplicate symbols.
if(NOT YAZE_PLATFORM_IOS)
  list(APPEND YAZE_CLI_CORE_SOURCES
    app/editor/message/message_charmap.cc
    app/editor/message/message_data.cc
    app/editor/message/message_source_sync.cc
  )
endif()

if(YAZE_ENABLE_GRPC)
  list(APPEND YAZE_CLI_CORE_SOURCES
    cli/handlers/tools/emulator_commands.cc
  )
endif()

# miniz comes from yaze_miniz (util.cmake) through yaze_util.
add_library(yaze_cli_core STATIC ${YAZE_CLI_CORE_SOURCES})
target_include_directories(yaze_cli_core PRIVATE ${CMAKE_BINARY_DIR})

set_target_properties(yaze_cli_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The GUI alone reaches the CLI only through yaze_cli_editor_shared.
if(NOT (YAZE_BUILD_Z3ED OR YAZE_BUILD_TESTS OR YAZE_BUILD_CLI OR
        YAZE_BUILD_AGENT_UI OR YAZE_ENABLE_AGENT_CLI OR YAZE_ENABLE_GRPC))
  set_target_properties(yaze_cli_core PROPERTIES EXCLUDE_FROM_ALL TRUE)
endif()

target_include_directories(yaze_cli_core PUBLIC
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/inc
  ${CMAKE_BINARY_DIR}/gens
  ${CMAKE_SOURCE_DIR}/ext/miniz
)

target_link_libraries(yaze_cli_core PUBLIC
  yaze_cli_editor_shared
  yaze_common
  yaze_util
  yaze_core_lib
  yaze_rom
  yaze_gfx
  yaze_zelda3
  yaze_hack_oracle
  yaze_emulator_core
  ${ABSL_TARGETS}
)

if(YAZE_ENABLE_JSON)
  target_link_libraries(yaze_cli_core PUBLIC nlohmann_json::nlohmann_json)
endif()

# libpng for headless dungeon rendering (render_service.cc)
if(NOT YAZE_PLATFORM_IOS)
  find_package(PNG QUIET)
  if(PNG_FOUND)
    target_link_libraries(yaze_cli_core PUBLIC PNG::PNG)
    target_compile_definitions(yaze_cli_core PUBLIC YAZE_CLI_HAS_PNG)
  else()
    message(STATUS "Using bundled miniz for headless PNG encoding")
  endif()
endif()

if(NOT EMSCRIPTEN AND YAZE_HTTPLIB_TARGETS)
  target_link_libraries(yaze_cli_core PUBLIC ${YAZE_HTTPLIB_TARGETS})
endif()

# When gRPC is enabled, app/service/grpc_support.cmake wires yaze_cli_core to
# yaze_proto_gen + yaze_proto_lib (generated client stubs only, no ImGuiTestEngine).

message(STATUS "✓ yaze_cli_core configured")
