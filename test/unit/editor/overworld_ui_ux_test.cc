#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/editor/overworld/core/interaction_coordinator.h"
#include "app/editor/overworld/maps/map_properties.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/panels/overworld_item_list_panel.h"
#include "app/editor/overworld/panels/tile16_inventory_panel.h"
#include "app/editor/overworld/ui/navigation/oosv_draft.h"
#include "app/editor/overworld/ui/navigation/overworld_sidebar.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/overworld/ui/shared/overworld_live_layout.h"
#include "app/editor/overworld/ui/tiles/area_graphics_controls.h"
#include "app/editor/overworld/ui/window/expanded_area_inspector_panel.h"
#include "app/editor/overworld/ui/window/overworld_flight_path_panel.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/ui_config.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_item.h"

namespace yaze::editor {
namespace {

constexpr std::array<float, 4> kTestUiScales = {0.9f, 1.0f, 1.25f, 1.5f};

Rom BuildMinimalOverworldTestRom() {
  test::native_overworld::NativeDirectoryFixture fixture;
  if (fixture.bytes.size() < 0x400000) {
    fixture.bytes.resize(0x400000, 0x00);
  }
  fixture.bytes[zelda3::kMap16ExpandedFlagPos] = 0x3D;
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[0x48000] = 0xFF;
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture.Seal();

  Rom rom;
  EXPECT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  return rom;
}

TEST(OverworldLayoutTest, PreservesPanelChoicesAndMigratesLegacyToolbar) {
  OverworldLiveLayout layout;
  ASSERT_TRUE(
      ParseOverworldLayout(
          R"({"toolbar":{"overflow":true,"gap":7},"tile16":{"controls":["view","actions","lookup"]},"scratch":{"columns":4}})",
          layout)
          .empty());
  const auto file = SerializeOverworldLayout(layout);
  EXPECT_EQ(file.find("overflow"), std::string::npos);
  OverworldLiveLayout reopened;
  ASSERT_TRUE(ParseOverworldLayout(file, reopened).empty());
  EXPECT_EQ(reopened.toolbar.gap, 7);
  EXPECT_EQ(reopened.toolbar.tools.size(), 5u);
  EXPECT_EQ(reopened.scratch.columns, 4);
  EXPECT_EQ(reopened.tile16.controls.front(), "view");
  EXPECT_EQ(SerializeOverworldLayout(reopened), file);
}

TEST(OverworldLayoutTest,
     RejectsPartialInvalidChangesWithoutLosingPreviousLayout) {
  OverworldLiveLayout layout;
  layout.graphics.preview = 256;
  const auto original = SerializeOverworldLayout(layout);
  for (
      const auto* invalid :
      {R"({"map":{"steppers":true,"label_width":1}})",
       R"({"toolbar":{"tools":["select","select","fill","insert","annotate"]}})",
       R"({"toolbar":{"tools":["paint"]}})",
       R"({"graphics":{"tabs":["sheets","tile16"]}})",
       R"({"scratch":{"columns":7}})", R"({"graphics":{"columns":"3"}})",
       R"({"map":{"fake":true}})", R"({"unknown":{}})", "{"}) {
    EXPECT_FALSE(ParseOverworldLayout(invalid, layout).empty()) << invalid;
    EXPECT_EQ(SerializeOverworldLayout(layout), original);
  }
}

class OverworldUiUxTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1920.0f, 1200.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    rom_ = BuildMinimalOverworldTestRom();
    editor_ = std::make_unique<OverworldEditor>(&rom_);
    editor_->Initialize();
    ASSERT_TRUE(editor_->overworld().Load(&rom_).ok());
  }

  void TearDown() override {
    ContentRegistry::Context::SetEditorWindowContext("Overworld", nullptr);
    editor_.reset();
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::DestroyContext();
  }

  struct FrameResult {
    float row_height = 0.0f;
    float font_size = 0.0f;
    float content_max_x = 0.0f;
    float work_max_x = 0.0f;
    float host_scroll_max_x = 0.0f;
    float sidebar_scroll_max_x = 0.0f;
    std::string logged_text;
  };

