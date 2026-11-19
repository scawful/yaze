#include "app/editor/overworld/entity/entity.h"

#include <cctype>
#include <string>
#include <vector>

#include "app/gui/core/popup_id.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::editor {
namespace {

struct ScopedImGuiContext {
  ScopedImGuiContext() {
    context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }

  ~ScopedImGuiContext() {
    if (context != nullptr) {
      ImGui::DestroyContext(context);
    }
  }

  ImGuiContext* context = nullptr;
};

}  // namespace

TEST(OverworldSpriteTableTest, UsesProjectLabelsForReassignedOracleSprites) {
  zelda3::ResourceLabelProvider labels;
  zelda3::ResourceLabelProvider::ProjectLabels project;
  // Oracle reassigned vanilla slot $22 (Hopping Bulb Plant) to Tingle.
  project["sprite"]["34"] = "Tingle";
  labels.SetProjectLabels(&project);

  const auto items = BuildSpriteTableItems(labels);

  ASSERT_EQ(items.size(), 256u);
  EXPECT_EQ(items[0x22].id, 0x22);
  EXPECT_EQ(items[0x22].name, "Tingle");
  EXPECT_NE(items[0x21].name, "Tingle");
}

TEST(OverworldSpriteTableTest, AcceptsHexPrefixedRegistryKeys) {
  zelda3::ResourceLabelProvider labels;
  zelda3::ResourceLabelProvider::ProjectLabels project;
  project["sprite"]["0x76"] = "Impa";
  labels.SetProjectLabels(&project);

  EXPECT_EQ(BuildSpriteTableItems(labels)[0x76].name, "Impa");
}

TEST(OverworldSpriteTableTest, VanillaFallbackHasNoIdPrefix) {
  zelda3::ResourceLabelProvider labels;

  const auto items = BuildSpriteTableItems(labels);

  ASSERT_EQ(items.size(), 256u);
  for (const auto& item : items) {
    EXPECT_FALSE(item.name.size() > 2 && item.name[2] == ' ' &&
                 std::isxdigit(static_cast<unsigned char>(item.name[0])))
        << "id " << item.id << " kept its id prefix: " << item.name;
  }
}

TEST(OverworldSpriteTableTest,
     ExitEditorPopupStateResetFromClearsTransientFields) {
  zelda3::OverworldExit exit;
  exit.door_type_1_ = 2;
  exit.door_type_2_ = 1;

  ExitEditorPopupState state;
  state.door_type = 99;
  state.fancy_door_type = 88;
  state.x_pos = 120;
  state.y_pos = 240;
  state.center_x = 12;
  state.center_y = 34;
  state.unk1 = 5;
  state.unk2 = 6;
  state.link_posture = 3;
  state.sprite_gfx = 7;
  state.bg_gfx = 8;
  state.palette = 9;
  state.spr_pal = 10;
  state.top = 11;
  state.bottom = 12;
  state.left = 13;
  state.right = 14;
  state.left_edge_of_map = 15;
  state.special_exit = true;
  state.show_properties = true;

  state.ResetFrom(exit);

  EXPECT_EQ(state.door_type, 2);
  EXPECT_EQ(state.fancy_door_type, 1);
  EXPECT_EQ(state.x_pos, 0);
  EXPECT_EQ(state.y_pos, 0);
  EXPECT_EQ(state.center_x, 0);
  EXPECT_EQ(state.center_y, 0);
  EXPECT_EQ(state.unk1, 0);
  EXPECT_EQ(state.unk2, 0);
  EXPECT_EQ(state.link_posture, 0);
  EXPECT_EQ(state.sprite_gfx, 0);
  EXPECT_EQ(state.bg_gfx, 0);
  EXPECT_EQ(state.palette, 0);
  EXPECT_EQ(state.spr_pal, 0);
  EXPECT_EQ(state.top, 0);
  EXPECT_EQ(state.bottom, 0);
  EXPECT_EQ(state.left, 0);
  EXPECT_EQ(state.right, 0);
  EXPECT_EQ(state.left_edge_of_map, 0);
  EXPECT_FALSE(state.special_exit);
  EXPECT_FALSE(state.show_properties);
}

TEST(OverworldSpriteTableTest,
     SpriteItemSortWithSortSpecsSortsByIdAndNameWithoutGlobalState) {
  std::vector<SpriteItem> items = {
      {3, "Octorok"},
      {1, "Zora"},
      {2, "Moblin"},
  };

  SpriteItem::SortWithSortSpecs(nullptr, items);
  EXPECT_EQ(items[0].id, 3);
  EXPECT_EQ(items[1].id, 1);
  EXPECT_EQ(items[2].id, 2);

  ImGuiTableColumnSortSpecs col_spec{};
  ImGuiTableSortSpecs specs{};
  specs.Specs = &col_spec;
  specs.SpecsCount = 1;

  col_spec.ColumnUserID = SpriteItemColumnID_ID;
  col_spec.SortDirection = ImGuiSortDirection_Ascending;
  SpriteItem::SortWithSortSpecs(&specs, items);
  EXPECT_EQ(items[0].id, 1);
  EXPECT_EQ(items[1].id, 2);
  EXPECT_EQ(items[2].id, 3);

  col_spec.SortDirection = ImGuiSortDirection_Descending;
  SpriteItem::SortWithSortSpecs(&specs, items);
  EXPECT_EQ(items[0].id, 3);
  EXPECT_EQ(items[1].id, 2);
  EXPECT_EQ(items[2].id, 1);

  col_spec.ColumnUserID = SpriteItemColumnID_Name;
  col_spec.SortDirection = ImGuiSortDirection_Ascending;
  SpriteItem::SortWithSortSpecs(&specs, items);
  EXPECT_EQ(items[0].name, "Moblin");
  EXPECT_EQ(items[1].name, "Octorok");
  EXPECT_EQ(items[2].name, "Zora");

  col_spec.SortDirection = ImGuiSortDirection_Descending;
  SpriteItem::SortWithSortSpecs(&specs, items);
  EXPECT_EQ(items[0].name, "Zora");
  EXPECT_EQ(items[1].name, "Octorok");
  EXPECT_EQ(items[2].name, "Moblin");
}

TEST(OverworldSpriteTableTest, DrawSpriteEditorPopupIsolatesPerInstanceState) {
  ScopedImGuiContext imgui;
  zelda3::Sprite sprite(0x22, 4, 8, 0, 0);
  SpriteEditorPopupState state_a;
  SpriteEditorPopupState state_b;

  const std::string popup_id =
      gui::MakePopupId(gui::EditorNames::kOverworld, "Sprite Editor");

  ImGui::NewFrame();
  if (ImGui::Begin("SpritePopupTestHost")) {
    ImGui::OpenPopup(popup_id.c_str());
    EXPECT_FALSE(DrawSpriteEditorPopup(sprite, &state_a));
    EXPECT_FALSE(DrawSpriteEditorPopup(sprite, nullptr));
  }
  ImGui::End();
  ImGui::EndFrame();

  EXPECT_EQ(state_a.selected_id, 0x22);
  EXPECT_EQ(state_a.table.items.size(), 256u);
  EXPECT_EQ(state_b.selected_id, 0);
  EXPECT_TRUE(state_b.table.items.empty());
}

}  // namespace yaze::editor
