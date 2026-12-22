set(
  YAZE_APP_EDITOR_SRC
  app/editor/cutscene/ui/window/cutscene_camera_panel.cc
  app/editor/agent/agent_ui_controller.cc
  app/editor/agent/play_catalog.cc
  app/editor/agent/play_session.cc
  app/editor/agent/review_board.cc
  app/editor/agent/ui/review_boards/review_boards_view.cc
  app/editor/agent/ui/review_boards/review_boards_trust_ui.cc
  app/editor/code/assembly_editor.cc
  app/editor/code/assembly_editor_find_ui.cc
  app/editor/code/diagnostics_panel.cc
  app/editor/code/memory_editor.cc
  app/editor/code/project_file_editor.cc
  app/editor/dungeon/castle_guard_view.cc
  app/editor/dungeon/dungeon_mechanic_collision.cc
  app/editor/dungeon/d4_water_overlay.cc
  app/editor/dungeon/dungeon_abyss_gbc_controls.cc
  app/editor/dungeon/dungeon_project_wall_kit_controls.cc
  app/editor/dungeon/dungeon_canvas_connected_matrix.cc
  app/editor/dungeon/dungeon_canvas_connected_view.cc
  app/editor/dungeon/dungeon_canvas_context_menu.cc
  app/editor/dungeon/dungeon_canvas_debug.cc
  app/editor/dungeon/dungeon_canvas_issue_report.cc
  app/editor/dungeon/dungeon_canvas_overlays.cc
  app/editor/dungeon/dungeon_canvas_proposal_preview.cc
  app/editor/dungeon/dungeon_proposal_markup.cc
  app/editor/dungeon/dungeon_canvas_room_chrome.cc
  app/editor/dungeon/dungeon_canvas_room_frame.cc
  app/editor/dungeon/dungeon_canvas_room_render.cc
  app/editor/dungeon/dungeon_canvas_viewer.cc
  app/editor/dungeon/dungeon_entrance_camera.cc
  app/editor/dungeon/dungeon_editor_v2.cc
  app/editor/dungeon/object_coverage_model.cc
  app/editor/dungeon/dungeon_editor_v2_entrance_camera.cc
  app/editor/dungeon/dungeon_editor_v2_persistence.cc
  app/editor/dungeon/dungeon_editor_v2_undo.cc
  app/editor/dungeon/dungeon_editor_v2_room_edits.cc
  app/editor/dungeon/dungeon_editor_v2_chest_edits.cc
  app/editor/dungeon/dungeon_editor_v2_selection_edits.cc
  app/editor/dungeon/dungeon_editor_v2_connection_edits.cc
  app/editor/dungeon/dungeon_editor_v2_render_context.cc
  app/editor/dungeon/dungeon_editor_v2_context.cc
  app/editor/dungeon/dungeon_editor_v2_graphics_preview.cc
  app/editor/dungeon/dungeon_editor_v2_ownership.cc
  app/editor/dungeon/dungeon_editor_v2_room_transfer.cc
  app/editor/dungeon/dungeon_room_edit.cc
  app/editor/dungeon/dungeon_selection_edit.cc
  app/editor/dungeon/dungeon_connection_edit.cc
  app/editor/dungeon/dungeon_room_merge.cc
  app/editor/dungeon/dungeon_bring_in.cc
  app/editor/core/bring_in_view.cc
  app/editor/dungeon/dungeon_editor_v2_bring_in.cc
  app/editor/dungeon/dungeon_room_transfer.cc
  app/editor/dungeon/dungeon_room_document_file.cc
  app/editor/dungeon/dungeon_room_transfer_json.cc
  app/editor/dungeon/dungeon_editor_v2_object_coverage.cc
  app/editor/dungeon/dungeon_object_editor_ui.cc
  app/editor/dungeon/dungeon_object_interaction.cc
  app/editor/dungeon/custom_object_create_dialog.cc
  app/editor/dungeon/dungeon_object_selector.cc
  app/editor/dungeon/dungeon_overlay_controls.cc
  app/editor/dungeon/dungeon_render_context.cc
  app/editor/dungeon/dungeon_rendering_helpers.cc
  app/editor/dungeon/dungeon_room_composite.cc
  app/editor/dungeon/dungeon_room_loader.cc
  app/editor/dungeon/dungeon_room_selector.cc
  app/editor/dungeon/dungeon_toolset.cc
  app/editor/dungeon/dungeon_usage_tracker.cc
  app/editor/dungeon/interaction/door_interaction_handler.cc
  app/editor/dungeon/interaction/interaction_coordinator.cc
  app/editor/dungeon/interaction/interaction_mode.cc
  app/editor/dungeon/interaction/item_interaction_handler.cc
  app/editor/dungeon/interaction/sprite_interaction_handler.cc
  app/editor/dungeon/interaction/tile_object_handler.cc
  app/editor/annotation/annotation_canvas_controller.cc
  app/editor/annotation/annotation_canvas_tool.cc
  app/editor/annotation/annotation_store_registry.cc
  app/editor/dungeon/dungeon_canvas_room_states.cc
  app/editor/dungeon/room_state_preview.cc
  app/editor/dungeon/dungeon_editor_v2_minecart.cc
  app/editor/dungeon/dungeon_editor_v2_minecart_nodes.cc
  app/editor/dungeon/dungeon_canvas_minecart_nodes.cc
  app/editor/dungeon/ui/crumble/crumble_floor_model.cc
  app/editor/dungeon/ui/crumble/crumble_floor_view.cc
  app/editor/dungeon/ui/minecart/minecart_canvas_tool.cc
  app/editor/dungeon/ui/minecart/minecart_collision_tool.cc
  app/editor/dungeon/ui/minecart/minecart_rail_tools.cc
  app/editor/dungeon/minecart_track_source.cc
  app/editor/dungeon/object_selection.cc
  app/editor/dungeon/selectors/object_selector_content.cc
  app/editor/dungeon/ui/reporting/dungeon_issue_report_storage.cc
  app/editor/dungeon/ui/window/dungeon_placed_pattern.cc
  app/editor/dungeon/ui/window/placed_pattern_save.cc
  app/editor/dungeon/ui/window/dungeon_wall_kit_studio_audit.cc
  app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.cc
  app/editor/dungeon/ui/window/minecart_track_editor_panel.cc
  app/editor/dungeon/ui/window/object_tile_editor_panel.cc
  app/editor/dungeon/ui/window/room_tag_editor_panel.cc
  app/editor/dungeon/ui/window/sprite_editor_panel.cc
  app/editor/dungeon/ui/window/object_coverage_panel.cc
  app/editor/dungeon/ui/window/dungeon_fun_metrics_panel.cc
  app/editor/dungeon/widgets/dungeon_status_bar.cc
  app/editor/dungeon/widgets/dungeon_workbench_toolbar.cc
  app/editor/dungeon/workspace/dungeon_pit_damage_view_model.cc
  app/editor/dungeon/workspace/dungeon_workbench_content.cc
  app/editor/dungeon/workspace/dungeon_workbench_layout.cc
  app/editor/dungeon/workspace/room_graphics_content.cc
  app/editor/dungeon/workspace/room_matrix_census.cc
  app/editor/dungeon/workspace/room_matrix_playtest.cc
  app/editor/core/resource_label_ui.cc
  app/editor/editor_manager.cc
  app/editor/editor_manager_assets.cc
  app/editor/editor_manager_control.cc
  app/editor/editor_manager_frame.cc
  app/editor/editor_manager_project_build.cc
  app/editor/editor_manager_project_io.cc
  app/editor/editor_manager_bring_in.cc
  app/editor/editor_manager_history.cc
  app/editor/editor_manager_private_rom_diff.cc
  app/editor/editor_manager_proposals.cc
  app/editor/editor_manager_project_views.cc
  app/editor/editor_manager_rom_lifecycle.cc
  app/editor/editor_manager_sessions.cc
  app/editor/graphics/custom_gfx_preview_cache.cc
  app/editor/graphics/gfx_group_editor.cc
  app/editor/graphics/gfx_group_editor_main.cc
  app/editor/graphics/graphics_editor.cc
  app/editor/graphics/graphics_slot_palette_selection.cc
  app/editor/graphics/ui/scratch/graphics_scratch_stroke.cc
  app/editor/graphics/ui/scratch/graphics_scratch_view.cc
  app/editor/graphics/graphics_scratch_storage.cc
  app/editor/overworld/shape_presets.cc
  app/editor/graphics/link_sprite_panel.cc
  app/editor/graphics/palette_controls_panel.cc
  app/editor/graphics/paletteset_editor_panel.cc
  app/editor/graphics/pixel_editor_annotations.cc
  app/editor/graphics/pixel_editor_panel.cc
  app/editor/graphics/pixel_editor_donor.cc
  app/editor/graphics/pixel_editor_tablet.cc
  app/editor/graphics/pixel_editor_ux_helpers.cc
  app/editor/graphics/polyhedral_editor_panel.cc
  app/editor/graphics/project_graphics_assets_panel.cc
  app/editor/graphics/screen_editor.cc
  app/editor/graphics/screen_menu_tilemap_editor.cc
  app/editor/graphics/sheet_browser_panel.cc
  app/editor/graphics/sheet_browser_source_presentation.cc
  app/editor/graphics/trade_chain_panel.cc
  app/editor/graphics/sheet_png_transfer.cc
  app/editor/graphics/catalog_palette_preview.cc
  app/editor/graphics/catalog_tile_browser.cc
  app/editor/graphics/catalog_object_transfer.cc
  app/editor/graphics/pixel_index_command.cc
  app/editor/graphics/color_id_permutation.cc
  app/editor/graphics/scratch_color_id_command.cc
  app/editor/graphics/sheet_image_import.cc
  app/editor/graphics/art_stamp_slicer.cc
  app/editor/graphics/ui/image_import/image_import_view.cc
  app/editor/graphics/pixel_clipboard.cc
  app/editor/graphics/graphics_save_plan.cc
  app/editor/graphics/graphics_sheet_sync.cc
  app/editor/graphics/graphics_palette_preview.cc
  app/editor/graphics/graphics_usage_palette.cc
  app/editor/graphics/graphics_edit_context.cc
  app/editor/graphics/palette_pixel_command.cc
  app/editor/graphics/palette_reorder_control.cc
  app/editor/graphics/screen_graphics_context.cc
  app/editor/overworld/overworld_graphics_context.cc
  app/editor/sprite/actor_review.cc
  app/editor/sprite/actor_canvas_preview.cc
  app/editor/sprite/sprite_graphics_context.cc
  app/editor/graphics/assembled_paint.cc
  app/editor/graphics/usage_preview.cc
  app/editor/graphics/ui/usage/usage_preview_view.cc
  app/editor/hack/workflow/hack_workflow_backend_factory.cc
  app/editor/hack/workflow/manifest_only_hack_workflow_backend.cc
  app/editor/hack/workflow/build_log_view.cc
  app/editor/hack/workflow/project_workflow_output_panel.cc
  app/editor/hack/workflow/workflow_activity_widgets.cc
  app/editor/layout/layout_designer/layout_designer_panel.cc
  app/editor/menu/activity_bar.cc
  app/editor/menu/activity_bar_actions_registry.cc
  app/editor/menu/menu_builder.cc
  app/editor/menu/published_beta_panel.cc
  app/editor/menu/menu_orchestrator.cc
  app/editor/menu/menu_shortcut_labels.cc
  app/editor/menu/recent_files_menu_model.cc
  app/editor/menu/right_drawer_manager.cc
  app/editor/menu/status_bar.cc
  app/editor/menu/ui_area_annotator.cc
  app/editor/menu/ui_component_browser.cc
  app/editor/menu/window_browser.cc
  app/editor/menu/window_sidebar.cc
  app/editor/message/message_charmap.cc
  app/editor/message/message_comparison.cc
  app/editor/message/message_context_index.cc
  app/editor/message/message_data.cc
  app/editor/message/message_editor.cc
  app/editor/message/message_editor_compare.cc
  app/editor/message/message_editor_font.cc
  app/editor/message/message_editor_context.cc
  app/editor/message/message_editor_new_message.cc
  app/editor/message/message_editor_review.cc
  app/editor/message/message_editor_source_ui.cc
  app/editor/message/message_preview.cc
  app/editor/message/message_review.cc
  app/editor/message/message_source_sync.cc
  app/editor/music/instrument_editor_view.cc
  app/editor/music/music_editor.cc
  app/editor/music/music_player.cc
  app/editor/music/piano_roll_view.cc
  app/editor/music/sample_editor_view.cc
  app/editor/music/song_browser_view.cc
  app/editor/music/tracker_view.cc
  app/editor/oracle/oracle_hack_workflow_backend.cc
  app/editor/oracle/planning_board_data.cc
  app/editor/planning/planning_editor.cc
  app/editor/planning/plan_work_list.cc
  app/editor/oracle/panels/annotation_overlay_panel.cc
  app/editor/oracle/panels/apothecary_panel.cc
  app/editor/oracle/panels/item_progression_panel.cc
  app/editor/oracle/panels/menu_inspector_panel.cc
  app/editor/oracle/panels/oracle_validation_panel.cc
  app/editor/oracle/panels/oracle_validation_view_model.cc
  app/editor/oracle/panels/progression_dashboard_panel.cc
  app/editor/oracle/panels/story_event_graph_panel.cc
  app/editor/oracle/panels/world_atlas_panel.cc
  app/editor/overworld/automation.cc
  app/editor/overworld/canvas/canvas_navigation_manager.cc
  app/editor/overworld/canvas/overworld_canvas_annotations.cc
  app/editor/overworld/canvas/overworld_canvas_layout.cc
  app/editor/overworld/canvas/overworld_canvas_renderer.cc
  app/editor/overworld/canvas/overworld_collision_overlay.cc
  app/editor/overworld/canvas/overworld_context_actions.cc
  app/editor/overworld/canvas/overworld_diagnostics_overlay.cc
  app/editor/overworld/canvas/overworld_navigation.cc
  app/editor/overworld/core/interaction_coordinator.cc
  app/editor/overworld/entity/entity.cc
  app/editor/overworld/entity/entity_mutation_service.cc
  app/editor/overworld/entity/entity_operations.cc
  app/editor/overworld/entity/entity_workbench.cc
  app/editor/overworld/entity/overworld_entity_renderer.cc
  app/editor/overworld/entity/fly_location_layer.cc
  app/editor/overworld/flight_path_overlay.cc
  app/editor/overworld/maps/map_properties.cc
  app/editor/overworld/maps/map_refresh_coordinator.cc
  app/editor/overworld/maps/map_texture_coordinator.cc
  app/editor/overworld/maps/overworld_map_metadata.cc
  app/editor/overworld/maps/overworld_property_edit.cc
  app/editor/overworld/overworld_editor.cc
  app/editor/overworld/catalog_drop_editor.cc
  app/editor/overworld/catalog_drop_session.cc
  app/editor/overworld/overworld_bring_in.cc
  app/editor/overworld/overworld_editor_bring_in.cc
  app/editor/overworld/overworld_editor_context.cc
  app/editor/overworld/overworld_map_merge.cc
  app/editor/overworld/overworld_map_review.cc
  app/editor/overworld/overworld_png_export.cc
  app/editor/overworld/overworld_png_export_ui.cc
  app/editor/overworld/live_proposal_editor.cc
  app/editor/overworld/project_graphics_source.cc
  app/editor/overworld/project_graphics_source_ui.cc
  app/editor/overworld/project_graphics_import.cc
  app/editor/overworld/project_graphics_import_command.cc
  app/editor/overworld/project_graphics_import_controller.cc
  app/editor/overworld/project_graphics_import_ui.cc
  app/editor/overworld/lyra_terrain_canvas.cc
  app/editor/overworld/minish_canvas.cc
  app/editor/overworld/minish_terrain.cc
  app/editor/overworld/lyra_map_authoring_ui.cc
  app/editor/dungeon/ui/window/custom_collision_panel.cc
  app/editor/dungeon/ui/window/item_editor_panel.cc
  app/editor/dungeon/ui/window/water_fill_panel.cc
  app/editor/overworld/painting/tile_painting_manager.cc
  app/editor/overworld/panels/area_graphics_panel.cc
  app/editor/overworld/panels/debug_window_panel.cc
  app/editor/overworld/panels/gfx_groups_panel.cc
  app/editor/overworld/panels/map_properties_panel.cc
  app/editor/overworld/panels/overworld_diagnostics_panel.cc
  app/editor/overworld/panels/overworld_item_list_panel.cc
  app/editor/overworld/panels/plan_art_panel.cc
  app/editor/overworld/panels/scratch_space_panel.cc
  app/editor/overworld/panels/shape_presets_panel.cc
  app/editor/overworld/panels/tile16_inventory_panel.cc
  app/editor/overworld/panels/live_proposals_panel.cc
  app/editor/overworld/panels/usage_statistics_panel.cc
  app/editor/overworld/panels/v3_settings_panel.cc
  app/editor/overworld/tile16_editor.cc
  app/editor/overworld/tile16/tile16_edit_session.cc
  app/editor/overworld/tile16/tile16_edit_history.cc
  app/editor/overworld/ui/tiles/area_graphics_controls.cc
  app/editor/overworld/ui/tiles/overworld_sheet_preview.cc
  app/editor/overworld/ui/tiles/tile16_workbench.cc
  app/editor/overworld/ui/canvas/overworld_canvas_view.cc
  app/editor/overworld/ui/debug/debug_window_card.cc
  app/editor/overworld/ui/debug/usage_statistics_card.cc
  app/editor/overworld/ui/navigation/overworld_sidebar.cc
  app/editor/overworld/ui/navigation/overworld_toolbar.cc
  app/editor/overworld/ui/tiles/scratch_page_summary.cc
  app/editor/overworld/ui/tiles/scratch_space.cc
  app/editor/overworld/ui/tiles/shape_presets_view.cc
  app/editor/overworld/ui/tiles/tile16_editor_view.cc
  app/editor/overworld/ui/tiles/tile8_selector_view.cc
  app/editor/overworld/ui/window/expanded_area_inspector_panel.cc
  app/editor/overworld/ui/window/overworld_flight_path_panel.cc
  app/editor/palette/palette_editor.cc
  app/editor/palette/palette_editor_catalog.cc
  app/editor/palette/palette_group_panel.cc
  app/editor/palette/palette_utility.cc
  app/editor/registry/undo_manager.cc
  app/editor/session_types.cc
  app/editor/shell/coordinator/recent_projects_model.cc
  app/editor/shell/coordinator/ui_coordinator.cc
  app/editor/shell/coordinator/welcome_screen.cc
  app/editor/shell/coordinator/workspace_manager.cc
  app/editor/shell/editor_frame.cc
  app/editor/shell/dialogs/editor_selection_dialog.cc
  app/editor/shell/dialogs/new_project_dialog.cc
  app/editor/shell/dialogs/rom_load_options_dialog.cc
  app/editor/shell/feedback/feature_hint_manager.cc
  app/editor/shell/feedback/popup_manager.cc
  app/editor/shell/feedback/rom_backups_popup.cc
  app/editor/shell/feedback/ui_friction_report.cc
  app/editor/shell/feedback/ui_friction_reporter.cc
  app/editor/shell/windows/dashboard_panel.cc
  app/editor/shell/windows/project_management_panel.cc
  app/editor/shell/windows/proposal_inbox_panel.cc
  app/editor/shell/windows/pencil_review.cc
  app/editor/shell/windows/pencil_review_panel.cc
  app/editor/shell/windows/private_rom_pictures.cc
  app/editor/shell/windows/proposal_preview.cc
  app/editor/shell/windows/proposal_preview_data.cc
  app/editor/shell/windows/proposal_workspace_panel.cc
  app/editor/shell/windows/selection_properties_panel.cc
  app/editor/shell/windows/settings_panel.cc
  app/editor/sprite/sprite_drawer.cc
  app/editor/sprite/sprite_editor.cc
  app/editor/sprite/sprite_editor_gameplay.cc
  app/editor/sprite/sprite_editor_behavior.cc
  app/editor/sprite/sprite_editor_assets.cc
  app/editor/sprite/sprite_editor_catalog.cc
  app/editor/system/session/background_command_task.cc
  app/editor/system/session/default_editor_factories.cc
  app/editor/system/session/hack_manifest_save_validation.cc
  app/editor/overworld/entity/overworld_door_inspector.cc

)