  FrameResult RunHostFrame(const char* name, float width, float height,
                           float scale, const std::function<void()>& draw_fn) {
    ImGui::GetStyle().FontScaleMain = scale;
    FrameResult res;
    for (int pass = 0; pass < 3; ++pass) {
      gui::WidgetIdRegistry::Instance().Clear();
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
      ImGui::Begin(name, nullptr, ImGuiWindowFlags_NoSavedSettings);
      const ImVec2 start = ImGui::GetCursorScreenPos();
      ImGui::LogToBuffer();
      ImGui::GetCurrentContext()->LogDepthToExpand = 0;
      draw_fn();
      res.logged_text = ImGui::GetCurrentContext()->LogBuffer.c_str();
      ImGui::LogFinish();
      const ImGuiWindow* host = ImGui::GetCurrentWindow();
      res.row_height = host->DC.CursorMaxPos.y - start.y;
      res.font_size = ImGui::GetFontSize();
      res.content_max_x = host->DC.CursorMaxPos.x;
      res.work_max_x = host->WorkRect.Max.x;
      res.host_scroll_max_x = host->ScrollMax.x;
      res.sidebar_scroll_max_x = 0.0f;
      for (const ImGuiWindow* win : ImGui::GetCurrentContext()->Windows) {
        if (win && win != host && win->WasActive &&
            std::string(win->Name).find("OverworldSidebar") !=
                std::string::npos) {
          res.sidebar_scroll_max_x =
              std::max(res.sidebar_scroll_max_x, win->ScrollMax.x);
        }
      }
      ImGui::End();
      ImGui::EndFrame();
    }
    return res;
  }

  Rom rom_;
  std::unique_ptr<OverworldEditor> editor_;
};

TEST(OosvDraftTest, ChangedSourcePreservesSeparateUndoAndRedo) {
  OosvSource original;
  original.id = 0x94;
  original.cells[1] = 42;
  auto changed = original;
  changed.low = 0x300;
  changed.cells[1] = 9;
  std::map<uint16_t, OosvDraft> active;
  std::list<OosvDraft> retained;
  SwitchOosvVersion(active, retained, original);
  auto& first = active.at(original.id);
  ASSERT_TRUE(first.Begin(3, original, 42));
  first.Paint(3, 0, 0);
  ASSERT_TRUE(first.Finish(3, original));
  ASSERT_TRUE(first.Undo());
  SwitchOosvVersion(active, retained, changed);
  auto& second = active.at(changed.id);
  EXPECT_FALSE(second.Redo());
  EXPECT_FALSE(second.Begin(3, original, 42));
  ASSERT_TRUE(second.Begin(3, changed, 9));
  second.Paint(3, 0, 0);
  SwitchOosvVersion(active, retained, original);
  ASSERT_TRUE(active.at(original.id).Redo());
  EXPECT_EQ(active.at(original.id).cells[0], 42);
  SwitchOosvVersion(active, retained, changed);
  EXPECT_EQ(active.at(changed.id).cells[0], 0);
  EXPECT_FALSE(active.at(changed.id).painting());
  ASSERT_EQ(retained.size(), 1u);
  EXPECT_TRUE(retained.front().Undo());
}

TEST_F(OverworldUiUxTest, DeleteOnlyPickedVisibleItemInCurrentPhase) {
  auto& items = *editor_->overworld().mutable_all_items();
  items.clear();
  items.emplace_back(3, 0x00, 64, 64, false);
  items.front().unique_id = 71;
  auto duplicate = items.front();
  duplicate.unique_id = 72;
  items.push_back(duplicate);
  const int phase = editor_->game_state();
  editor_->SetEntitiesVisible(true);
  editor_->SetCurrentEntity(&items.back());
  EXPECT_FALSE(
      editor_->DeletePickedEntity(&items.back(), (phase + 1) % 3).ok());
  EXPECT_FALSE(editor_->DeletePickedEntity(&items.front(), phase).ok());
  auto visibility = OverworldEntityVisibility::All();
  visibility.items = false;
  editor_->SetEntityVisibility(visibility);
  EXPECT_FALSE(editor_->DeletePickedEntity(&items.back(), phase).ok());
  ASSERT_EQ(items.size(), 2u);
  editor_->SetEntityVisibility(OverworldEntityVisibility::All());
  editor_->SetCurrentEntity(&items.back());
  ASSERT_TRUE(editor_->DeletePickedEntity(&items.back(), phase).ok());
  EXPECT_EQ(editor_->current_entity(), nullptr);
  ASSERT_EQ(items.size(), 1u);
  EXPECT_EQ(items.front().unique_id, 71);
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_EQ(items.size(), 2u);
  EXPECT_EQ(items.back().unique_id, 72);
  EXPECT_EQ(editor_->current_entity(), &items.back());
  EXPECT_EQ(editor_->GetSelectedItem(), &items.back());
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_EQ(items.size(), 1u);
  EXPECT_EQ(items.front().unique_id, 71);
  EXPECT_EQ(editor_->GetSelectedItem(), nullptr);
  editor_->SetEntityVisibility(visibility);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(items.size(), 2u);
  EXPECT_EQ(editor_->current_entity(), nullptr);
  EXPECT_EQ(editor_->GetSelectedItem(), nullptr);
}

