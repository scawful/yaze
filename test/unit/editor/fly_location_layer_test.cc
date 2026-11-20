#include "app/editor/overworld/entity/fly_location_layer.h"

#include "app/editor/overworld/entity/overworld_entity_labels.h"
#include "gtest/gtest.h"
#include "zelda3/common.h"
#include "zelda3/resource_labels.h"

namespace yaze::editor {
namespace {

TEST(FlyLocationLayerTest, MarkerUsesMapOriginInsideTheMap) {
  const OverworldCanvasLayout unified(OverworldCanvasLayoutMode::kUnified);
  zelda3::FlyLocation dark;
  dark.world = 1;
  dark.pin_index = 0;
  dark.map_id = 0x63;
  dark.x = OverworldCanvasLayout::GridX(0x63) * kOverworldMapSizePx + 80;
  dark.y = OverworldCanvasLayout::GridY(0x63) * kOverworldMapSizePx + 96;

  const FlyMarkerPoint placed = FlyMarkerCanvasPoint(unified, dark, 0);
  const ImVec2 origin = unified.MapOrigin(dark.map_id);
  EXPECT_TRUE(placed.visible);
  EXPECT_EQ(placed.x, static_cast<int>(origin.x) + 80);
  EXPECT_EQ(placed.y, static_cast<int>(origin.y) + 96);
  // Unified Dark World sits below the light-world block, so the canvas point
  // is not the raw world coordinate.
  EXPECT_NE(placed.y, dark.y);

  const OverworldCanvasLayout single(OverworldCanvasLayoutMode::kSingleWorld);
  EXPECT_FALSE(FlyMarkerCanvasPoint(single, dark, 0).visible);
  const FlyMarkerPoint same_world = FlyMarkerCanvasPoint(single, dark, 1);
  EXPECT_TRUE(same_world.visible);
  EXPECT_EQ(same_world.x, dark.x);
  EXPECT_EQ(same_world.y, dark.y);

  const OverworldCanvasLayout unified_without_dark(
      OverworldCanvasLayoutMode::kUnified,
      OverworldWorldVisibility::FromMask(
          OverworldWorldVisibility::kLightBit |
          OverworldWorldVisibility::kSpecialBit));
  EXPECT_FALSE(FlyMarkerCanvasPoint(unified_without_dark, dark, 0).visible);
}

TEST(FlyLocationLayerTest, LabelUsesOneBasedPin) {
  zelda3::FlyLocation location;
  location.pin_index = 2;
  location.label = "Zora Quay";
  EXPECT_EQ(FormatFlyLocationLabel(location), "Fly 3: Zora Quay");
  location.label.clear();
  EXPECT_EQ(FormatFlyLocationLabel(location), "Fly 3");
}

TEST(OverworldEntityLabelTest, EntranceUsesVanillaNameAndProjectOverride) {
  EXPECT_EQ(OverworldEntranceDisplayName(0), zelda3::kEntranceNames[0]);

  auto& labels = zelda3::GetResourceLabels();
  const auto previous = labels.SnapshotState();
  zelda3::ResourceLabelProvider::ProjectLabels storage;
  labels.SetProjectLabels(&storage);
  labels.SetProjectLabel(zelda3::ResourceType::kEntrance, 4, "Castle Gate");
  EXPECT_EQ(OverworldEntranceDisplayName(4), "Castle Gate");
  labels.RestoreState(previous);
  EXPECT_EQ(OverworldEntranceDisplayName(4), zelda3::kEntranceNames[4]);
}

TEST(OverworldEntityLabelTest, ExitNameRequiresARealRoomName) {
  const auto& rooms = zelda3::Zelda3Labels::GetRoomNames();
  ASSERT_FALSE(rooms.empty());
  int named = -1;
  for (int i = 0; i < static_cast<int>(rooms.size()); ++i) {
    if (!rooms[i].empty()) {
      named = i;
      break;
    }
  }
  ASSERT_GE(named, 0);
  const auto name = OverworldExitDisplayName(named);
  ASSERT_TRUE(name.has_value());
  EXPECT_EQ(*name, rooms[named]);
  EXPECT_FALSE(OverworldExitDisplayName(0x7FFF).has_value());
}

}  // namespace
}  // namespace yaze::editor