set(
  YAZE_EDITOR_SYSTEM_PANELS_SRC
  app/editor/registry/content_registry.cc
  app/editor/layout/chrome_layout_solver.cc
  app/editor/layout/layout_coordinator.cc
  app/editor/layout/layout_designer/dock_tree.cc
  app/editor/layout/layout_designer/dock_tree_hit_test.cc
  app/editor/layout/layout_designer/dock_tree_json.cc
  app/editor/layout/layout_designer/dock_tree_renderer.cc
  app/editor/layout/layout_designer/drop_zone_suggester.cc
  app/editor/layout/layout_designer/panel_palette.cc
  app/editor/layout/layout_designer/split_boundary_drag.cc
  app/editor/layout/layout_designer/tree_undo_stack.cc
  app/editor/layout/layout_manager.cc
  app/editor/layout/layout_presets.cc
  app/editor/layout/window_delegate.cc
  app/editor/system/workspace/editor_activator.cc
  app/editor/system/workspace/editor_registry.cc
  app/editor/system/workspace/panel_host.cc
  app/editor/system/workspace/workspace_window_manager.cc
  app/editor/system/workspace/workspace_window_manager_state.cc
  app/editor/system/workspace/workspace_window_manager_support.cc
  app/editor/system/workspace/file_browser.cc
  app/editor/system/workspace/panel_admission.cc
  app/editor/system/workspace/proposal_drawer.cc
)

