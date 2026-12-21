#ifndef YAZE_TEST_UNIT_ROM_EXPANDED_OVERWORLD_LAYOUT_DESCRIPTOR_TEST_SUPPORT_H_
#define YAZE_TEST_UNIT_ROM_EXPANDED_OVERWORLD_LAYOUT_DESCRIPTOR_TEST_SUPPORT_H_

#include <gtest/gtest.h>

#include "absl/strings/str_format.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "absl/cleanup/cleanup.h"
#include "app/editor/editor_manager.h"
#include "app/editor/overworld/canvas/overworld_context_target.h"
#include "app/editor/overworld/entity/entity_operations.h"
#include "app/editor/overworld/maps/map_properties.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/overworld_undo_actions.h"
#include "app/editor/system/session/collision_source_pairing.h"
#include "app/editor/system/session/rom_file_manager.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/automation/widget_id_registry.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "cli/handlers/rom/rom_commands.h"
#include "cli/handlers/tools/overworld_validate_commands.h"
#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "core/rom_settings.h"
#include "core/source_artifact_publisher.h"
#include "editor_test_support.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "fixtures/expanded_overworld/synthetic_fixture_data.h"
#include "framework/headless_editor_test.h"
#include "framework/rom_save_fault.h"
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz/miniz.h"
#undef MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/native_overworld_authoring_metadata.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "rom/transaction.h"
#include "rom/write_fence.h"
#include "unique_temp_path.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/expanded_overworld_terrain_source.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_geometry.h"
#include "zelda3/overworld/overworld_sprite_io.h"
#include "zelda3/overworld/overworld_terrain_io.h"

namespace yaze::editor {
class NativePropertySaveTestPeer {
 public:
  static OverworldInteractionCoordinator* ItemInput(OverworldEditor& editor) {
    return editor.interaction_coordinator_.get();
  }
  static absl::Status Apply(OverworldEditor& editor,
                            const OverworldPropertyEdit& edit) {
    return editor.map_properties_system_->ApplyPropertyEdit(edit);
  }
  static absl::Status CheckSupported(OverworldEditor& editor,
                                     const OverworldPropertyEdit& edit) {
    return editor.map_properties_system_->CheckPropertyEditSupported(edit);
  }
  static LyraTerrainCanvas& Canvas(OverworldEditor& editor) {
    return editor.lyra_canvas_;
  }
  static UndoManager& History(OverworldEditor& editor) {
    return editor.undo_manager_;
  }
  static void DrawQuickProperties(OverworldEditor& editor, int map_id,
                                  bool compact) {
    editor.sidebar_->DrawQuickProperties(map_id, editor.map_pinned(),
                                         editor.TerrainProject(), compact);
  }
  static core::LyraMapProperties& Draft(OverworldEditor& editor,
                                        int map_index) {
    return editor.lyra_canvas_.PropertyDraftFor(map_index, &editor.overworld());
  }
  static absl::StatusOr<core::LyraMapProperties> CopyNativeGraphics(
      OverworldEditor& editor, int source_map,
      core::LyraMapProperties candidate) {
    return editor.lyra_canvas_.CopyNativeGraphicsSettings(
        editor.overworld(), source_map, std::move(candidate));
  }
  static absl::Status ApplyDraft(OverworldEditor& editor, int map_index) {
    return editor.lyra_canvas_.ApplyPropertyDraft(map_index, editor.overworld(),
                                                  editor.undo_manager_);
  }
  static void RevertDraft(OverworldEditor& editor, int map_index) {
    editor.lyra_canvas_.RevertPropertyDraft(map_index, &editor.overworld());
  }
  static void InstallSidecar(
      OverworldEditor& editor,
      std::shared_ptr<core::LyraTerrainDocument> document) {
    editor.lyra_canvas_.document_ = std::move(document);
  }
};
}  // namespace yaze::editor

namespace yaze::expanded_overworld_layout_test_support {

using test::native_overworld::FixtureDir;
using test::native_overworld::NativeDirectoryFixture;
using test::native_overworld::Put32;
using test::native_overworld::ReadBytes;
using test::native_overworld::Reseal;
using test::native_overworld::ResolvePreviewFixturePath;
using test::native_overworld::WriteBytes;

// Compare the editable logical model, independently of the serializer's packed
// Tile32 dictionaries and terrain allocation. A page-local definition must never
// silently replace a global definition or alter a different page's grid.
struct NativeModelSnapshot {
  std::vector<std::array<uint16_t, 1024>> maps;
  std::vector<gfx::Tile16> global_definitions;
};

inline NativeModelSnapshot CaptureNativeModel(zelda3::Overworld& world) {
  NativeModelSnapshot result;
  result.global_definitions = world.tiles16();
  result.maps.resize(world.materialized_map_count());
  for (size_t map = 0; map < result.maps.size(); ++map) {
    const auto& tiles = world.GetMapTiles(map / 64);
    for (int y = 0; y < 32; ++y)
      for (int x = 0; x < 32; ++x)
        result.maps[map][y * 32 + x] =
            tiles[(map % 8) * 32 + x][((map % 64) / 8) * 32 + y];
  }
  return result;
}

inline void ExpectNativeModelPreserved(const NativeModelSnapshot& expected,
                                       zelda3::Overworld& world) {
  const auto actual = CaptureNativeModel(world);
  EXPECT_EQ(actual.global_definitions, expected.global_definitions);
  ASSERT_EQ(actual.maps.size(), expected.maps.size());
  for (size_t map = 0; map < expected.maps.size(); ++map) {
    SCOPED_TRACE(absl::StrFormat("map $%02X", map));
    EXPECT_EQ(actual.maps[map], expected.maps[map]);
  }
}

inline std::array<uint16_t, 256> DecodePilotLiterals(
    const std::vector<uint8_t>& bytes) {
  std::array<uint16_t, 256> tiles{};
  // Independent byte-level oracle for this writer's literal-only encoding.
  // Do not call the production descriptor decoder for persisted terrain proof.
  for (size_t pc : {size_t{0x132000}, size_t{0x132200}}) {
    EXPECT_EQ(bytes[pc], 0xE0);
    EXPECT_EQ(bytes[pc + 1], 0xFF);
    EXPECT_EQ(bytes[pc + 258], 0xFF);
  }
  for (size_t i = 0; i < tiles.size(); ++i) {
    tiles[i] = (bytes[0x132002 + i] << 8) | bytes[0x132202 + i];
  }
  return tiles;
}

inline bool PilotWriteOwns(size_t pc) {
  return (pc >= 0x132000 && pc < 0x132103) ||
         (pc >= 0x132200 && pc < 0x132303) ||
         (pc >= 0x14701C && pc < 0x147020) ||
         (pc >= 0x14724C && pc < 0x147250) || (pc >= 0x14725C && pc < 0x147260);
}

class NativeSpecialOverworldEditorTest : public test::HeadlessEditorTest {};

}  // namespace yaze::expanded_overworld_layout_test_support

#endif  // YAZE_TEST_UNIT_ROM_EXPANDED_OVERWORLD_LAYOUT_DESCRIPTOR_TEST_SUPPORT_H_
