#include "app/editor/dungeon/ui/window/sprite_editor_panel.h"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/dungeon/inspectors/dungeon_entity_inspector.h"
#include "app/editor/dungeon/inspectors/dungeon_sprite_variant_picker.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/automation/widget_id_registry.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::editor {
namespace {

class SpriteEditorPanelTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280, 720);
    io.DeltaTime = 1.0f / 60.0f;
    io.ConfigInputTrickleEventQueue = false;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.AddMousePosEvent(-1000, -1000);

    rooms_[0].SetLoaded(true);
    viewer_.RefreshRomBackedState(nullptr, nullptr, &rooms_, 0);
    viewer_.SetProject(&project_);
  }

  void TearDown() override {
    gui::WidgetIdRegistry::Instance().Clear();
    viewer_.SetGameData(nullptr);
    viewer_.SetProject(nullptr);
    ImGui::DestroyContext();
  }

  void DrawWorkbenchFrame(float width = 300.0f) {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width, 620), ImGuiCond_Always);
    ImGui::Begin("SpritePanelHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    ImGui::LogToBuffer();
    ImGui::GetCurrentContext()->LogDepthToExpand = 0;
    panel_.DrawInWorkbench();
    text_ = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::End();
    ImGui::Render();
  }

  std::optional<gui::WidgetIdRegistry::WidgetInfo> Find(
      const char* name) const {
    const auto normalized = gui::WidgetIdRegistry::NormalizeLabel(name);
    for (const auto& [path, widget] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (widget.label == normalized) {
        return widget;
      }
    }
    return std::nullopt;
  }

  void Click(const char* name) {
    DrawWorkbenchFrame();
    const auto widget = Find(name);
    ASSERT_TRUE(widget.has_value()) << name;
    ASSERT_TRUE(widget->visible) << name;
    ASSERT_TRUE(widget->enabled) << name;
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent((widget->bounds.min_x + widget->bounds.max_x) / 2.0f,
                        (widget->bounds.min_y + widget->bounds.max_y) / 2.0f);
    DrawWorkbenchFrame();
    io.AddMouseButtonEvent(0, true);
    DrawWorkbenchFrame();
    io.AddMouseButtonEvent(0, false);
    DrawWorkbenchFrame();
  }

  int room_id_ = 0;
  DungeonRoomStore rooms_;
  DungeonCanvasViewer viewer_;
  project::YazeProject project_;
  SpriteEditorPanel panel_{&room_id_, &rooms_, &viewer_};
  std::string text_;
};

