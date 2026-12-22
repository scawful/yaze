set(
  YAZE_APP_ZELDA3_SRC
  zelda3/atlas/atlas_annotations.cc
  zelda3/atlas/atlas_defaults.cc
  zelda3/atlas/atlas_json.cc
  zelda3/atlas/dungeon_atlas.cc
  zelda3/atlas/dungeon_door_edges.cc
  zelda3/common.cc
  zelda3/cutscene/attract_scene.cc
  zelda3/cutscene/attract_scene_compile.cc
  zelda3/cutscene/attract_scene_edit.cc
  zelda3/cutscene/attract_scene_import.cc
  zelda3/cutscene/cutscene_shot.cc
  zelda3/dungeon/chest_edit.cc
  zelda3/dungeon/custom_collision.cc
  zelda3/dungeon/custom_object.cc
  zelda3/dungeon/custom_object_authoring.cc
  zelda3/dungeon/dungeon_layout_lints.cc
  zelda3/dungeon/dungeon_room_diagnostics.cc
  zelda3/dungeon/door_frame_document.cc
  zelda3/dungeon/door_stamp_audit.cc
  zelda3/dungeon/dungeon_tile_patterns.cc
  zelda3/dungeon/dungeon_wall_kit_gallery.cc
  zelda3/dungeon/dungeon_wall_kit_metadata.cc
  zelda3/dungeon/dungeon_wall_joint_inspector.cc
  zelda3/dungeon/dungeon_action_review.cc
  zelda3/dungeon/dungeon_wall_profile.cc
  zelda3/dungeon/wall_composer.cc
  zelda3/dungeon/room_pattern.cc
  zelda3/dungeon/stair_contact.cc
  zelda3/dungeon/graphics_kit_index.cc
  zelda3/dungeon/project_wall_kit_resolver.cc
  zelda3/dungeon/dimension_service.cc
  zelda3/dungeon/door_position.cc
  zelda3/dungeon/draw_routines/corner_routines.cc
  zelda3/dungeon/draw_routines/diagonal_routines.cc
  zelda3/dungeon/draw_routines/downwards_routines.cc
  zelda3/dungeon/draw_routines/draw_routine_registry.cc
  zelda3/dungeon/draw_routines/draw_routine_symbology.cc
  zelda3/dungeon/draw_routines/draw_routine_types.cc
  zelda3/dungeon/draw_routines/rightwards_routines.cc
  zelda3/dungeon/draw_routines/special_routines.cc
  zelda3/dungeon/dungeon_editor_system.cc
  zelda3/dungeon/dungeon_object_editor.cc
  zelda3/dungeon/dungeon_object_registry.cc
  zelda3/dungeon/split_room_edit.cc
  zelda3/dungeon/dungeon_stream_allocator.cc
  zelda3/dungeon/room_header_allocator.cc
  zelda3/dungeon/dungeon_validator.cc
  zelda3/dungeon/expanded_entity_catalog.cc
  zelda3/dungeon/expanded_pattern_document.cc
  zelda3/dungeon/geometry/object_geometry.cc
  zelda3/dungeon/object_dimensions.cc
  zelda3/dungeon/game_tilemap_comparison.cc
  zelda3/dungeon/room_default_entrance.cc
  zelda3/dungeon/object_draw_code.cc
  zelda3/dungeon/game_parity_gate.cc
  zelda3/dungeon/room_layer_registers.cc
  zelda3/dungeon/object_drawer.cc
  zelda3/dungeon/object_parser.cc
  zelda3/dungeon/object_templates.cc
  zelda3/dungeon/object_tile_editor.cc
  zelda3/dungeon/pit_damage_table.cc
  zelda3/dungeon/room_census.cc
  zelda3/dungeon/room_census_vanilla_fingerprints.cc
  zelda3/dungeon/chest_io.cc
  zelda3/dungeon/room.cc
  zelda3/dungeon/room_collision.cc
  zelda3/dungeon/room_layer_manager.cc
  zelda3/dungeon/room_layout.cc
  zelda3/dungeon/room_links.cc
  zelda3/dungeon/room_object.cc
  zelda3/dungeon/room_object_labels.cc
  zelda3/dungeon/dungeon_design_audit.cc
  zelda3/dungeon/dungeon_fun_metrics.cc
  zelda3/dungeon/dungeon_action_route.cc
  zelda3/dungeon/dungeon_key_order.cc
  zelda3/dungeon/dungeon_path_audit.cc
  zelda3/dungeon/minecart_audit.cc
  zelda3/dungeon/minecart_route_model.cc
  zelda3/dungeon/minecart_edit_ops.cc
  zelda3/dungeon/track_collision_generator.cc
  zelda3/dungeon/room_state_manifest.cc
  zelda3/dungeon/water_fill_zone.cc
  zelda3/formats/offsets.cc
  zelda3/game_data.cc
  zelda3/gfx_sheet_inventory.cc
  zelda3/gfx_sheet_consumers.cc
  zelda3/game_primitive_card.cc
  zelda3/graphics/project_graphics_asset_catalog.cc
  zelda3/graphics/resolved_graphics_context.cc
  zelda3/gfx_sheet_png.cc
  zelda3/gfx_sheet_storage.cc
  zelda3/graphics_sheet_store.cc
  zelda3/music/asm_exporter.cc
  zelda3/music/asm_importer.cc
  zelda3/music/music_bank.cc
  zelda3/music/spc_parser.cc
  zelda3/music/spc_serializer.cc
  zelda3/music/tracker.cc
  zelda3/overworld/diggable_tiles.cc
  zelda3/overworld/diggable_tiles_patch.cc
  zelda3/overworld/expanded_overworld_terrain_source.cc
  zelda3/overworld/oosv_overlay_table.cc
  zelda3/overworld/overworld_sprite_io.cc
  zelda3/overworld/overworld_terrain_io.cc
  zelda3/overworld/overworld_area_edit.cc
  zelda3/overworld/overworld_area_split.cc
  zelda3/overworld/overworld_geometry.cc
  zelda3/overworld/overworld_native_properties.cc
  zelda3/overworld/overworld_native_endpoints.cc
  zelda3/overworld/overworld_native_sprites.cc
  zelda3/overworld/overworld_native_placement.cc
  zelda3/overworld/overworld_layout.cc
  zelda3/overworld/overworld.cc
  zelda3/overworld/overworld_allocation.cc
  zelda3/overworld/overworld_collision_audit.cc
  zelda3/overworld/overworld_event_overlay.cc
  zelda3/overworld/overworld_grouping_preflight.cc
  zelda3/overworld/overworld_entrance.cc
  zelda3/overworld/overworld_exit.cc
  zelda3/overworld/fly_locations.cc
  zelda3/overworld/overworld_flight_path.cc
  zelda3/overworld/overworld_item.cc
  zelda3/overworld/overworld_map.cc
  zelda3/overworld/overworld_tile16_bank.cc
  zelda3/overworld/overworld_upgrade_system.cc
  zelda3/overworld/scratch_workspace.cc
  zelda3/overworld/tile16_inventory.cc
  zelda3/overworld/tile16_metadata.cc
  zelda3/overworld/tile16_renderer.cc
  zelda3/overworld/tile16_stamp.cc
  zelda3/overworld/tile16_reuse_analyzer.cc
  zelda3/overworld/tile16_usage_index.cc
  zelda3/overworld/tile_abstraction_catalog.cc
  zelda3/overworld/tile_connection_graph.cc
  zelda3/palette_constants.cc
  zelda3/resource_labels.cc
  zelda3/screen/dungeon_map.cc
  zelda3/screen/dungeon_map_labels.cc
  zelda3/screen/inventory.cc
  zelda3/screen/menu_tilemap.cc
  zelda3/screen/menu_tilemap_sources.cc
  zelda3/screen/overworld_map_screen.cc
  zelda3/screen/title_screen.cc
  zelda3/sprite/sprite.cc
  zelda3/sprite/sprite_sheet_slots.cc
  zelda3/sprite/sprite_frame_ownership.cc
  zelda3/sprite/sprite_preview_export.cc
  zelda3/sprite/sprite_preview_layouts.cc
  zelda3/sprite/sprite_builder.cc
  zelda3/sprite/sprite_catalog.cc
  zelda3/sprite/sprite_capabilities.cc
  zelda3/sprite/sprite_directory.cc
  zelda3/sprite/sprite_oam_reslicer.cc
  zelda3/sprite/sprite_oam_tables.cc
  zelda3/sprite/sprite_requirements.cc
  zelda3/sprite/sprite_rom_properties.cc
  zelda3/sprite/sprite_state_graph.cc
  zelda3/zelda3_labels.cc
  zelda3/zelda3_version.cc
  zelda3/overworld/overworld_door_catalog.cc
  zelda3/playtest/gameplay_recording.cc
  zelda3/playtest/gameplay_regression.cc
  zelda3/playtest/playtest_report.cc
  # Draw routine modules (Phase 2 modularization)
)