set(
  YAZE_EDITOR_SYSTEM_SESSION_SRC
  app/editor/system/session/build_log_view_model.cc
  app/editor/system/session/collision_source_pairing.cc
  app/editor/system/session/extension_manager.cc
  app/editor/system/session/project_manager.cc
  app/editor/system/session/comparison_request.cc
  app/editor/system/session/project_manager_build.cc
  app/editor/system/session/project_build_workflow.cc
  app/editor/system/session/rom_file_manager.cc
  app/editor/system/session/rom_lifecycle_manager.cc
  app/editor/system/session/session_coordinator.cc
  app/editor/system/session/user_settings.cc
)

set(
  YAZE_EDITOR_SYSTEM_SHORTCUTS_SRC
  app/editor/system/commands/command_manager.cc
  app/editor/system/commands/command_palette.cc
  app/editor/system/commands/command_palette_goto.cc
  app/editor/system/commands/command_palette_providers.cc
  app/editor/system/commands/shortcut_manager.cc
  app/editor/system/commands/shortcut_configurator.cc
)

#Editor system split targets(panels / session / shortcuts)
add_library(yaze_editor_system_panels STATIC ${YAZE_EDITOR_SYSTEM_PANELS_SRC})
add_library(yaze_editor_system_session STATIC ${YAZE_EDITOR_SYSTEM_SESSION_SRC})
add_library(yaze_editor_system_shortcuts STATIC ${YAZE_EDITOR_SYSTEM_SHORTCUTS_SRC})

