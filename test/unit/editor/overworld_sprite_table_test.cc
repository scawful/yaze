#include "app/editor/overworld/entity/entity.h"

#include <cctype>
#include <functional>
#include <optional>
#include <string>
#include <utility>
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

namespace {

SpritePickerModel MakeModel() {
  SpritePickerModel model;
  model.valid = true;
  model.map_id = 0x40;
  model.phase = 1;
  model.assessments.resize(256);
  for (int id = 0; id < 256; ++id) {
    model.assessments[id].cls = SpritePlacementClass::kUnknown;
    ++model.unknown_count;
  }
  auto set = [&](int id, SpritePlacementClass cls, const char* reason) {
    --model.unknown_count;
    model.assessments[id].cls = cls;
    model.assessments[id].reason = reason;
    if (cls == SpritePlacementClass::kPlaceable) {
      ++model.placeable_count;
    } else if (cls == SpritePlacementClass::kIncompatible) {
      ++model.incompatible_count;
    } else {
      ++model.unknown_count;
    }
  };
  set(0x10, SpritePlacementClass::kPlaceable, "");
  set(0x11, SpritePlacementClass::kIncompatible, "needs slot 0");
  model.here.push_back({0x11, 2, 32, 48});
  return model;
}

}  // namespace

TEST(OverworldSpritePickerTest, ViewsPartitionTheCatalogWithoutOverlap) {
  const auto model = MakeModel();

  EXPECT_TRUE(
      SpritePickerViewIncludes(model, SpritePickerView::kPlaceable, 0x10));
  EXPECT_FALSE(
      SpritePickerViewIncludes(model, SpritePickerView::kPlaceable, 0x11));
  EXPECT_TRUE(
      SpritePickerViewIncludes(model, SpritePickerView::kIncompatible, 0x11));
  EXPECT_TRUE(
      SpritePickerViewIncludes(model, SpritePickerView::kUnknown, 0x01));
  EXPECT_FALSE(
      SpritePickerViewIncludes(model, SpritePickerView::kUnknown, 0x10));
  // "Here" is independent of compatibility: an incompatible sprite already on
  // the map is still listed there.
  EXPECT_TRUE(SpritePickerViewIncludes(model, SpritePickerView::kHere, 0x11));
  EXPECT_FALSE(SpritePickerViewIncludes(model, SpritePickerView::kHere, 0x10));
  EXPECT_TRUE(SpritePickerViewIncludes(model, SpritePickerView::kAll, 0xFF));
  EXPECT_FALSE(
      SpritePickerViewIncludes(model, SpritePickerView::kPlaceable, 300));

  int total = 0;
  for (int id = 0; id < 256; ++id) {
    int hits = 0;
    for (auto view :
         {SpritePickerView::kPlaceable, SpritePickerView::kIncompatible,
          SpritePickerView::kUnknown}) {
      hits += SpritePickerViewIncludes(model, view, id) ? 1 : 0;
    }
    EXPECT_EQ(hits, 1) << "id " << id;
    total += hits;
  }
  EXPECT_EQ(total, 256);
  EXPECT_STREQ(SpritePickerViewLabel(SpritePickerView::kHere), "Here");
}

TEST(OverworldSpritePickerTest, ClassifiesEvaluationStatuses) {
  using zelda3::SpriteLoadEvaluation;
  using zelda3::SpriteLoadStatus;
  auto eval = [](SpriteLoadStatus status) {
    SpriteLoadEvaluation e;
    e.status = status;
    return std::optional<SpriteLoadEvaluation>(e);
  };
  EXPECT_EQ(ClassifySpritePlacement(std::nullopt),
            SpritePlacementClass::kUnknown);
  EXPECT_EQ(ClassifySpritePlacement(eval(SpriteLoadStatus::kUnmapped)),
            SpritePlacementClass::kUnknown);
  EXPECT_EQ(ClassifySpritePlacement(eval(SpriteLoadStatus::kMissingSheet)),
            SpritePlacementClass::kIncompatible);
  for (auto ok :
       {SpriteLoadStatus::kSatisfied, SpriteLoadStatus::kExemptPage0,
        SpriteLoadStatus::kExemptDynamic, SpriteLoadStatus::kExemptOverride}) {
    EXPECT_EQ(ClassifySpritePlacement(eval(ok)),
              SpritePlacementClass::kPlaceable);
  }

  SpriteLoadEvaluation missing;
  missing.status = SpriteLoadStatus::kMissingSheet;
  missing.resolved_name = "Octorok";
  missing.expected_primary = zelda3::SpriteSlotRequirement{2, {0xC5, 0xC6}};
  missing.actual_primary_sheet = 0x1C;
  const auto assessed = AssessSpritePlacement(missing, 0x08, 0x40);
  EXPECT_EQ(assessed.cls, SpritePlacementClass::kIncompatible);
  EXPECT_NE(assessed.reason.find("Octorok"), std::string::npos);
  EXPECT_NE(assessed.reason.find("$C5/$C6"), std::string::npos);
  EXPECT_NE(assessed.reason.find("loads $1C"), std::string::npos);
  EXPECT_TRUE(AssessSpritePlacement(eval(SpriteLoadStatus::kSatisfied), 1, 1)
                  .reason.empty());
  EXPECT_FALSE(AssessSpritePlacement(std::nullopt, 1, 1).reason.empty());
}