TEST_F(SpriteEditorPanelTest,
       CustomSpriteDiscoverabilityFiltersAndMatchesCatalogMetadata) {
  namespace fs = std::filesystem;
  const auto root =
      fs::temp_directory_path() /
      ("yaze_sprite_panel_catalog_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directories(root / "Data"));
  absl::Cleanup cleanup = [&] {
    std::error_code ec;
    fs::remove_all(root, ec);
  };

  {
    std::ofstream out(root / "Data/sprite_catalog.json");
    out << R"({
      "format": "oracle_sprite_catalog_v1",
      "sprites": {
        "$73": {
          "id_dec": 115,
          "yaze_label": "Maku Sprout",
          "group": "NPCs",
          "asm_names": ["Sprite_MakuSprout"],
          "variants": [
            {
              "subtype": 1,
              "display_label": "Sprout Idle",
              "subtype_const": "!Sub_Maku_Idle"
            }
          ]
        },
        "$E5": {
          "id_dec": 229,
          "yaze_label": "Time Portal",
          "group": "Puzzle",
          "asm_names": ["Sprite_TimePortal"]
        }
      }
    })";
  }

  project_.filepath = (root / "oracle.yaze").string();
  project_.code_folder = root.string();
  project_.resource_labels["sprite"]["1"] = "Oracle Guard";

  const auto maku = panel_.ResolveSpriteInfo(0x73, &rooms_[0]);
  EXPECT_TRUE(maku.is_custom);
  EXPECT_EQ(maku.display_name, "Maku Sprout");
  EXPECT_EQ(maku.group, "NPCs");
  EXPECT_EQ(maku.variant_count, 1);

  const auto guard = panel_.ResolveSpriteInfo(0x01, &rooms_[0]);
  EXPECT_TRUE(guard.is_custom);
  EXPECT_EQ(guard.display_name, "Oracle Guard");

  const auto vanilla = panel_.ResolveSpriteInfo(0x02, &rooms_[0]);
  EXPECT_FALSE(vanilla.is_custom);

  // "Custom / Project" category isolates project sprites from vanilla slots.
  panel_.SetCategoryFilterForTesting(SpriteEditorPanel::kCategoryProjectCustom);
  DrawWorkbenchFrame();
  EXPECT_TRUE(Find("place_sprite_01").has_value());
  EXPECT_TRUE(Find("place_sprite_73").has_value());
  EXPECT_TRUE(Find("place_sprite_E5").has_value());
  EXPECT_FALSE(Find("place_sprite_02").has_value());

  // Search matches catalog group, ASM symbol, and subtype variant labels.
  panel_.SetSearchFilterForTesting("Puzzle");
  DrawWorkbenchFrame();
  EXPECT_TRUE(Find("place_sprite_E5").has_value());
  EXPECT_FALSE(Find("place_sprite_73").has_value());

  panel_.SetSearchFilterForTesting("Sprite_MakuSprout");
  DrawWorkbenchFrame();
  EXPECT_TRUE(Find("place_sprite_73").has_value());
  EXPECT_FALSE(Find("place_sprite_E5").has_value());

  panel_.SetSearchFilterForTesting("Sprout Idle");
  DrawWorkbenchFrame();
  EXPECT_TRUE(Find("place_sprite_73").has_value());
}