foreach(target_name IN ITEMS
  yaze_editor_system_panels
  yaze_editor_system_session
  yaze_editor_system_shortcuts
)
  target_precompile_headers(${target_name} PRIVATE
    "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/src/yaze_pch.h>"
  )

  target_include_directories(${target_name} PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/ext
    ${CMAKE_SOURCE_DIR}/ext/imgui
    ${CMAKE_SOURCE_DIR}/ext/imgui_test_engine
    ${CMAKE_SOURCE_DIR}/inc
    ${SDL2_INCLUDE_DIR}
    ${PROJECT_BINARY_DIR}
  )
endforeach()

target_link_libraries(yaze_editor_system_panels PUBLIC
  yaze_app_core_lib
  yaze_gfx
  yaze_gui
  yaze_util
  yaze_common
  ImGui
)

if(TARGET yaze_proposal_registry)
  target_link_libraries(yaze_editor_system_panels PUBLIC yaze_proposal_registry)
endif()

target_link_libraries(yaze_editor_system_session PUBLIC
  yaze_editor_system_panels
  yaze_rom
  yaze_zelda3
  yaze_hack_oracle
  yaze_gui
  yaze_util
  yaze_common
  ImGui
)

target_link_libraries(yaze_editor_system_shortcuts PUBLIC
  yaze_gui
  yaze_util
  yaze_common
  ImGui
)