TEST(OverworldSpritePickerTest, CountsLiveSpritesOnTheMapOnly) {
  std::vector<zelda3::Sprite> sprites;
  auto add = [&](int map, uint8_t id, int x, int y, bool deleted = false) {
    sprites.emplace_back(std::vector<uint8_t>{}, static_cast<uint8_t>(map), id,
                         static_cast<uint8_t>(x / 16),
                         static_cast<uint8_t>(y / 16), x, y);
    sprites.back().set_deleted(deleted);
  };
  add(0x40, 0x08, 16, 32);
  add(0x40, 0x08, 64, 80);
  add(0x40, 0x09, 96, 96, /*deleted=*/true);
  add(0x41, 0x0A, 16, 16);
  add(0x40, 0x03, 8, 8);

  const auto here = CountSpritesOnMap(sprites, 0x40);
  ASSERT_EQ(here.size(), 2u);
  EXPECT_EQ(here[0].id, 0x03);
  EXPECT_EQ(here[0].count, 1);
  EXPECT_EQ(here[1].id, 0x08);
  EXPECT_EQ(here[1].count, 2);
  // Locate jumps to the first live occurrence.
  EXPECT_EQ(here[1].first_x, 16);
  EXPECT_EQ(here[1].first_y, 32);
}

TEST(OverworldSpritePickerTest,
     ContextualPopupDrawsAndKeepsReplacementSelection) {
  ScopedImGuiContext imgui;
  zelda3::Sprite sprite(0x22, 4, 8, 0, 0);
  SpriteEditorPopupState state;
  state.picker = MakeModel();
  bool located = false;
  state.table.locate = [&](const SpriteHereEntry&) {
    located = true;
  };

  const std::string popup_id =
      gui::MakePopupId(gui::EditorNames::kOverworld, "Sprite Editor");

  ImGui::NewFrame();
  if (ImGui::Begin("SpritePopupContextHost")) {
    ImGui::OpenPopup(popup_id.c_str());
    EXPECT_FALSE(DrawSpriteEditorPopup(sprite, &state));
  }
  ImGui::End();
  ImGui::EndFrame();

  // The contextual list is bound to the host-owned model, defaults to the
  // placeable slice, and drawing it never edits or locates anything itself.
  EXPECT_EQ(state.table.picker, &state.picker);
  EXPECT_EQ(state.table.view, SpritePickerView::kPlaceable);
  EXPECT_FALSE(located);
  EXPECT_EQ(sprite.id(), 0x22);

  // An invalid model falls back to the plain id/name table.
  SpriteEditorPopupState plain;
  ImGui::NewFrame();
  if (ImGui::Begin("SpritePopupPlainHost")) {
    ImGui::OpenPopup(popup_id.c_str());
    EXPECT_FALSE(DrawSpriteEditorPopup(sprite, &plain));
  }
  ImGui::End();
  ImGui::EndFrame();
  EXPECT_EQ(plain.table.picker, nullptr);
}

// Real press/release through ImGui's input queue. EndTable submits the table's
// outer rect as the last item, so button positions cannot be read back from
// GetItemRect after DrawSpriteTable. Instead the test's draw_thumbnail hook
// records where the row's cell starts (cursor + content width) at the moment
// the row begins, and the layout contract is derived from that:
//   [thumb][spacing][name = avail - use_w - spacing][spacing][Use = use_w]
class HereRowClickFixture : public ::testing::TestWithParam<float> {
 protected:
  struct Probe {
    bool seen = false;
    ImVec2 cell_min;       // Cursor at row start (screen space).
    float cell_width = 0;  // Content width of the cell at row start.
    float thumb = 0;
  };

  void Frame(SpriteTableState& state, int& selected, float width,
             const std::function<void(int)>& on_use) {
    ImGuiIO& io = ImGui::GetIO();
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(width, 400));
    if (ImGui::Begin("HereRowHost", nullptr,
                     ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoTitleBar |
                         ImGuiWindowFlags_NoMove)) {
      DrawSpriteTable(on_use, selected, &state);
    }
    ImGui::End();
    ImGui::EndFrame();
  }

  void Settle(SpriteTableState& state, int& selected, float width,
              const std::function<void(int)>& on_use, int frames) {
    for (int i = 0; i < frames; ++i)
      Frame(state, selected, width, on_use);
  }

  // One frame per input event: the pointer's first frame over the row is the
  // frame the press arrives on the next one.
  void Click(SpriteTableState& state, int& selected, float width,
             const std::function<void(int)>& on_use, ImVec2 at) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(at.x, at.y);
    Frame(state, selected, width, on_use);
    io.AddMouseButtonEvent(0, true);
    Frame(state, selected, width, on_use);
    io.AddMouseButtonEvent(0, false);
    Frame(state, selected, width, on_use);
    io.AddMousePosEvent(-1000.0f, -1000.0f);
    Settle(state, selected, width, on_use, 2);
  }
};