TEST_F(OverworldUiUxTest, StackedItemPropertiesDeleteUsesExactRow) {
  auto& items = *editor_->overworld().mutable_all_items();
  items.clear();
  items.emplace_back(3, 0, 64, 64, false);
  items.front().unique_id = 71;
  items.emplace_back(3, 0, 64, 64, false);
  items.back().unique_id = 72;
  editor_->SetEntitiesVisible(true);
  ASSERT_TRUE(editor_->SelectItemByIdentity(items.back()));
  ASSERT_EQ(editor_->GetSelectedItem(), &items.back());
  auto draft = items.back();
  draft.deleted = true;
  ASSERT_TRUE(editor_->ApplyItemEdit(&items.back(), draft).ok());
  ASSERT_EQ(items.size(), 1u);
  EXPECT_EQ(items.front().unique_id, 71);
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_EQ(items.size(), 2u);
  EXPECT_EQ(editor_->GetSelectedItem(), &items.back());
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_EQ(items.size(), 1u);
  EXPECT_EQ(items.front().unique_id, 71);
}

TEST_F(OverworldUiUxTest, StackedItemWithoutUniqueIdKeepsRowThroughHistory) {
  auto& items = *editor_->overworld().mutable_all_items();
  items.clear();
  items.emplace_back(3, 0, 64, 64, false);
  items.emplace_back(3, 0, 64, 64, false);
  editor_->SetEntitiesVisible(true);
  auto draft = items.back();
  EXPECT_FALSE(editor_->SelectItemByIdentity(draft));
  ASSERT_TRUE(editor_->SelectItemByIdentity(items.back()));
  ASSERT_EQ(editor_->GetSelectedItem(), &items.back());
  draft.id_ = 4;
  ASSERT_TRUE(editor_->ApplyItemEdit(&items.back(), draft).ok());
  EXPECT_EQ(items.front().id_, 3);
  EXPECT_EQ(items.back().id_, 4);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(editor_->GetSelectedItem(), &items.back());
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(editor_->GetSelectedItem(), &items.back());
  ASSERT_TRUE(editor_->Undo().ok());
  items.reserve(items.capacity() + 1);
  EXPECT_EQ(editor_->GetSelectedItem(), nullptr);
}