TEST_F(SpriteEditorPanelTest,
       ExternalProjectPreviewReportsMissingAssetAndRendersWhenPresent) {
  namespace fs = std::filesystem;
  const auto root =
      fs::temp_directory_path() /
      ("yaze_sprite_panel_asset_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directories(root / "assets_missing"));
  ASSERT_TRUE(fs::create_directories(root / "assets_present/Bosses"));
  absl::Cleanup cleanup = [&] {
    std::error_code ec;
    fs::remove_all(root, ec);
  };

  ASSERT_TRUE(
      project_.hack_manifest
          .LoadFromString(
              R"({"manifest_version":2,"hack_name":"Oracle of Secrets"})")
          .ok());
  project_.filepath = (root / "oracle.yaze").string();
  project_.assets_folder = (root / "assets_missing").string();

  zelda3::GameData data;
  data.palette_groups.global_sprites.AddPalette(gfx::SnesPalette(
      std::vector<gfx::SnesColor>(60, gfx::SnesColor(220, 48, 32))));
  viewer_.SetGameData(&data);

  const auto manhandla = panel_.ResolveSpriteInfo(0x88, &rooms_[0]);
  EXPECT_TRUE(manhandla.is_custom);
  EXPECT_TRUE(manhandla.has_preview_override);
  EXPECT_EQ(manhandla.display_name, "Manhandla (static head)");

  panel_.SetSearchFilterForTesting("Manhandla");
  DrawWorkbenchFrame();
  const auto item = Find("place_sprite_88");
  ASSERT_TRUE(item.has_value());

  auto& io = ImGui::GetIO();
  io.AddMousePosEvent((item->bounds.min_x + item->bounds.max_x) / 2.0f,
                      (item->bounds.min_y + item->bounds.max_y) / 2.0f);
  io.AddKeyEvent(ImGuiMod_Alt, true);
  DrawWorkbenchFrame();
  DrawWorkbenchFrame();
  EXPECT_NE(text_.find("Bosses/manhandla.bin"), std::string::npos);

  // Supplying the exact 0x2000-byte OBJ page and updating assets_folder
  // invalidates the preview cache and renders real preview pixels.
  std::vector<uint8_t> obj_page(0x2000, 0xFF);
  {
    std::ofstream out(root / "assets_present/Bosses/manhandla.bin",
                      std::ios::binary);
    out.write(reinterpret_cast<const char*>(obj_page.data()),
              static_cast<std::streamsize>(obj_page.size()));
  }
  project_.assets_folder = (root / "assets_present").string();
  DrawWorkbenchFrame();
  DrawWorkbenchFrame();
  EXPECT_EQ(text_.find("Requires external graphics"), std::string::npos);
  EXPECT_NE(text_.find("Asset Bosses/manhandla.bin"), std::string::npos);
  io.AddKeyEvent(ImGuiMod_Alt, false);
}

TEST_F(SpriteEditorPanelTest,
       EditExistingCancelsPlacementAndReplacesSelectedSpriteType) {
  auto& sprites = rooms_[0].GetSprites();
  sprites.emplace_back(0x01, 2, 3, 2, 0);
  sprites.back().set_key_drop(1);
  sprites.emplace_back(0x08, 7, 8, 0, 1);
  rooms_[0].ClearSaveDirtyState();

  int inspector_opens = 0;
  panel_.SetOpenSelectionInspectorCallback([&] { ++inspector_opens; });
  int mutations = 0;
  auto& interaction = viewer_.object_interaction();
  interaction.SetMutationCallback([&] { ++mutations; });

  ASSERT_TRUE(panel_.StartPlacingSprite(0x39));
  ASSERT_TRUE(interaction.IsSpritePlacementActive());

  // Selecting an existing sprite cancels placement and opens the inspector.
  ASSERT_TRUE(panel_.SelectRoomSpriteForEditing(0, /*open_inspector=*/true));
  EXPECT_FALSE(interaction.IsSpritePlacementActive());
  EXPECT_EQ(inspector_opens, 1);
  const auto& selected = interaction.entity_coordinator().GetSelectedEntities();
  ASSERT_EQ(selected.size(), 1u);
  EXPECT_EQ(selected.front().type, EntityType::Sprite);
  EXPECT_EQ(selected.front().index, 0u);

  // Replacing the selected sprite's type preserves its position and metadata.
  ASSERT_TRUE(panel_.ReplaceSelectedSpriteType(0x73));
  EXPECT_EQ(rooms_[0].GetSprites()[0].id(), 0x73);
  EXPECT_EQ(rooms_[0].GetSprites()[0].x(), 2);
  EXPECT_EQ(rooms_[0].GetSprites()[0].y(), 3);
  EXPECT_EQ(rooms_[0].GetSprites()[0].subtype(), 2);
  EXPECT_EQ(rooms_[0].GetSprites()[0].layer(), 0);
  EXPECT_EQ(rooms_[0].GetSprites()[0].key_drop(), 1);
  EXPECT_EQ(rooms_[0].GetSprites()[1].id(), 0x08);
  EXPECT_TRUE(rooms_[0].sprites_dirty());
  EXPECT_EQ(mutations, 1);

  // Read-only rooms reject edits.
  viewer_.SetHeaderReadOnly(true);
  EXPECT_FALSE(panel_.ReplaceSelectedSpriteType(0x44));
  EXPECT_EQ(rooms_[0].GetSprites()[0].id(), 0x73);
  viewer_.SetHeaderReadOnly(false);

  // Storage preflight rejections preserve existing room data.
  interaction.entity_coordinator().sprite_handler().SetSpriteMutationPreflight(
      [](int, const std::vector<zelda3::Sprite>&) {
        return absl::FailedPreconditionError("preflight rejected");
      });
  EXPECT_FALSE(panel_.ReplaceSelectedSpriteType(0x44));
  EXPECT_EQ(rooms_[0].GetSprites()[0].id(), 0x73);
}

TEST_F(SpriteEditorPanelTest,
       PlacementWorkflowShowsCustomLabelCapacityWarningAndRespectsReadOnly) {
  project_.resource_labels["sprite"]["57"] = "Zora Baby";

  viewer_.SetHeaderReadOnly(true);
  EXPECT_FALSE(panel_.StartPlacingSprite(0x39));
  EXPECT_FALSE(viewer_.object_interaction().IsSpritePlacementActive());
  viewer_.SetHeaderReadOnly(false);

  ASSERT_TRUE(panel_.StartPlacingSprite(0x39));
  ASSERT_TRUE(viewer_.object_interaction().IsSpritePlacementActive());
  EXPECT_EQ(viewer_.object_interaction()
                .entity_coordinator()
                .sprite_handler()
                .GetSpriteId(),
            0x39);

  DrawWorkbenchFrame(360.0f);
  EXPECT_NE(text_.find("Zora Baby"), std::string::npos);
  EXPECT_NE(text_.find("(Custom)"), std::string::npos);
  ASSERT_TRUE(Find("finish_sprite_placement").has_value());

  // Reaching 16 sprites surfaces the vanilla room sprite limit warning.
  for (int i = 0; i < 16; ++i) {
    rooms_[0].GetSprites().emplace_back(0x08, static_cast<uint8_t>(i % 16), 2,
                                        0, 0);
  }
  DrawWorkbenchFrame(360.0f);
  EXPECT_NE(text_.find("16/16 vanilla sprites"), std::string::npos);

  Click("finish_sprite_placement");
  EXPECT_FALSE(viewer_.object_interaction().IsSpritePlacementActive());
}

TEST_F(SpriteEditorPanelTest,
       PlacementControlsUseBrushSpriteIdWithoutClobberingBrowserSelection) {
  namespace fs = std::filesystem;
  const auto root =
      fs::temp_directory_path() /
      ("yaze_sprite_panel_brush_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directories(root / "Data"));
  absl::Cleanup cleanup = [&] {
    std::error_code ec;
    fs::remove_all(root, ec);
  };
  {
    std::ofstream out(root / "Data/sprite_catalog.json");
    out << R"({
      "format": "oracle_sprite_catalog_v1",
      "sprites": {
        "$73": {
          "id_dec": 115,
          "yaze_label": "Brush NPC",
          "variants": [
            {"subtype": 0, "display_label": "Alpha", "room_scope": "Any"},
            {"subtype": 2, "display_label": "Beta", "room_scope": "Room $0104"}
          ]
        },
        "$02": {
          "id_dec": 2,
          "yaze_label": "Library Sprite",
          "variants": [
            {"subtype": 0, "display_label": "LibA"},
            {"subtype": 1, "display_label": "LibB"}
          ]
        }
      }
    })";
  }
  project_.filepath = (root / "oracle.yaze").string();
  project_.code_folder = root.string();

  ASSERT_TRUE(panel_.StartPlacingSprite(0x02));
  viewer_.object_interaction().SetSpritePlacementMode(true, 0x73, 2, 1);
  DrawWorkbenchFrame(360.0f);

  EXPECT_NE(text_.find("Placing 73 Brush NPC"), std::string::npos);
  EXPECT_NE(text_.find("Beta"), std::string::npos);
  EXPECT_NE(text_.find("outside room $000"), std::string::npos);
  EXPECT_EQ(viewer_.object_interaction()
                .entity_coordinator()
                .sprite_handler()
                .GetSpriteId(),
            0x73);
  EXPECT_EQ(viewer_.object_interaction()
                .entity_coordinator()
                .sprite_handler()
                .GetPlacementSubtype(),
            2);
  EXPECT_EQ(viewer_.object_interaction()
                .entity_coordinator()
                .sprite_handler()
                .GetPlacementLayer(),
            1);
}