TEST_P(HereRowClickFixture, UseAndLocateHaveDistinctHitRegions) {
  const float width = GetParam();
  ScopedImGuiContext imgui;
  auto model = MakeModel();
  SpriteTableState state;
  state.picker = &model;
  state.view = SpritePickerView::kHere;
  int locates = 0;
  int uses = 0;
  int used_id = -1;
  state.locate = [&](const SpriteHereEntry& entry) {
    ++locates;
    EXPECT_EQ(entry.id, 0x11);
  };
  int selected = -1;
  const auto on_use = [&](int id) {
    ++uses;
    used_id = id;
  };

  Probe probe;
  state.draw_thumbnail = [&](int id, float size) {
    if (id == 0x11) {
      probe.seen = true;
      probe.cell_min = ImGui::GetCursorScreenPos();
      probe.cell_width = ImGui::GetContentRegionAvail().x;
      probe.thumb = size;
    }
    ImGui::Dummy(ImVec2(size, size));
    return true;
  };

  Settle(state, selected, width, on_use, 4);
  ASSERT_TRUE(probe.seen) << "Here row for $11 was not drawn";
  ASSERT_GT(probe.cell_width, 0.0f);

  const ImGuiStyle& style = ImGui::GetStyle();
  const float use_w =
      ImGui::CalcTextSize("Use").x + style.FramePadding.x * 2.0f;
  const float spacing = style.ItemSpacing.x;
  const float line = ImGui::GetTextLineHeight();
  const float right = probe.cell_min.x + probe.cell_width;
  const float y = probe.cell_min.y + line * 0.5f;
  // Reserved, non-overlapping regions.
  const float use_left = right - use_w;
  const float name_left = probe.cell_min.x + probe.thumb + spacing;
  const float name_right = use_left - spacing;
  ASSERT_GT(name_right - name_left, 4.0f) << "name region collapsed";
  ASSERT_LE(right, width + 1.0f) << "Use must stay inside the panel";

  // Use: just inside its left edge and at its centre.
  for (float x : {use_left + 2.0f, use_left + use_w * 0.5f}) {
    uses = locates = 0;
    Click(state, selected, width, on_use, ImVec2(x, y));
    EXPECT_EQ(uses, 1) << "x=" << x;
    EXPECT_EQ(used_id, 0x11);
    EXPECT_EQ(locates, 0) << "Use click must not also locate, x=" << x;
  }

  // Name: both ends of its reserved region locate and never replace.
  for (float x : {name_left + 2.0f, name_right - 2.0f}) {
    uses = locates = 0;
    Click(state, selected, width, on_use, ImVec2(x, y));
    EXPECT_EQ(locates, 1) << "x=" << x;
    EXPECT_EQ(uses, 0) << "Row click must locate, not replace, x=" << x;
  }
}

INSTANTIATE_TEST_SUITE_P(Widths, HereRowClickFixture,
                         ::testing::Values(535.0f, 300.0f, 200.0f));

// Locate: sprite x_/y_ are world-local pixels; the screen comes from the
// coordinates (not the parent map id) and CenterOnWorldTile takes pixel / 16.
TEST(OverworldSpritePickerTest, LocateTargetConvertsWorldPixelsToTiles) {
  // Loader formula for a sprite on screen (sx, sy) of its parent at local
  // tile (tx, ty): px = tx * 16 + sx * 512, py = ty * 16 + sy * 512.
  auto loader_px = [](int tx, int ty, int sx, int sy) {
    return std::pair<int, int>{tx * 16 + sx * 512, ty * 16 + sy * 512};
  };

  // Light world, screen $2B (sx 3, sy 5), local tile (10, 20).
  const auto [x0, y0] = loader_px(10, 20, 3, 5);
  const auto t0 = SpriteLocateTargetFor(0x2B, x0, y0);
  EXPECT_EQ(t0, (SpriteLocateTarget{0x2B, 106, 180}));
  // The scroll target (tile * 16 + 8) is the centre of the sprite's 16x16 box.
  EXPECT_EQ(t0.tile_x * 16 + 8, x0 + 8);
  EXPECT_EQ(t0.tile_y * 16 + 8, y0 + 8);

  // Dark world parent $40 (large area): a sprite on its east quadrant has
  // px >= 512 and belongs to screen $41, not to the parent id.
  const auto [x1, y1] = loader_px(5, 2, 1, 0);
  EXPECT_EQ(SpriteLocateTargetFor(0x40, x1, y1),
            (SpriteLocateTarget{0x41, 37, 2}));
  // ...and the south quadrant to $48.
  const auto [x2, y2] = loader_px(0, 0, 0, 1);
  EXPECT_EQ(SpriteLocateTargetFor(0x40, x2, y2),
            (SpriteLocateTarget{0x48, 0, 32}));
  // The special world keeps its own 64-screen block.
  EXPECT_EQ(SpriteLocateTargetFor(0x88, 0, 0).screen_map, 0x80);
  EXPECT_EQ(SpriteLocateTargetFor(0x88, 4095, 4095),
            (SpriteLocateTarget{0xBF, 255, 255}));
}

}  // namespace yaze::editor