TEST_F(OverworldUiUxTest, OverworldToolbarScalesCleanlyAcrossUiScales) {
  OverworldToolbar toolbar;
  WorkspaceWindowManager window_manager;
  OverworldCanvasLayoutMode layout_mode =
      OverworldCanvasLayoutMode::kSingleWorld;
  OverworldWorldVisibility unified_worlds;
  toolbar.get_layout_mode = [&]() {
    return layout_mode;
  };
  toolbar.on_set_layout_mode = [&](OverworldCanvasLayoutMode m) {
    layout_mode = m;
  };
  toolbar.get_unified_worlds = [&]() {
    return unified_worlds;
  };
  toolbar.on_set_unified_worlds = [&](OverworldWorldVisibility v) {
    unified_worlds = v;
  };
  toolbar.on_toggle_annotate = []() {
  };
  toolbar.can_annotate = []() {
    return true;
  };
  float zoom_level = 2.0f;
  bool stride_repeat = false;
  toolbar.get_zoom = [&]() {
    return zoom_level;
  };
  toolbar.on_set_zoom = [&](float scale) {
    zoom_level = scale;
  };
  toolbar.is_stride_repeat_mode = [&]() {
    return stride_repeat;
  };
  toolbar.on_toggle_stride_repeat = [&]() {
    stride_repeat = !stride_repeat;
  };

  int world = 0;
  int map = 0;
  bool lock = false;
  auto mode = EditingMode::DRAW_TILE;
  auto entity_mode = EntityEditMode::NONE;

  for (const float scale : kTestUiScales) {
    for (const float base_width : {480.0f, 680.0f, 980.0f}) {
      const FrameResult res = RunHostFrame(
          "ToolbarScaleHost", base_width * scale, 120.0f * scale, scale, [&]() {
            toolbar.Draw(world, map, lock, mode, entity_mode, &window_manager,
                         &rom_, &editor_->overworld(), nullptr, 0);
          });
      EXPECT_LE(res.row_height, res.font_size + 10.0f * scale)
          << "scale=" << scale << " base_width=" << base_width;
      EXPECT_LE(res.content_max_x, res.work_max_x + 2.0f)
          << "scale=" << scale << " base_width=" << base_width;
    }

    // Fixed 680px dock width even at 1.5x must keep the drawing tools visible
    // without wrapping or overflowing horizontally.
    const FrameResult fixed_res =
        RunHostFrame("ToolbarFixedLaptopHost", 680.0f, 120.0f, scale, [&]() {
          toolbar.Draw(world, map, lock, mode, entity_mode, &window_manager,
                       &rom_, &editor_->overworld(), nullptr, 0);
        });
    EXPECT_LE(fixed_res.row_height, fixed_res.font_size + 10.0f * scale)
        << "fixed 680px at scale=" << scale;
    EXPECT_LE(fixed_res.content_max_x, fixed_res.work_max_x + 2.0f)
        << "fixed 680px at scale=" << scale;
  }

  // Every drawing action remains one click away at the normal dock width.
  RunHostFrame("ToolbarLaptopContract", 680.0f, 120.0f, 1.0f, [&]() {
    toolbar.Draw(world, map, lock, mode, entity_mode, &window_manager, &rom_,
                 &editor_->overworld(), nullptr, 0);
  });
  for (const char* tool :
       {"Select", "Paint", "Fill", "Insert Item", "Annotate"}) {
    const auto info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
        std::string("OverworldToolbar/button:") + tool);
    ASSERT_TRUE(info.has_value()) << tool;
    EXPECT_TRUE(info->bounds.valid) << tool;
  }
  EXPECT_FALSE(gui::WidgetIdRegistry::Instance()
                   .GetWidgetInfo("OverworldToolbar/combo:LayoutMode")
                   .has_value());
  for (const char* secondary : {"Entities", "View", "Windows", "Diagnostics"}) {
    EXPECT_FALSE(
        gui::WidgetIdRegistry::Instance()
            .GetWidgetInfo(std::string("OverworldToolbar/button:") + secondary)
            .has_value())
        << secondary;
  }

  // Spare room goes to the zoom readout.
  RunHostFrame("ToolbarWideContract", 980.0f, 120.0f, 1.0f, [&]() {
    toolbar.Draw(world, map, lock, mode, entity_mode, &window_manager, &rom_,
                 &editor_->overworld(), nullptr, 0);
  });
  EXPECT_TRUE(gui::WidgetIdRegistry::Instance()
                  .GetWidgetInfo("OverworldToolbar/button:ZoomReset")
                  .has_value());
  EXPECT_FALSE(gui::WidgetIdRegistry::Instance()
                   .GetWidgetInfo("OverworldToolbar/button:Tools")
                   .has_value());
  EXPECT_FALSE(gui::WidgetIdRegistry::Instance()
                   .GetWidgetInfo("OverworldToolbar/toggle:StrideRepeat")
                   .has_value());
}