TEST_F(SpriteEditorPanelTest,
       SpriteDirectoryParseErrorSurfacesAndClearsOnRebind) {
  namespace fs = std::filesystem;
  const auto root =
      fs::temp_directory_path() /
      ("yaze_sprite_panel_err_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directories(root / "Data"));
  absl::Cleanup cleanup = [&] {
    std::error_code ec;
    fs::remove_all(root, ec);
  };
  {
    std::ofstream out(root / "Data/sprite_catalog.json");
    out << "{ not valid json";
  }
  project_.filepath = (root / "oracle.yaze").string();
  project_.code_folder = root.string();
  viewer_.InvalidateExternalSpriteResources();

  DrawWorkbenchFrame(360.0f);
  EXPECT_FALSE(viewer_.sprite_directory_problem().empty());
  EXPECT_NE(text_.find(viewer_.sprite_directory_problem()), std::string::npos);

  project_.code_folder.clear();
  EXPECT_EQ(viewer_.ProjectSpriteEntry(0x73), nullptr);
  EXPECT_TRUE(viewer_.sprite_directory_problem().empty());
}

TEST_F(SpriteEditorPanelTest, VariantPickerRoomScopeMatchingAndWarning) {
  EXPECT_EQ(RoomScopeMatchesDungeonRoom("", 0x03A), true);
  EXPECT_EQ(RoomScopeMatchesDungeonRoom("Any", 0x03A), true);
  EXPECT_EQ(RoomScopeMatchesDungeonRoom("Default", 0x03A), true);
  EXPECT_EQ(RoomScopeMatchesDungeonRoom("Indoors", 0x03A), true);
  EXPECT_EQ(RoomScopeMatchesDungeonRoom("Any / Room $119", 0x03A), true);
  EXPECT_EQ(RoomScopeMatchesDungeonRoom("Room $0104", 0x104), true);
  EXPECT_EQ(RoomScopeMatchesDungeonRoom("Room $0104", 0x03A), false);
  EXPECT_EQ(RoomScopeMatchesDungeonRoom("Rooms $008/$02C/$114-$116/$72", 0x115),
            true);
  EXPECT_EQ(RoomScopeMatchesDungeonRoom("Rooms $008/$02C/$114-$116/$72", 0x117),
            false);
  EXPECT_EQ(
      RoomScopeMatchesDungeonRoom(
          "Sky OW $84-$87/$8C-$8F / Rooms $00F7/$0065/$0129-$012D", 0x12A),
      true);
  EXPECT_EQ(
      RoomScopeMatchesDungeonRoom(
          "Sky OW $84-$87/$8C-$8F / Rooms $00F7/$0065/$0129-$012D", 0x084),
      false);
  EXPECT_EQ(RoomScopeMatchesDungeonRoom("OW $23", 0x03A), false);
  EXPECT_EQ(RoomScopeMatchesDungeonRoom("Overworld", 0x03A), false);
  EXPECT_EQ(RoomScopeMatchesDungeonRoom("Runtime (SprMiscA=$F1)", 0x03A),
            std::nullopt);
}

TEST_F(SpriteEditorPanelTest, InspectorPlaceAnotherGuardsMissingRoom) {
  // Missing/unloaded rooms must never dereference a null or unloaded slot.
  viewer_.RefreshRomBackedState(nullptr, nullptr, nullptr, 0);
  DrawWorkbenchFrame(360.0f);
  EXPECT_FALSE(viewer_.HasRooms());
  // Also ensure DrawDungeonEntityInspector compiles & handles missing rooms.
  ImGui::NewFrame();
  ImGui::Begin("InspectorHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
  DrawDungeonEntityInspector(viewer_);
  ImGui::End();
  ImGui::Render();
  EXPECT_FALSE(viewer_.object_interaction().IsSpritePlacementActive());
}

}  // namespace
}  // namespace yaze::editor
