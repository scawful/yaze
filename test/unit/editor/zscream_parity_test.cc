#include "app/editor/dungeon/ui/window/dungeon_entrances_panel.h"
#include "app/editor/overworld/entity/entity.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/gui/automation/widget_id_registry.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "zelda3/common.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/overworld/overworld_exit.h"

namespace yaze::editor {
namespace {

TEST(ZscreamParityTest, FormatDungeonFloorNameMatchesAlttpFloors) {
  EXPECT_EQ(FormatDungeonFloorName(0xF8), "B8");
  EXPECT_EQ(FormatDungeonFloorName(0xF9), "B7");
  EXPECT_EQ(FormatDungeonFloorName(0xFE), "B2");
  EXPECT_EQ(FormatDungeonFloorName(0xFF), "B1");
  EXPECT_EQ(FormatDungeonFloorName(0x00), "F1");
  EXPECT_EQ(FormatDungeonFloorName(0x01), "F2");
  EXPECT_EQ(FormatDungeonFloorName(0x07), "F8");
}

TEST(ZscreamParityTest, ExitDoorTypeIsMutuallyExclusive) {
  zelda3::OverworldExit exit;
  EXPECT_EQ(GetExitDoorType(exit), ExitDoorType::kNone);

  SetExitDoorType(exit, ExitDoorType::kWooden);
  EXPECT_EQ(exit.door_type_1_, 1u);
  EXPECT_EQ(exit.door_type_2_, 0u);
  EXPECT_EQ(GetExitDoorType(exit), ExitDoorType::kWooden);

  SetExitDoorType(exit, ExitDoorType::kSanctuary);
  EXPECT_EQ(exit.door_type_1_, 0u);
  EXPECT_EQ(exit.door_type_2_, 1u);
  EXPECT_EQ(GetExitDoorType(exit), ExitDoorType::kSanctuary);

  SetExitDoorType(exit, ExitDoorType::kBombable);
  EXPECT_EQ(exit.door_type_1_, 2u);
  EXPECT_EQ(exit.door_type_2_, 0u);
  EXPECT_EQ(GetExitDoorType(exit), ExitDoorType::kBombable);

  SetExitDoorType(exit, ExitDoorType::kPalace);
  EXPECT_EQ(exit.door_type_1_, 0u);
  EXPECT_EQ(exit.door_type_2_, 2u);
  EXPECT_EQ(GetExitDoorType(exit), ExitDoorType::kPalace);

  // Non-1 nonzero normal door bytes preserve Bombable classification without
  // mutating the exit record before explicit selection.
  exit.door_type_1_ = 0x1234u;
  exit.door_type_2_ = 0u;
  EXPECT_EQ(GetExitDoorType(exit), ExitDoorType::kBombable);

  SetExitDoorType(exit, ExitDoorType::kNone);
  EXPECT_EQ(exit.door_type_1_, 0u);
  EXPECT_EQ(exit.door_type_2_, 0u);
  EXPECT_EQ(GetExitDoorType(exit), ExitDoorType::kNone);
}

TEST(ZscreamParityTest, DungeonEntrancesPanelClickVsDoubleClick) {
  ImGuiContext* previous = ImGui::GetCurrentContext();
  ImGuiContext* context = ImGui::CreateContext();
  const absl::Cleanup restore = [&] {
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
    gui::WidgetIdRegistry::Instance().Clear();
  };

  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(720.0f, 640.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.MouseDoubleClickTime = 0.30f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  std::array<zelda3::RoomEntrance, zelda3::kNumDungeonEntranceSlots>
      entrances{};
  std::array<zelda3::DungeonSpawnPoint, zelda3::kNumDungeonSpawnPoints>
      spawn_points{};
  for (int i = 0; i < zelda3::kNumDungeonSpawnPoints; ++i) {
    spawn_points[i].entrance_id = static_cast<uint16_t>(i);
    entrances[i].entrance_id_ = static_cast<uint16_t>(i);
    entrances[i].room_ = static_cast<uint16_t>(0x10 + i);
  }
  const int target_slot = zelda3::kNumDungeonSpawnPoints + 1;
  entrances[zelda3::kNumDungeonSpawnPoints].entrance_id_ = 0x00;
  entrances[zelda3::kNumDungeonSpawnPoints].room_ = 0x20;
  entrances[target_slot].entrance_id_ = 0x01;
  entrances[target_slot].room_ = 0x21;
  entrances[target_slot].floor_ = 0xFF;
  entrances[target_slot].ladder_bg_ = 0x10;
  entrances[target_slot].door_ = 0x01;
  entrances[target_slot].scrolling_ = 0x22;

  auto step_frame = [&](DungeonEntrancesPanel& panel) {
    gui::WidgetIdRegistry::Instance().BeginFrame();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(720.0f, 640.0f));
    bool open = true;
    if (ImGui::Begin("ZscreamParityEntrances", &open)) {
      panel.Draw(&open);
    }
    ImGui::End();
    ImGui::Render();
    gui::WidgetIdRegistry::Instance().EndFrame();
  };

  auto find_target_center = [&]() -> std::optional<ImVec2> {
    const auto matches = gui::WidgetIdRegistry::Instance().FindWidgets(
        absl::StrFormat("*selectable:entrance_%03X", target_slot));
    if (matches.empty()) {
      return std::nullopt;
    }
    const auto info =
        gui::WidgetIdRegistry::Instance().GetWidgetInfo(matches[0]);
    if (!info || !info->bounds.valid) {
      return std::nullopt;
    }
    return ImVec2((info->bounds.min_x + info->bounds.max_x) * 0.5f,
                  (info->bounds.min_y + info->bounds.max_y) * 0.5f);
  };

  // Part A: without SetOnEntranceOpenRoom, single-click invokes legacy
  // on_entrance_selected_ callback (backward-compatible default).
  {
    int current_id = zelda3::kNumDungeonSpawnPoints;
    std::vector<int> legacy_selected;
    DungeonEntrancesPanel panel(
        &entrances, &spawn_points, &current_id,
        [&](int slot) { legacy_selected.push_back(slot); });

    step_frame(panel);
    const auto center = find_target_center();
    ASSERT_TRUE(center.has_value());

    io.AddMousePosEvent(center->x, center->y);
    step_frame(panel);
    io.AddMouseButtonEvent(0, true);
    step_frame(panel);
    io.AddMouseButtonEvent(0, false);
    step_frame(panel);

    EXPECT_EQ(current_id, target_slot);
    ASSERT_EQ(legacy_selected.size(), 1u);
    EXPECT_EQ(legacy_selected[0], target_slot);
  }

  // Part B: with SetOnEntranceOpenRoom wired, single-click selects in-place
  // without opening the room; double-click opens the room.
  {
    int current_id = zelda3::kNumDungeonSpawnPoints;
    std::vector<int> legacy_selected;
    std::vector<int> opened_rooms;
    DungeonEntrancesPanel panel(
        &entrances, &spawn_points, &current_id,
        [&](int slot) { legacy_selected.push_back(slot); });
    panel.SetOnEntranceOpenRoom(
        [&](int slot) { opened_rooms.push_back(slot); });

    gui::WidgetIdRegistry::Instance().Clear();
    io.AddMousePosEvent(-100.0f, -100.0f);
    step_frame(panel);
    // Advance frames past double-click window before clicking cleanly.
    io.DeltaTime = 0.5f;
    step_frame(panel);
    io.DeltaTime = 1.0f / 60.0f;

    const auto center = find_target_center();
    ASSERT_TRUE(center.has_value());

    // First click: selects only.
    io.AddMousePosEvent(center->x, center->y);
    step_frame(panel);
    io.AddMouseButtonEvent(0, true);
    step_frame(panel);
    io.AddMouseButtonEvent(0, false);
    step_frame(panel);

    EXPECT_EQ(current_id, target_slot);
    EXPECT_TRUE(legacy_selected.empty());
    EXPECT_TRUE(opened_rooms.empty());

    // Second click within double-click window: opens destination room.
    io.AddMouseButtonEvent(0, true);
    step_frame(panel);
    io.AddMouseButtonEvent(0, false);
    step_frame(panel);

    EXPECT_EQ(current_id, target_slot);
    EXPECT_TRUE(legacy_selected.empty());
    ASSERT_EQ(opened_rooms.size(), 1u);
    EXPECT_EQ(opened_rooms[0], target_slot);

    // Raw Layer/Door/Scroll fields remain discoverable for the selected slot.
    EXPECT_FALSE(gui::WidgetIdRegistry::Instance()
                     .FindWidgets("*input:RegularLayerByte")
                     .empty());
    EXPECT_FALSE(gui::WidgetIdRegistry::Instance()
                     .FindWidgets("*input:RegularDoorByte")
                     .empty());
    EXPECT_FALSE(gui::WidgetIdRegistry::Instance()
                     .FindWidgets("*input:RegularScrollByte")
                     .empty());
  }
}

}  // namespace
}  // namespace yaze::editor