TEST_F(OverworldUiUxTest,
       OverworldToolbarDisabledControlsProvideExplicitReasonsAndTabularZoom) {
  // Verify every disabled control has an explicit user-facing reason tooltip
  // and returns empty when enabled.
  EXPECT_FALSE(
      OverworldToolbar::DisabledControlReason("Story", true, true, false)
          .empty());
  EXPECT_TRUE(
      OverworldToolbar::DisabledControlReason("Story", false, true, false)
          .empty());
  EXPECT_FALSE(
      OverworldToolbar::DisabledControlReason("Insert Item", true, true, false)
          .empty());
  EXPECT_TRUE(
      OverworldToolbar::DisabledControlReason("Insert Item", false, true, false)
          .empty());
  EXPECT_FALSE(
      OverworldToolbar::DisabledControlReason("Annotate", false, false, false)
          .empty());
  EXPECT_TRUE(
      OverworldToolbar::DisabledControlReason("Annotate", false, true, false)
          .empty());
  EXPECT_FALSE(
      OverworldToolbar::DisabledControlReason("Entities", true, true, false)
          .empty());
  EXPECT_FALSE(
      OverworldToolbar::DisabledControlReason("Items", false, true, true)
          .empty());

  OverworldToolbar toolbar;
  WorkspaceWindowManager window_manager;
  toolbar.on_toggle_annotate = []() {
  };
  toolbar.can_annotate = []() {
    return false;
  };
  float zoom_level = 1.0f;
  toolbar.get_zoom = [&]() {
    return zoom_level;
  };
  toolbar.on_set_zoom = [&](float scale) {
    zoom_level = scale;
  };

  int world = 0;
  int map = 0;
  bool lock = false;
  auto mode = EditingMode::DRAW_TILE;
  auto entity_mode = EntityEditMode::NONE;

  // Render across multiple zoom values with disabled Annotate to confirm
  // tabular readout rendering and disabled buttons stay on one row.
  for (float zoom : {0.25f, 1.0f, 5.0f}) {
    zoom_level = zoom;
    const FrameResult res = RunHostFrame(
        "ToolbarDisabledAndTabularHost", 980.0f, 120.0f, 1.0f, [&]() {
          toolbar.Draw(world, map, lock, mode, entity_mode, &window_manager,
                       &rom_, &editor_->overworld(), nullptr, 0);
        });
    EXPECT_LE(res.row_height, res.font_size + 10.0f);
    EXPECT_LE(res.content_max_x, res.work_max_x + 2.0f);
    EXPECT_TRUE(gui::WidgetIdRegistry::Instance()
                    .GetWidgetInfo("OverworldToolbar/button:Annotate")
                    .has_value());
    EXPECT_TRUE(gui::WidgetIdRegistry::Instance()
                    .GetWidgetInfo("OverworldToolbar/button:ZoomReset")
                    .has_value());
  }
}

TEST_F(OverworldUiUxTest, OverworldSidebarDefaultDisclosureAndScaling) {
  MapPropertiesSystem props(&editor_->overworld(), &rom_);
  OverworldSidebar sidebar(&editor_->overworld(), &rom_, &props);

  int world = 0;
  int map = 0;
  bool lock = false;
  int game_state = 0;
  bool show_bg_picker = false;
  bool show_overlay_editor = false;

  for (const float scale : kTestUiScales) {
    const auto draw = [&]() {
      return RunHostFrame(
          "SidebarScaleHost", 300.0f * scale, 900.0f, scale, [&]() {
            sidebar.Draw(world, map, lock, game_state, show_bg_picker,
                         show_overlay_editor, nullptr);
          });
    };
    const auto click_tab = [&](const char* label) {
      auto& registry = gui::WidgetIdRegistry::Instance();
      const auto ids = registry.FindWidgets(std::string("*tab:") + label);
      ASSERT_EQ(ids.size(), 1u) << label;
      const auto info = registry.GetWidgetInfo(ids.front());
      ASSERT_TRUE(info && info->bounds.valid);
      const auto b = info->bounds;
      auto& io = ImGui::GetIO();
      io.AddMousePosEvent((b.min_x + b.max_x) * 0.5f,
                          (b.min_y + b.max_y) * 0.5f);
      draw();
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      draw();
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      draw();
    };
    const auto res = draw();
    EXPECT_LE(res.sidebar_scroll_max_x, 2.0f) << "scale=" << scale;

    // Map is the default page. Reach the actual Art fields via its tab.
    EXPECT_NE(res.logged_text.find("Area"), std::string::npos);
    EXPECT_EQ(res.logged_text.find("Palettes"), std::string::npos);
    EXPECT_EQ(res.logged_text.find("Music: start"), std::string::npos);
    EXPECT_EQ(res.logged_text.find("Pin occurrence"), std::string::npos);
    click_tab("MapGraphics");
    const auto art = draw();
    EXPECT_NE(art.logged_text.find("Graphics"), std::string::npos);
    EXPECT_NE(art.logged_text.find("Palettes"), std::string::npos);
    EXPECT_LE(art.sidebar_scroll_max_x, 2.0f) << "scale=" << scale;
    click_tab("MapArea");
    EXPECT_NE(draw().logged_text.find("Area"), std::string::npos);
  }
}