# ==============================================================================
# Yaze Zelda3 Library
# ==============================================================================
# This library contains all Zelda3-specific game logic:
# - Overworld system (maps, tiles, sprites)
# - Dungeon system (rooms, objects, sprites)
# - Screen modules (title, inventory, dungeon map)
# - Sprite management
# - Music/tracker system
#
# Dependencies: yaze_gfx, yaze_util
# ==============================================================================

add_library(yaze_zelda3 STATIC ${YAZE_APP_ZELDA3_SRC})

target_precompile_headers(yaze_zelda3 PRIVATE
  "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/src/yaze_pch.h>"
)

target_include_directories(yaze_zelda3 PUBLIC
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/inc
  ${PROJECT_BINARY_DIR}
)

target_link_libraries(yaze_zelda3 PUBLIC
  yaze_rom
  yaze_gfx
  yaze_util
  yaze_common
  yaze_hack_oracle_base
  ${ABSL_TARGETS}
  nlohmann_json::nlohmann_json
)

set_target_properties(yaze_zelda3 PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

# Platform-specific compile definitions
if(UNIX AND NOT APPLE)
  target_compile_definitions(yaze_zelda3 PRIVATE linux stricmp=strcasecmp)
elseif(YAZE_PLATFORM_MACOS)
  target_compile_definitions(yaze_zelda3 PRIVATE MACOS)
elseif(YAZE_PLATFORM_IOS)
  target_compile_definitions(yaze_zelda3 PRIVATE YAZE_IOS)
elseif(WIN32)
  target_compile_definitions(yaze_zelda3 PRIVATE WINDOWS)
endif()

message(STATUS "✓ yaze_zelda3 library configured")