# In-app agent chat, collaboration, and configuration panels were removed.
# Review boards stay in YAZE_APP_EDITOR_SRC above.

# ============================================================================
# Yaze Editor Library
# This library contains all editor functionality:
# - Editor manager and coordination
# - Dungeon editor (room selector, object editor, renderer)
# - Overworld editor (map, tile16, entities)
# - Sprite editor
# - Music editor
# - Message editor
# - Assembly editor
# - Graphics / palette editors
# - System editors (settings, commands, extensions)
# - Testing infrastructure
# Dependencies: yaze_app_core_lib, yaze_gfx, yaze_gui, yaze_zelda3, ImGui
# ============================================================================

# Shared by the editor and the ROM-free Lab without the Overworld controller.
add_library(yaze_tile16_selector STATIC
  app/editor/overworld/ui/shared/overworld_live_layout.cc
  app/editor/overworld/tile16/tile16_slot_index.cc
  app/editor/overworld/ui/tiles/tile16_selector_toolbar.cc
)
target_link_libraries(yaze_tile16_selector PRIVATE yaze_gui yaze_util ImGui)
set_target_properties(yaze_tile16_selector PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(yaze_editor_widgets STATIC app/editor/dungeon/widgets/dungeon_room_nav_widget.cc)
target_link_libraries(yaze_editor_widgets PRIVATE yaze_zelda3 yaze_gui_core ImGui)
set_target_properties(yaze_editor_widgets PROPERTIES POSITION_INDEPENDENT_CODE ON)

# SpriteEditor owns the view by value. Link the object into final consumers so
# editing its presentation never rebuilds the editor archive. Direct objects
# also resolve calls back into the editor without a circular static library.
add_library(yaze_sprite_directory OBJECT
  app/editor/sprite/sprite_directory_view.cc
  app/editor/sprite/sprite_talk_npc_wizard.cc
)
target_link_libraries(yaze_sprite_directory PRIVATE yaze_app_core_lib yaze_zelda3 yaze_gui)
set_target_properties(yaze_sprite_directory PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The panel self-registers. Direct objects retain that registration on every
# linker and allow the view to use editor services without a circular archive.
add_library(yaze_overworld_tile16_view OBJECT
  app/editor/overworld/canvas/overworld_tile16_selector.cc
  app/editor/overworld/ui/tiles/tile16_selector_view.cc
)
target_link_libraries(yaze_overworld_tile16_view PRIVATE
  yaze_app_core_lib yaze_tile16_selector yaze_zelda3 yaze_gui)
set_target_properties(yaze_overworld_tile16_view PROPERTIES POSITION_INDEPENDENT_CODE ON)

# These views call DungeonEditorV2's edit commands. Final consumers receive
# their objects alongside the editor archive, so a view edit skips rearchiving.
add_library(yaze_dungeon_inspectors OBJECT
  app/editor/dungeon/inspectors/dungeon_entity_inspector.cc
  app/editor/dungeon/inspectors/minecart_ride_inspector.cc
  app/editor/dungeon/inspectors/dungeon_chest_editor.cc
  app/editor/dungeon/inspectors/dungeon_destination_editor.cc
  app/editor/dungeon/inspectors/dungeon_connection_editor.cc
  app/editor/dungeon/inspectors/dungeon_room_transfer_editor.cc
  app/editor/dungeon/inspectors/door_editor_content.cc
  app/editor/dungeon/workspace/dungeon_workbench_room_inspector.cc
  app/editor/dungeon/workspace/dungeon_workbench_inspector_helpers.cc
)
set_target_properties(yaze_dungeon_inspectors PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(yaze_editor STATIC ${YAZE_APP_EDITOR_SRC})

target_link_libraries(yaze_editor INTERFACE
  "$<TARGET_OBJECTS:yaze_sprite_directory>"
  "$<TARGET_OBJECTS:yaze_overworld_tile16_view>"
  "$<TARGET_OBJECTS:yaze_dungeon_inspectors>")
target_link_libraries(yaze_editor PUBLIC
  yaze_tile16_selector
  yaze_editor_widgets
  yaze_editor_system_panels
  yaze_editor_system_session
  yaze_editor_system_shortcuts
  yaze_app_core_lib
  yaze_cli_editor_shared
  yaze_rom
  yaze_gfx
  yaze_gui
  yaze_zelda3
  yaze_hack_oracle
  yaze_emulator  # Needed for emulator integration (APU, PPU, SNES)
  yaze_util
  yaze_common
  ImGui
)

target_precompile_headers(yaze_editor PRIVATE
  "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/src/yaze_pch.h>"
)
# No PCH on the yaze_dungeon_inspectors OBJECT library: CMake 4.x + Ninja leaks
# its cmake_pch.hxx.pch/.gch into $<TARGET_OBJECTS:...>, and the link step then
# fails (AppleClang without -std=c++23, wasm-ld, and GNU ld "file format not
# recognized" on the Ubuntu Release job).

target_include_directories(yaze_editor PUBLIC
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/ext
  ${CMAKE_SOURCE_DIR}/ext/imgui
  ${CMAKE_SOURCE_DIR}/ext/imgui_test_engine
  ${CMAKE_SOURCE_DIR}/inc
  ${SDL2_INCLUDE_DIR}
  ${PROJECT_BINARY_DIR}
)

# Link agent runtime and modern Agent Desk/Runner UI panels when enabled.
if(YAZE_BUILD_AGENT_UI AND NOT YAZE_MINIMAL_BUILD)
  if(TARGET yaze_agent)
    target_link_libraries(yaze_editor PUBLIC yaze_agent)
    if(NOT EMSCRIPTEN)
      target_sources(yaze_editor PRIVATE
        app/editor/agent/ui/window/agent_desk_panel.cc
        app/editor/agent/ui/window/agent_runner_panel.cc
      )
      target_compile_definitions(yaze_editor PUBLIC YAZE_HAS_AGENT_DESK_UI=1)
    endif()
    message(STATUS "✓ yaze_editor linked to yaze_agent (UI panels)")
  else()
    message(WARNING "Agent UI requested but yaze_agent target not found")
  endif()

  # MesenScreenshotPanel needs libpng for PNG decode.
  find_package(PNG QUIET)
  if(PNG_FOUND)
    target_link_libraries(yaze_editor PUBLIC PNG::PNG)
    target_compile_definitions(yaze_editor PUBLIC YAZE_WITH_LIBPNG)
    message(STATUS "✓ yaze_editor linked to PNG::PNG (screenshot panel)")
  else()
    message(STATUS "○ libpng not found — MesenScreenshotPanel PNG decode unavailable")
  endif()
endif()

# yaze_test_support linking is deferred to test.cmake to ensure proper ordering.

if(YAZE_ENABLE_JSON)
  if(TARGET nlohmann_json::nlohmann_json)
    target_link_libraries(yaze_editor_system_panels PUBLIC nlohmann_json::nlohmann_json)
    target_link_libraries(yaze_editor PUBLIC nlohmann_json::nlohmann_json)
  endif()

  target_compile_definitions(yaze_editor PUBLIC YAZE_WITH_JSON)
endif()

# Link test infrastructure when tests are enabled.
# The test infrastructure is integrated into the editor for test automation.
if(YAZE_BUILD_TESTS)
  if(TARGET ImGuiTestEngine)
    target_link_libraries(yaze_editor PUBLIC ImGuiTestEngine)
    message(STATUS "✓ yaze_editor linked to ImGuiTestEngine")
  endif()

  # yaze_editor should not force-load yaze_test_support to avoid a circular
  # dependency. The chain
  # yaze_editor -> force_load(yaze_test_support) -> yaze_editor causes SIGSEGV
  # during static initialization.
#
  # Test executables should link yaze_test_support directly, which provides all
  # needed symbols through its own dependencies, including yaze_editor via
  # regular linking.
endif()

#Conditionally link gRPC if enabled
if(YAZE_WITH_GRPC)
  target_link_libraries(yaze_editor PUBLIC yaze_grpc_support)
#Add protobuf generated headers directory
  target_include_directories(yaze_editor PUBLIC ${PROJECT_BINARY_DIR}/gens)
endif()

set_target_properties(yaze_editor PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

#Platform - specific compile definitions
if(UNIX AND NOT APPLE)
  target_compile_definitions(yaze_editor PRIVATE linux stricmp=strcasecmp)
elseif(YAZE_PLATFORM_MACOS)
  target_compile_definitions(yaze_editor PRIVATE MACOS)
elseif(YAZE_PLATFORM_IOS)
  target_compile_definitions(yaze_editor PRIVATE YAZE_IOS)
elseif(WIN32)
  target_compile_definitions(yaze_editor PRIVATE WINDOWS)
endif()

# Keep the same compile settings for shared editor headers in lean, AI,
# test, and platform builds. Copy direct properties after the optional
# dependencies above have been selected. Linked targets supply their own
# transitive usage requirements without linking the inspector back to its owner.
foreach(property IN ITEMS LINK_LIBRARIES INCLUDE_DIRECTORIES COMPILE_DEFINITIONS)
  get_target_property(editor_property yaze_editor ${property})
  if(editor_property)
    set_property(TARGET yaze_dungeon_inspectors PROPERTY ${property} "${editor_property}")
  endif()
endforeach()

message(STATUS "✓ yaze_editor library configured")