TEST_F(OverworldUiUxTest, Tile16InventoryPanelProgressiveDisclosureAndPrefill) {
  ContentRegistry::Context::SetEditorWindowContext("Overworld", editor_.get());
  Tile16InventoryPanel panel;

  EXPECT_FALSE(panel.show_details());
  EXPECT_FALSE(panel.show_more_filters());
  EXPECT_FALSE(panel.swap_section_open());

  bool open = true;
  for (const float scale : kTestUiScales) {
    const FrameResult res =
        RunHostFrame("Tile16InvScaleHost", 540.0f * scale, 640.0f * scale,
                     scale, [&]() { panel.Draw(&open); });
    EXPECT_LE(res.host_scroll_max_x, 2.0f) << "scale=" << scale;
    EXPECT_FALSE(panel.swap_section_open()) << "scale=" << scale;
    // Verbose sections stay tucked behind progressive disclosure by default.
    EXPECT_EQ(res.logged_text.find("Load JSON"), std::string::npos);
    EXPECT_EQ(res.logged_text.find("Apply (Undoable)"), std::string::npos);
    EXPECT_NE(res.logged_text.find("Swap / Replace / Relocate"),
              std::string::npos);
  }

  // Prefill from Tile16 Selector must populate Source A and open Swap tool.
  editor_->OpenTile16InventoryManager(0x042);
  const FrameResult prefill_res =
      RunHostFrame("Tile16InvPrefillHost", 540.0f, 700.0f, 1.0f,
                   [&]() { panel.Draw(&open); });
  EXPECT_TRUE(panel.swap_section_open());
  EXPECT_EQ(panel.swap_tile_a(), 0x042);
  EXPECT_NE(prefill_res.logged_text.find("Apply (Undoable)"),
            std::string::npos);
}

TEST_F(OverworldUiUxTest, SecondaryOverworldPanelsScaleWithoutOverflow) {
  ContentRegistry::Context::SetEditorWindowContext("Overworld", editor_.get());
  OverworldItemListPanel item_list;
  ExpandedAreaInspectorPanel expanded_inspector;
  OverworldFlightPathPanel flight_paths;

  for (const float scale : kTestUiScales) {
    const float w = 420.0f * scale;
    const float h = 640.0f * scale;
    bool open = true;

    const auto item_res = RunHostFrame("ItemListHost", w, h, scale,
                                       [&]() { item_list.Draw(&open); });
    EXPECT_LE(item_res.host_scroll_max_x, 2.0f) << "scale=" << scale;
    const auto exp_res =
        RunHostFrame("ExpandedInspectorHost", w, h, scale,
                     [&]() { expanded_inspector.Draw(&open); });
    EXPECT_LE(exp_res.host_scroll_max_x, 2.0f) << "scale=" << scale;
    const auto fp_res = RunHostFrame("FlightPathHost", w, h, scale,
                                     [&]() { flight_paths.Draw(&open); });
    EXPECT_LE(fp_res.host_scroll_max_x, 2.0f) << "scale=" << scale;
    const auto ag_res = RunHostFrame("AreaGraphicsHost", w, h, scale, [&]() {
      DrawAreaGraphicsControls(editor_.get(), {});
    });
    EXPECT_LE(ag_res.host_scroll_max_x, 2.0f) << "scale=" << scale;
    // Also exercise narrow (1100x800 sidebar) and wide (1600x1000 sidebar)
    // compact layout widths for the decluttered Graphics tab.
    for (const float panel_w : {300.0f, 560.0f}) {
      const auto ag_compact =
          RunHostFrame("AreaGraphicsCompactHost", panel_w * scale, h, scale,
                       [&]() { DrawAreaGraphicsControls(editor_.get(), {}); });
      EXPECT_LE(ag_compact.host_scroll_max_x, 2.0f)
          << "width=" << panel_w << " scale=" << scale;
    }
    const auto sp_res =
        RunHostFrame("ShapePresetsHost", 300.0f * scale, h, scale,
                     [&]() { (void)editor_->DrawShapePresetsPanel(); });
    EXPECT_LE(sp_res.host_scroll_max_x, 2.0f) << "scale=" << scale;
    const auto sc_res =
        RunHostFrame("ScratchSpaceHost", 300.0f * scale, h, scale,
                     [&]() { (void)editor_->DrawScratchSpace(); });
    EXPECT_LE(sc_res.host_scroll_max_x, 2.0f) << "scale=" << scale;
    const auto v3_res = RunHostFrame("V3SettingsHost", 300.0f * scale, h, scale,
                                     [&]() { editor_->DrawV3Settings(); });
    EXPECT_LE(v3_res.host_scroll_max_x, 2.0f) << "scale=" << scale;
  }
}

TEST_F(OverworldUiUxTest,
       OverworldDefaultsToTrueSizeAcrossLayoutModesAndResetsReliably) {
  // Default startup scale is exact 100% (1:1 true map size).
  EXPECT_FLOAT_EQ(editor_->ow_map_canvas().global_scale(), 1.0f);

  // Switching to Unified and toggling visible worlds NEVER auto-zooms out.
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kUnified);
  EXPECT_FLOAT_EQ(editor_->ow_map_canvas().global_scale(), 1.0f);

  editor_->SetUnifiedWorldVisibility(
      OverworldWorldVisibility::FromMask(OverworldWorldVisibility::kLightBit));
  EXPECT_FLOAT_EQ(editor_->ow_map_canvas().global_scale(), 1.0f);

  editor_->SetUnifiedWorldVisibility(OverworldWorldVisibility::All());
  EXPECT_FLOAT_EQ(editor_->ow_map_canvas().global_scale(), 1.0f);

  // Switching to Split View inherits 100% (1:1) without auto-shrinking.
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSplitView);
  EXPECT_FLOAT_EQ(
      editor_->split_pane_canvas(OverworldSplitPane::kLeft).global_scale(),
      1.0f);
  EXPECT_FLOAT_EQ(
      editor_->split_pane_canvas(OverworldSplitPane::kRight).global_scale(),
      1.0f);

  // Returning to Single World preserves 100% (1:1).
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSingleWorld);
  EXPECT_FLOAT_EQ(editor_->ow_map_canvas().global_scale(), 1.0f);

  // Cmd/Ctrl+0 through OverworldInteractionCoordinator triggers 1:1 reset.
  // Reuse the fixture's ImGuiContext so SetUp/TearDown own context lifetime.
  int reset_calls = 0;
  OverworldCommandSink sink;
  sink.on_reset_zoom_true_size = [&]() {
    ++reset_calls;
  };
  OverworldInteractionCoordinator coordinator(std::move(sink));

  ImGuiIO& io = ImGui::GetIO();
  io.ConfigInputTrickleEventQueue = false;

  io.AddKeyEvent(ImGuiMod_Ctrl, true);
  io.AddKeyEvent(ImGuiKey_0, true);
  ImGui::NewFrame();
  coordinator.Update(nullptr);
  ImGui::Render();
  EXPECT_EQ(reset_calls, 1);

  // Release frame so the next Super+0 press registers as a fresh key edge.
  io.AddKeyEvent(ImGuiKey_0, false);
  io.AddKeyEvent(ImGuiMod_Ctrl, false);
  ImGui::NewFrame();
  coordinator.Update(nullptr);
  ImGui::Render();
  EXPECT_EQ(reset_calls, 1);

  io.AddKeyEvent(ImGuiMod_Super, true);
  io.AddKeyEvent(ImGuiKey_0, true);
  ImGui::NewFrame();
  coordinator.Update(nullptr);
  ImGui::Render();
  EXPECT_EQ(reset_calls, 2);

  io.AddKeyEvent(ImGuiKey_0, false);
  io.AddKeyEvent(ImGuiMod_Super, false);
}

TEST_F(OverworldUiUxTest,
       EntityVisibilityToolbarPreservesMasterAndClearsStaleSelections) {
  OverworldToolbar toolbar;
  WorkspaceWindowManager window_manager;
  bool master_visible = true;
  OverworldEntityVisibility vis = OverworldEntityVisibility::All();
  toolbar.on_toggle_entities = [&]() {
    master_visible = !master_visible;
  };
  toolbar.are_entities_visible = [&]() {
    return master_visible;
  };
  toolbar.get_entity_visibility = [&]() {
    return vis;
  };
  toolbar.on_set_entity_visibility = [&](OverworldEntityVisibility next) {
    vis = next;
  };
  toolbar.on_show_all_entities = [&]() {
    master_visible = true;
    vis = OverworldEntityVisibility::All();
  };

  int world = 0;
  int map = 0;
  bool lock = false;
  auto mode = EditingMode::MOUSE;
  auto entity_mode = EntityEditMode::NONE;

  // Compact eye + filter buttons next to Entities must keep the toolbar single
  // row and free of horizontal overflow across all scales and dock widths.
  for (const float scale : kTestUiScales) {
    for (const float base_width : {480.0f, 680.0f, 980.0f}) {
      const FrameResult res = RunHostFrame(
          "EntityVisToolbarHost", base_width * scale, 120.0f * scale, scale,
          [&]() {
            toolbar.Draw(world, map, lock, mode, entity_mode, &window_manager,
                         &rom_, &editor_->overworld(), nullptr, 0);
          });
      EXPECT_LE(res.row_height, res.font_size + 10.0f * scale)
          << "scale=" << scale << " base_width=" << base_width;
      EXPECT_LE(res.content_max_x, res.work_max_x + 2.0f)
          << "scale=" << scale << " base_width=" << base_width;
    }
  }

  // The Overworld menu owns entity visibility and filters.
  RunHostFrame("EntityVisToolbarWideHost", 1280.0f, 120.0f, 1.0f, [&]() {
    toolbar.Draw(world, map, lock, mode, entity_mode, &window_manager, &rom_,
                 &editor_->overworld(), nullptr, 0);
  });
  EXPECT_FALSE(gui::WidgetIdRegistry::Instance()
                   .GetWidgetInfo("OverworldToolbar/button:Tools")
                   .has_value());
  EXPECT_FALSE(gui::WidgetIdRegistry::Instance()
                   .GetWidgetInfo("OverworldToolbar/toggle:EntitiesVisibility")
                   .has_value());
  EXPECT_FALSE(gui::WidgetIdRegistry::Instance()
                   .GetWidgetInfo("OverworldToolbar/button:EntityTypeFilters")
                   .has_value());

  // Editor-level master preservation and stale pick clearing.
  editor_->overworld().mutable_all_items()->emplace_back(3, 0x00, 64, 64,
                                                         false);
  auto* item = &(*editor_->overworld().mutable_all_items())[0];
  editor_->SetCurrentEntity(item);
  EXPECT_EQ(editor_->current_entity(), item);
  EXPECT_TRUE(editor_->selected_item_identity().has_value());

  auto no_text = editor_->entity_visibility();
  no_text.labels = false;
  editor_->SetEntityVisibility(no_text);
  EXPECT_TRUE(editor_->IsEntityVisible(item));
  EXPECT_TRUE(editor_->entity_visibility().AllEnabled());
  EXPECT_EQ(editor_->entity_visibility().HiddenCount(), 0);
  EXPECT_EQ(editor_->current_entity(), item);
  editor_->ShowAllEntities();
  EXPECT_FALSE(editor_->entity_visibility().labels);
  EXPECT_EQ(editor_->GetSelectedItem(), item);

  // Hiding an unrelated type keeps the visible item selected.
  OverworldEntityVisibility hide_sprites = OverworldEntityVisibility::All();
  hide_sprites.sprites = false;
  hide_sprites.holes = false;
  editor_->SetEntityVisibility(hide_sprites);
  EXPECT_EQ(editor_->current_entity(), item);
  EXPECT_TRUE(editor_->selected_item_identity().has_value());

  // Toggling master visibility off preserves per-type filters and clears stale
  // picks; toggling master back on restores the preserved per-type filters.
  editor_->ToggleEntityVisibility();
  EXPECT_FALSE(editor_->entities_visible());
  EXPECT_EQ(editor_->current_entity(), nullptr);
  EXPECT_FALSE(editor_->selected_item_identity().has_value());
  EXPECT_FALSE(editor_->entity_visibility().sprites);
  EXPECT_FALSE(editor_->entity_visibility().holes);
  EXPECT_TRUE(editor_->entity_visibility().items);

  editor_->ToggleEntityVisibility();
  EXPECT_TRUE(editor_->entities_visible());
  EXPECT_FALSE(editor_->entity_visibility().sprites);
  EXPECT_FALSE(editor_->entity_visibility().holes);

  // Hiding items directly clears the selected item.
  editor_->SetCurrentEntity(item);
  EXPECT_EQ(editor_->current_entity(), item);
  OverworldEntityVisibility hide_items = editor_->entity_visibility();
  hide_items.items = false;
  editor_->SetEntityVisibility(hide_items);
  EXPECT_EQ(editor_->current_entity(), nullptr);
  EXPECT_FALSE(editor_->selected_item_identity().has_value());

  // ToggleFlyLocations stays synced with warps visibility.
  EXPECT_TRUE(editor_->fly_locations_visible());
  editor_->ToggleFlyLocations();
  EXPECT_FALSE(editor_->fly_locations_visible());
  EXPECT_FALSE(editor_->entity_visibility().warps);

  // ShowAllEntities restores master visibility and every entity type.
  editor_->SetEntitiesVisible(false);
  editor_->ShowAllEntities();
  EXPECT_TRUE(editor_->entities_visible());
  EXPECT_TRUE(editor_->entity_visibility().AllEnabled());
  EXPECT_TRUE(editor_->fly_locations_visible());
}

}  // namespace
}  // namespace yaze::editor
