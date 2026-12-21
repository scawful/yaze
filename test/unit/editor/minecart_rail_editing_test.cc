#include "app/editor/dungeon/ui/minecart/minecart_node_tool.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/dungeon/inspectors/minecart_leg_choice.h"
#include "app/editor/dungeon/inspectors/minecart_ore_wagon.h"
#include "app/editor/dungeon/inspectors/minecart_recall_check.h"
#include "app/editor/dungeon/inspectors/minecart_return_preview.h"
#include "app/editor/dungeon/inspectors/minecart_return_source.h"
#include "app/editor/dungeon/inspectors/minecart_ride_inspector.h"
#include "app/editor/dungeon/inspectors/minecart_rubble_preview.h"
#include "app/editor/dungeon/inspectors/minecart_stop_placement.h"
#include "app/editor/dungeon/ui/window/minecart_track_editor_panel.h"
#include "core/project.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/minecart_edit_ops.h"
#include "zelda3/dungeon/room.h"

namespace yaze::editor {
TEST(MinecartRecallTest, HeaderTagFollowsBothWorkingSlots) {
  Rom rom;
  for (int id : {0xd7, 0xd8, 0x87, 0x99, 0xd9}) {
    zelda3::Room room(id, &rom);
    const bool circuit = id == 0xd7 || id == 0xd8;
    using Tag = zelda3::TagKey;
    room.SetTag1Direct(Tag::Holes_7);
    room.SetTag2Direct(Tag::Nothing);
    EXPECT_FALSE(minecart_recall::MissingRecallTag(room));
    room.SetTag1Direct(Tag::Holes_6);
    EXPECT_EQ(minecart_recall::MissingRecallTag(room), circuit);
    room.SetTag2Direct(Tag::Holes_7);
    EXPECT_FALSE(minecart_recall::MissingRecallTag(room));
    room.SetTag2Direct(Tag::Nothing);
    EXPECT_EQ(minecart_recall::MissingRecallTag(room), circuit);
    room.SetTag1Direct(Tag::Holes_7);
    EXPECT_FALSE(minecart_recall::MissingRecallTag(room));
  }
}

TEST(MinecartRecallTest, NorthDepartureAndMatchingCartAreIndependent) {
  const auto& post = minecart_recall::kPosts[0];
  zelda3::MinecartRoomRouteView room;
  room.room_id = 0xd7;
  zelda3::MinecartDockInfo cart;
  cart.route_id = 18;
  room.docks.push_back(cart);
  room.custom_collision.SetOverride(40 * 64 + 42, 0xb7);
  const auto inspect = [&] {
    return minecart_recall::Inspect(room, post);
  };
  EXPECT_FALSE(inspect().matching_cart);
  EXPECT_FALSE(inspect().solid_post_override);
  EXPECT_FALSE(inspect().matching_stop);
  cart.route_id = 13;
  cart.layer = 1;
  room.docks.push_back(cart);
  EXPECT_TRUE(inspect().matching_cart);
  EXPECT_FALSE(inspect().matching_stop);
  const int target = 42 * 64 + 34;
  room.rail_tiles_floor0[target] = 0xb7;
  EXPECT_FALSE(inspect().matching_stop);
  room.rail_tiles_floor0[target] = 0xb8;
  EXPECT_TRUE(inspect().matching_stop);
  room.custom_collision.SetOverride(target, 0x02);
  EXPECT_FALSE(inspect().matching_stop);
  room.custom_collision.SetOverride(target, 0);
  EXPECT_FALSE(inspect().matching_stop);
  room.custom_collision.ClearOverride(target);
  EXPECT_TRUE(inspect().matching_stop);
  EXPECT_TRUE(inspect().needs_review());
}

TEST(MinecartRecallTest, BothEastAndWestCallsAcceptOnePlacedCart) {
  zelda3::MinecartRoomRouteView room;
  room.room_id = 0xd8;
  for (const int route : {13, 16}) {
    zelda3::MinecartDockInfo cart;
    cart.route_id = route;
    room.docks.push_back(cart);
  }
  auto& map = room.custom_collision;
  for (const int i :
       {654, 655, 718, 719, 1074, 1075, 1138, 1139, 3254, 3255, 3318, 3319})
    map.SetOverride(i, 2);
  map.SetOverride(910, 0xb9);
  map.SetOverride(948, 0xba);
  map.SetOverride(3512, 0xba);
  for (const auto& post : minecart_recall::kPosts) {
    if (post.room != room.room_id)
      continue;
    EXPECT_FALSE(minecart_recall::Inspect(room, post).needs_review());
    const int corner = (post.y + 1) * 64 + post.x + 1;
    map.SetOverride(corner, 0);
    EXPECT_TRUE(minecart_recall::Inspect(room, post).needs_review());
    map.SetOverride(corner, 2);
    EXPECT_FALSE(minecart_recall::Inspect(room, post).needs_review());
  }
}

TEST(MinecartStopPlacementTest, PreviewTracksBothWheelsAndRejectsReusedSlots) {
  using namespace zelda3;
  MinecartRoomInput input;
  input.room_id = 0x99;
  input.objects.emplace_back(0x5A, 46, 32, 7, 0);
  for (int x : {45, 47}) {
    input.objects.emplace_back(kMinecartLooseRubbleObjectId, x, 36,
                               kMinecartLooseRubbleSubtype, 0);
  }
  input.custom_collision.SetOverride(46 * 64 + 46, 0xB8);
  input.custom_collision.SetOverride(32 * 64 + 46, 0xB7);
  MinecartRideInspectorState state;
  ReplaceRideNetwork(state, BuildMinecartNetworkModel({input}));
  MinecartRideTraceOptions opts;
  opts.start_room_id = 0x99;
  opts.start_tile_x = 46;
  opts.start_tile_y = 46;
  opts.start_dir = kMinecartDirNorth;
  opts.route_id = 10;
  auto ride = [&] {
    opts.rubble_states = state.preview_rubble_states;
    return TraceMinecartRide(*state.network, opts);
  };
  for (size_t i : {1, 2}) {
    auto blocked = ride();
    ASSERT_TRUE(blocked.blocking_rubble);
    EXPECT_EQ(blocked.blocking_rubble->object_index, i);
    EXPECT_EQ(blocked.end_tile_x, 46);
    EXPECT_EQ(blocked.end_tile_y, 38);
    state.preview_rubble_states[{0x99, i}] = RubbleSimState::kCleared;
  }
  EXPECT_EQ(ride().outcome, MinecartRideOutcome::kReachedDock);
  state.preview_rubble_states.clear();
  EXPECT_EQ(ride().outcome, MinecartRideOutcome::kBlockedByRubble);

  state.preview_rubble_states[{0x99, 1}] = RubbleSimState::kCracked;
  state.preview_rubble_states[{0x99, 2}] = RubbleSimState::kCleared;
  state.active_trace = ride();
  state.auto_selection_token = 42;
  state.has_switch_branches = true;
  input.objects[2].x_ = 49;
  ReplaceRideNetwork(state, BuildMinecartNetworkModel({input}));
  EXPECT_FALSE(state.active_trace);
  EXPECT_FALSE(state.has_switch_branches);
  EXPECT_EQ(state.auto_selection_token, 0);
  ASSERT_EQ(state.preview_rubble_states.size(), 1u);
  EXPECT_EQ(state.preview_rubble_states.at({0x99, 1}),
            RubbleSimState::kCracked);
  input.objects[2].x_ = 47;
  ReplaceRideNetwork(state, BuildMinecartNetworkModel({input}));
  EXPECT_EQ(state.preview_rubble_states.count({0x99, 2}), 0u);
  auto stale = BuildMinecartNetworkModel({input});
  auto& rocks = stale.rooms.at(0x99).roadblocks;
  ASSERT_EQ(rocks.size(), 2u);
  rocks.front().is_registered_rubble = false;
  ReplaceRideNetwork(state, std::move(stale));
  EXPECT_TRUE(state.preview_rubble_states.empty());
  state.preview_rubble_states[{0x99, 2}] = RubbleSimState::kCleared;
  ReplaceRideNetwork(state, MinecartNetworkModel{});
  EXPECT_TRUE(state.preview_rubble_states.empty());
}

TEST(MinecartStopPlacementTest, LinkChecksSourceRecordAndUniqueOppositePeer) {
  MinecartRideInspectorState state;
  std::vector<zelda3::Sprite> sprites{{0xB0, 22, 13, 2, 0},
                                      {0xAF, 24, 17, 2, 0}};
  state.link_lever_mode = true;
  state.link_source_room_id = 0x87;
  state.link_source_sprite_index = 1;
  state.link_source_record = state.LinkRecord(sprites[1]);
  EXPECT_TRUE(state.LinkSourceMatches(0x87, sprites));
  EXPECT_FALSE(state.LinkSourceMatches(0x88, sprites));
  EXPECT_EQ(state.LinkPeerChannel(0x87, sprites, 45, 27), 2);
  EXPECT_FALSE(state.LinkPeerChannel(0x87, sprites, 48, 34));
  EXPECT_FALSE(state.LinkPeerChannel(0x87, sprites, -1, 26));
  auto moved = sprites;
  moved[1].set_x(23);
  EXPECT_FALSE(state.LinkSourceMatches(0x87, moved));
  std::swap(moved[0], moved[1]);
  EXPECT_FALSE(state.LinkSourceMatches(0x87, moved));
  moved.pop_back();
  EXPECT_FALSE(state.LinkSourceMatches(0x87, moved));
  auto stacked = sprites;
  stacked.emplace_back(0xB0, 22, 13, 3, 1);
  EXPECT_FALSE(state.LinkPeerChannel(0x87, stacked, 44, 26));
  state.link_source_sprite_index = 0;
  state.link_source_record = state.LinkRecord(sprites[0]);
  EXPECT_EQ(state.LinkPeerChannel(0x87, sprites, 48, 34), 2);
  EXPECT_FALSE(state.LinkPeerChannel(0xD7, sprites, 48, 34));
  EXPECT_FALSE(state.LinkPeerChannel(0xD9, sprites, 48, 34));
  sprites[0].set_deleted(true);
  EXPECT_FALSE(state.LinkSourceMatches(0x87, sprites));
}

TEST(MinecartStopPlacementTest, MoveRequiresCurrentRoomAndHighlightedRail) {
  MinecartRideInspectorState state;
  const std::vector<zelda3::MinecartDockCandidate> cells{
      {50, 18, 0xB7, true}, {48, 48, 0xBA, false}, {62, 62, 0xB8, false}};
  state.move_dock_room = 0x77;
  EXPECT_FALSE(state.ReturnDockTarget(0x77, 48, 48, cells));
  state.move_return_dock_mode = true;
  EXPECT_FALSE(state.ReturnDockTarget(0x77, 50, 19, cells));
  EXPECT_FALSE(state.ReturnDockTarget(0x77, 46, 48, cells));
  EXPECT_FALSE(state.ReturnDockTarget(0x87, 48, 48, cells));
  EXPECT_FALSE(state.ReturnDockTarget(0x77, 64, 63, cells));
  EXPECT_FALSE(state.ReturnDockTarget(0x77, 48, 48, {}));
  for (int y : {48, 49})
    for (int x : {48, 49})
      EXPECT_EQ(state.ReturnDockTarget(0x77, x, y, cells), 0xBA);
  EXPECT_EQ(state.ReturnDockTarget(0x77, 63, 63, cells), 0xB8);
  state.move_dock_stop_tile = 0xB9;
  EXPECT_EQ(state.ReturnDockTarget(0x77, 49, 48, cells), 0xB9);
  EXPECT_FALSE(state.ReturnDockTarget(0x77, 46, 48, cells));
  state.move_dock_stop_tile = 0x01;
  EXPECT_FALSE(state.ReturnDockTarget(0x77, 49, 48, cells));
}

TEST(MinecartStopPlacementTest, ReturnCanGoStraightAgainAfterSteeringHome) {
  using namespace zelda3;
  MinecartRideTraceResult trace;
  MinecartRideStep junction;
  junction.room_id = 0x87;
  junction.tile_x = 44;
  junction.tile_y = 48;
  junction.dir = kMinecartDirWest;
  junction.rail_tile = 0xBC;
  trace.steps.push_back(junction);
  EXPECT_TRUE(RideHasExit(junction, kMinecartDirWest));
  EXPECT_TRUE(RideHasExit(junction, kMinecartDirNorth));
  EXPECT_FALSE(RideHasExit(junction, kMinecartDirSouth));
  EXPECT_FALSE(RideHasExit(junction, kMinecartDirEast));
  trace.end_dir = kMinecartDirNorth;
  MinecartRideTraceOptions blocked;
  KeepRideTurn(trace, blocked);
  EXPECT_EQ(blocked.turn_room, 0x87);
  EXPECT_EQ(blocked.turn_x, 44);
  EXPECT_EQ(blocked.turn_y, 48);
  EXPECT_EQ(blocked.turn_dir, kMinecartDirNorth);
  MinecartRideStep next;
  next.dir = kMinecartDirNorth;
  trace.steps.push_back(next);
  trace.end_dir = kMinecartDirEast;
  MinecartRideTraceOptions cleared;
  KeepRideTurn(trace, cleared);
  EXPECT_EQ(cleared.turn_dir, kMinecartDirNorth);
  trace.steps.back().dir = kMinecartDirWest;
  MinecartRideTraceOptions reset;
  KeepRideTurn(trace, reset);
  EXPECT_EQ(reset.turn_room, -1);
  EXPECT_EQ(reset.turn_dir, kMinecartDirNone);
  junction.dir = kMinecartDirSouth;
  EXPECT_TRUE(RideHasExit(junction, kMinecartDirEast));
  EXPECT_TRUE(RideHasExit(junction, kMinecartDirWest));
  EXPECT_FALSE(RideHasExit(junction, kMinecartDirNorth));
  EXPECT_FALSE(RideHasExit(junction, kMinecartDirSouth));
}

TEST(MinecartStopPlacementTest, YardReturnUsesExactCellAndWestCart) {
  zelda3::MinecartNetworkModel net;
  auto& room = net.rooms[0x77];
  room.room_id = 0x77;
  room.rail_tiles_floor0[19 * 64 + 50] = 0xB7;
  room.rail_tiles_floor0[19 * 64 + 51] = 0xB7;
  zelda3::MinecartRideTraceResult tr;
  tr.outcome = zelda3::MinecartRideOutcome::kReachedDock;
  tr.end_room_id = 0x77;
  tr.end_tile_y = 19;
  tr.end_tile_x = 50;
  auto hint = [&] {
    return MinecartYardReturnHint(net, 3, tr);
  };
  EXPECT_EQ(MinecartYardReturnHint(net, 4, tr), nullptr);
  EXPECT_NE(MinecartYardReturnHint(net, 2, tr), nullptr);
  EXPECT_STREQ(hint(),
               "This stop is 8 px west of the yard restore point. "
               "Return preview assumes a cart.");
  tr.end_tile_x = 51;
  const char* absent = hint();
  ASSERT_NE(absent, nullptr);
  zelda3::MinecartDockInfo west;
  west.room_id = 0x77;
  west.tile_x = 16;
  west.tile_y = 22;
  west.route_id = 2;
  west.layer = 0;
  room.docks.push_back(west);
  EXPECT_STREQ(hint(), absent);
  room.docks.front().route_id = 3;
  room.docks.front().layer = 1;
  EXPECT_STREQ(hint(), absent);
  room.docks.front().layer = 0;
  EXPECT_STREQ(hint(),
               "Yard restore coordinates match. Return preview "
               "assumes a cart.");
  tr.end_tile_x = 50;
  EXPECT_STREQ(hint(),
               "This stop is 8 px west of the yard restore point. "
               "Return preview assumes a cart.");
  tr.end_floor = 1;
  EXPECT_EQ(hint(), nullptr);
  tr.end_floor = 0;
  tr.outcome = zelda3::MinecartRideOutcome::kWrongFacingStop;
  EXPECT_EQ(hint(), nullptr);
  tr.outcome = zelda3::MinecartRideOutcome::kReachedDock;
  room.rail_tiles_floor0[19 * 64 + 50] = 0xB1;
  EXPECT_EQ(hint(), nullptr);
}

TEST(MinecartStopPlacementTest, RubbleRecoveryRequiresTheRightCartInTheRoom) {
  zelda3::MinecartNetworkModel net;
  zelda3::MinecartRideTraceResult ride;
  ride.end_room_id = 0x99;
  ride.outcome = zelda3::MinecartRideOutcome::kBlockedByRubble;
  auto& rock = ride.blocking_rubble.emplace();
  rock.room_id = 0x99;
  rock.is_registered_rubble = true;
  auto hint = [&] {
    return GoronRubbleReturnHint(true, 10, net, ride);
  };
  EXPECT_EQ(hint(), nullptr);
  auto& room = net.rooms[0x99];
  room.room_id = 0x99;
  auto& dock = room.docks.emplace_back();
  dock.room_id = 0x99;
  dock.route_id = 19;
  EXPECT_STREQ(hint(),
               "No Route 10 cart placed here to restore the rubble stop.");
  dock.route_id = 10;
  dock.tile_x = 46;
  dock.tile_y = 44;
  dock.layer = 1;
  ASSERT_NE(hint(), nullptr);
  EXPECT_NE(std::string(hint()).find("nearby cart"), std::string::npos);
  EXPECT_EQ(GoronRubbleReturnHint(false, 10, net, ride), nullptr);
  EXPECT_EQ(GoronRubbleReturnHint(true, 19, net, ride), nullptr);
  rock.is_registered_rubble = false;
  EXPECT_EQ(hint(), nullptr);
  rock.is_registered_rubble = true;
  ride.outcome = zelda3::MinecartRideOutcome::kReachedDock;
  EXPECT_EQ(hint(), nullptr);
}

TEST(MinecartStopPlacementTest, EmberWarningFollowsBerthBounds) {
  EXPECT_TRUE(InGoronBerthHeatZone(true, 0x99, 42, 48));
  EXPECT_TRUE(InGoronBerthHeatZone(true, 0x99, 46, 46));
  EXPECT_TRUE(InGoronBerthHeatZone(true, 0x99, 53, 53));
  EXPECT_FALSE(InGoronBerthHeatZone(true, 0x99, 46, 44));
  EXPECT_FALSE(InGoronBerthHeatZone(true, 0x99, 54, 53));
  EXPECT_FALSE(InGoronBerthHeatZone(true, 0x99, 53, 54));
  EXPECT_FALSE(InGoronBerthHeatZone(true, 0x99, 41, 48));
  EXPECT_FALSE(InGoronBerthHeatZone(true, 0x89, 42, 48));
  EXPECT_FALSE(InGoronBerthHeatZone(false, 0x99, 42, 48));
}

TEST(MinecartStopPlacementTest, OreWagonTracksChockAcrossPlacementEdits) {
  EXPECT_TRUE(IsOreWagonBerth(true, 0x99, 19));
  EXPECT_FALSE(IsOreWagonBerth(true, 0x99, 10));
  EXPECT_FALSE(IsOreWagonBerth(true, 0x89, 19));
  EXPECT_FALSE(IsOreWagonBerth(false, 0x99, 19));
  EXPECT_EQ(BerthDeparture(true, zelda3::kMinecartDirEast),
            zelda3::kMinecartDirWest);
  EXPECT_EQ(BerthDeparture(true, zelda3::kMinecartDirNone),
            zelda3::kMinecartDirWest);
  EXPECT_EQ(BerthDeparture(false, zelda3::kMinecartDirEast),
            zelda3::kMinecartDirEast);
  std::vector<zelda3::Sprite> actors{
      {0xA3, 18, 24, 19, 0}, {0xB7, 19, 24, 4, 0}, {0xB7, 21, 24, 3, 0}};
  EXPECT_EQ(FindWagonWedge(actors, 0), WagonWedge::kSameFloor);
  actors[1].set_x(24);
  EXPECT_EQ(FindWagonWedge(actors, 0), WagonWedge::kSameFloor);
  EXPECT_EQ(FindWagonWedge(actors, 1), WagonWedge::kOtherFloor);
  actors.emplace_back(0xB7, 19, 24, 4, 1);
  EXPECT_EQ(FindWagonWedge(actors, 0), WagonWedge::kMultiple);
  actors[1].set_deleted(true);
  EXPECT_EQ(FindWagonWedge(actors, 0), WagonWedge::kOtherFloor);
  actors[3].set_deleted(true);
  EXPECT_EQ(FindWagonWedge(actors, 0), WagonWedge::kAbsent);
}

TEST(MinecartStopPlacementTest, ComparesExactRouteCellAndFloor) {
  zelda3::MinecartNetworkModel net;
  zelda3::MinecartRideTraceResult arrival;
  arrival.outcome = zelda3::MinecartRideOutcome::kReachedDock;
  arrival.end_room_id = 0x77;
  arrival.end_tile_x = 50;
  arrival.end_tile_y = 19;
  auto text = [&] {
    return MinecartStopPlacementText(net, 3, arrival);
  };
  EXPECT_STREQ(text(), "Cart placement unknown.");
  auto& room = net.rooms[0x77];
  room.room_id = 0x77;
  zelda3::MinecartDockInfo dock;
  dock.room_id = 0x77;
  dock.route_id = 2;
  dock.tile_x = 50;
  dock.tile_y = 18;
  room.docks.push_back(dock);
  EXPECT_STREQ(text(), "No matching cart placed in this room.");
  dock.route_id = 3;
  dock.layer = 1;
  room.docks.push_back(dock);
  EXPECT_STREQ(text(), "Same route placed only on another floor.");
  dock.layer = 0;
  room.docks.push_back(dock);
  EXPECT_STREQ(text(), "Same route placed elsewhere on this floor.");
  arrival.end_tile_y = 18;
  EXPECT_STREQ(text(), "Same route placed at this stop.");
  arrival.end_floor = 1;
  EXPECT_STREQ(text(), "Same route placed at this stop.");
  EXPECT_STREQ(MinecartStopPlacementText(net, -1, arrival),
               "Cart placement unknown.");
}

class DungeonEditorV2MinecartRailEditingTestPeer {
 public:
  static zelda3::Room& Bind(DungeonEditorV2& editor,
                            MinecartTrackEditorPanel& panel, Rom& rom,
                            int room_id) {
    editor.minecart_track_editor_panel_ = &panel;
    panel.SetRooms(&editor.rooms_);
    auto& room = editor.rooms_[room_id];
    room = zelda3::Room(room_id, &rom);
    room.LoadObjects();
    room.LoadSprites();
    room.SetLoaded(true);
    return room;
  }
  static void Detach(DungeonEditorV2& editor) {
    editor.minecart_track_editor_panel_ = nullptr;
  }
  static absl::Status PlaceNode(DungeonEditorV2& editor, int room_id, int x,
                                int y, const MinecartNodeBrush& brush) {
    return editor.PlaceMinecartNode(room_id, x, y, brush);
  }
  static absl::Status ApplyRailStroke(DungeonEditorV2& editor, int room_id,
                                      const zelda3::RailStrokePlan& plan) {
    return editor.ApplyMinecartRailStroke(room_id, plan);
  }
  static absl::Status ApplySwitchChannel(DungeonEditorV2& editor, int room_id,
                                         size_t sprite_index, int new_ch) {
    return editor.ApplyMinecartSwitchChannel(room_id, sprite_index, new_ch);
  }
  static size_t UndoCount(const DungeonEditorV2& editor) {
    return editor.undo_manager_.UndoStackSize();
  }
};

namespace {

class MinecartRailEditingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    imgui_ = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());

    // Initialize valid unshared sprite stream for room 0x99.
    constexpr int spr_table = 0x048000;
    constexpr int spr_empty = 0x049000;
    constexpr int spr_target = 0x049100;
    constexpr int spr_next = 0x049300;
    ASSERT_TRUE(rom_.WriteWord(zelda3::kRoomsSpritePointer,
                               PcToSnes(spr_table) & 0xFFFF)
                    .ok());
    for (int id = 0; id < zelda3::kNumberOfRooms; ++id) {
      ASSERT_TRUE(
          rom_.WriteWord(spr_table + id * 2, PcToSnes(spr_empty) & 0xFFFF)
              .ok());
    }
    ASSERT_TRUE(
        rom_.WriteWord(spr_table + 0x99 * 2, PcToSnes(spr_target) & 0xFFFF)
            .ok());
    ASSERT_TRUE(
        rom_.WriteWord(spr_table + 0x9A * 2, PcToSnes(spr_next) & 0xFFFF).ok());
    ASSERT_TRUE(rom_.WriteByte(spr_empty, 0x00).ok());
    ASSERT_TRUE(rom_.WriteByte(spr_empty + 1, 0xFF).ok());
    ASSERT_TRUE(rom_.WriteByte(spr_target, 0x00).ok());
    ASSERT_TRUE(rom_.WriteByte(spr_target + 1, 0xFF).ok());
    ASSERT_TRUE(rom_.WriteByte(spr_next, 0x00).ok());
    ASSERT_TRUE(rom_.WriteByte(spr_next + 1, 0xFF).ok());
    // Route 10 home in $89 at (14,34) in 8px units. Test cold lookup.
    constexpr int spr_home = 0x049080;
    ASSERT_TRUE(
        rom_.WriteWord(spr_table + 0x89 * 2, PcToSnes(spr_home) & 0xFFFF).ok());
    ASSERT_TRUE(rom_.WriteVector(spr_home, {0, 0x31, 0x47, 0xA3, 0xFF}).ok());

    // Initialize valid unshared object stream for room 0x99.
    constexpr int obj_table = 0x070000;
    constexpr int obj_empty = 0x060000;
    constexpr int obj_target = 0x060100;
    constexpr int obj_next = 0x060400;
    ASSERT_TRUE(
        rom_.WriteLong(zelda3::kRoomObjectPointer, PcToSnes(obj_table)).ok());
    for (int id = 0; id < zelda3::kNumberOfRooms; ++id) {
      ASSERT_TRUE(rom_.WriteLong(obj_table + id * 3, PcToSnes(obj_empty)).ok());
    }
    ASSERT_TRUE(
        rom_.WriteLong(obj_table + 0x99 * 3, PcToSnes(obj_target)).ok());
    ASSERT_TRUE(rom_.WriteLong(obj_table + 0x9A * 3, PcToSnes(obj_next)).ok());
    for (int addr : {obj_empty, obj_target, obj_next}) {
      ASSERT_TRUE(rom_.WriteVector(addr, {0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
                                          0xF0, 0xFF, 0xFF, 0xFF})
                      .ok());
    }

    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    root_ = std::filesystem::temp_directory_path() /
            absl::StrFormat("yaze_rail_edit_test_%lld",
                            static_cast<long long>(stamp));
    source_ = root_ / "Sprites/Objects/data/minecart_tracks.asm";
    std::filesystem::create_directories(source_.parent_path());
    {
      std::ofstream sf(source_, std::ios::binary | std::ios::trunc);
      // Track 10 active in 0x89; track 19 active in 0x99 (home).
      sf << ".TrackStartingRooms\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0089, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0099\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << ".TrackStartingX\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $1270, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $1320\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << ".TrackStartingY\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $1110, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $1380\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
    }
    original_source_ = ReadSource();
    project_.name = "Minecart Rail Editing Test";
    project_.filepath = (root_ / "project.yaze").string();
    project_.code_folder = (root_ / "Core").string();
    std::ofstream(project_.filepath) << "name=Minecart Rail Editing Test\n";
    ASSERT_TRUE(project_.hack_manifest
                    .LoadFromString(R"json({
      "manifest_version":3,
      "minecart_tracks":{"source":{"format":"yaze-minecart-track-table",
      "version":1,"path":"Sprites/Objects/data/minecart_tracks.asm"}}
    })json")
                    .ok());
    ASSERT_TRUE(panel_.SetProject(&project_).ok());
    ASSERT_TRUE(panel_.ReloadTracks().ok());
    editor_ = std::make_unique<DungeonEditorV2>(&rom_);
    room_ = &DungeonEditorV2MinecartRailEditingTestPeer::Bind(*editor_, panel_,
                                                              rom_, 0x99);
  }

  void TearDown() override {
    if (editor_) {
      DungeonEditorV2MinecartRailEditingTestPeer::Detach(*editor_);
    }
    editor_.reset();
    ImGui::DestroyContext(imgui_);
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  std::string ReadSource() const {
    std::ifstream stream(source_);
    return std::string(std::istreambuf_iterator<char>(stream), {});
  }

  ImGuiContext* imgui_ = nullptr;
  Rom rom_;
  project::YazeProject project_;
  MinecartTrackEditorPanel panel_;
  std::unique_ptr<DungeonEditorV2> editor_;
  zelda3::Room* room_ = nullptr;
  std::filesystem::path root_, source_;
  std::string original_source_;
};

TEST_F(MinecartRailEditingTest, ReturnFollowsPreviewThroughNorthTurn) {
  auto& objects = room_->GetTileObjects();
  objects.clear();
  objects.emplace_back(0x59, 42, 48, 1, 0);
  objects.emplace_back(0x5A, 46, 36, 5, 0);
  room_->GetSprites() = {{0xA3, 21, 24, 10, 0}};
  auto& collision = room_->custom_collision();
  collision.SetOverride(3114, 0xB9);
  collision.SetOverride(3118, 0xB5);
  MinecartRideInspectorState state;
  state.move_return_dock_mode = true;
  state.move_dock_room = 0x99;
  state.move_dock_route_id = 10;
  state.move_dock_source_x = 42;
  state.move_dock_source_y = 48;
  const auto network = zelda3::BuildMinecartNetworkModel(
      {zelda3::BuildMinecartRoomInputFromRoom(*room_)});
  zelda3::MinecartRideTraceOptions opts;
  opts.start_room_id = 0x99;
  opts.start_tile_x = 42;
  opts.start_tile_y = 48;
  opts.route_id = 10;
  state.active_trace = zelda3::TraceMinecartRide(network, opts);
  auto target = [&](int y) {
    const auto cells = PreviewReturnCells(state, *room_);
    return state.ReturnDockTarget(0x99, 46, y, cells);
  };
  EXPECT_FALSE(target(48));
  EXPECT_EQ(target(46), 0xB8);
  EXPECT_EQ(target(44), 0xB8);
  state.move_dock_stop_tile = 0xB7;
  EXPECT_EQ(target(44), 0xB7);
  state.move_dock_stop_tile = 0;
  ASSERT_FALSE(state.active_trace->steps.empty());
  state.active_trace->steps.front().room_id = 0x89;
  EXPECT_EQ(target(44), 0xB7);
  EXPECT_FALSE(collision.HasOverride(2862));
  EXPECT_EQ(collision.tiles[3118], 0xB5);
}

TEST_F(MinecartRailEditingTest, ArmingPinsReturnCartAndOneStartRow) {
  MinecartRideInspectorState state;
  auto& actors = room_->GetSprites();
  actors = {{0x84, 13, 9, 0, 0},
            {0x84, 21, 26, 0, 0},
            {0xA3, 21, 24, 10, 0},
            {0xA3, 18, 24, 19, 0}};
  room_->custom_collision().SetOverride(3114, 0xB9);
  room_->custom_collision().SetOverride(3108, 0xBA);
  auto tracks = panel_.GetBoundTracks();
  ASSERT_EQ(tracks.size(), 32u);
  for (const auto& row : tracks)
    state.starts.push_back({row.id, row.room_id, row.start_x, row.start_y});
  zelda3::MinecartRoomInput remote;
  remote.room_id = 0x89;
  remote.sprites.emplace_back(0xA3, 7, 17, 10, 0);
  auto refresh = [&] {
    state.network = zelda3::BuildMinecartNetworkModel(
        {zelda3::BuildMinecartRoomInputFromRoom(*room_), remote}, state.starts);
  };
  refresh();
  state.move_return_dock_mode = true;
  state.move_dock_room = 0x99;
  state.move_dock_source_x = 42;
  state.move_dock_source_y = 48;
  state.move_dock_route_id = 10;
  auto accepts = [&](std::optional<size_t> index) {
    return ReturnDockSourceMatches(state, *room_, index, tracks);
  };
  ASSERT_TRUE(accepts(2));
  // Same start row and selected return, but a changed remote home.
  remote.sprites.front().set_deleted(true);
  refresh();
  EXPECT_FALSE(accepts(2));
  remote.sprites.front().set_deleted(false);
  remote.sprites.emplace_back(0xA3, 7, 17, 10, 0);
  refresh();
  EXPECT_FALSE(accepts(2));
  remote.sprites.pop_back();
  remote.sprites.front() = zelda3::Sprite(0xA3, 8, 17, 10, 0);
  refresh();
  EXPECT_FALSE(accepts(2));
  remote.sprites.front() = zelda3::Sprite(0xA3, 7, 17, 10, 0);
  refresh();
  ASSERT_TRUE(accepts(2));
  EXPECT_FALSE(accepts(std::nullopt));
  EXPECT_FALSE(accepts(3));
  EXPECT_FALSE(accepts(actors.size()));
  tracks[19].start_x += 16;
  EXPECT_TRUE(accepts(2));
  const auto home = tracks[10];
  tracks[10].start_x += 16;
  EXPECT_FALSE(accepts(2));
  tracks[10] = home;
  tracks[10].room_id = 0;
  EXPECT_FALSE(accepts(2));
  tracks[10] = home;
  tracks.push_back(home);
  EXPECT_FALSE(accepts(2));
  tracks.pop_back();
  std::swap(actors[2], actors[3]);
  EXPECT_FALSE(accepts(2));
  EXPECT_FALSE(accepts(3));
  std::swap(actors[2], actors[3]);
  actors[2].set_deleted(true);
  EXPECT_FALSE(accepts(2));
  actors[2].set_deleted(false);
  room_->custom_collision().SetOverride(3114, 0xBA);
  EXPECT_FALSE(accepts(2));
  room_->custom_collision().SetOverride(3114, 0xB9);
  EXPECT_TRUE(accepts(2));
  tracks.clear();
  EXPECT_FALSE(accepts(2));
  EXPECT_EQ(DungeonEditorV2MinecartRailEditingTestPeer::UndoCount(*editor_),
            0u);
}

TEST_F(MinecartRailEditingTest, ReturnDockProtectsAuthoredRailAndStaleStops) {
  using Peer = DungeonEditorV2MinecartRailEditingTestPeer;
  auto& col = room_->custom_collision();
  room_->GetTileObjects().emplace_back(0x5A, 46, 44, 2, 0);
  const MinecartNodeBrush attach{MinecartNodeKind::kReturnDock, 10, 0xB9};
  constexpr int corner = 48 * 64 + 46;
  constexpr int source = 48 * 64 + 42;
  for (uint8_t value : {0x00, 0xB1, 0xB5, 0xB8, 0xD0}) {
    col.SetOverride(corner, value);
    EXPECT_FALSE(Peer::PlaceNode(*editor_, 0x99, 46, 48, attach).ok());
    EXPECT_TRUE(col.HasOverride(corner));
    EXPECT_EQ(col.tiles[corner], value);
    EXPECT_EQ(Peer::UndoCount(*editor_), 0u);
  }
  col.SetOverride(corner, 0xB5);
  col.SetOverride(source, 0xB9);
  ASSERT_TRUE(Peer::PlaceNode(*editor_, 0x99, 42, 48, attach).ok());
  MinecartNodeBrush move{MinecartNodeKind::kReturnDock, 10, 0xB8, 42, 48};
  move.expected_collision = col;
  const auto cells = zelda3::FindCandidateReturnDockCells(*room_, 10, 42, 48);
  auto offered = [&](int x, int y) {
    for (const auto& cell : cells)
      if (cell.tile_x == x && cell.tile_y == y)
        return true;
    return false;
  };
  EXPECT_TRUE(offered(42, 48));
  EXPECT_FALSE(offered(46, 48));
  EXPECT_TRUE(offered(46, 46));
  EXPECT_TRUE(offered(46, 44));
  EXPECT_FALSE(Peer::PlaceNode(*editor_, 0x99, 46, 48, move).ok());
  col.SetOverride(source, 0xBA);
  EXPECT_FALSE(Peer::PlaceNode(*editor_, 0x99, 46, 46, move).ok());
  EXPECT_EQ(col.tiles[source], 0xBA);
  EXPECT_EQ(Peer::UndoCount(*editor_), 1u);
  col.SetOverride(source, 0xB9);
  ASSERT_TRUE(Peer::PlaceNode(*editor_, 0x99, 46, 46, move).ok());
  move.source_x = 46;
  move.source_y = 46;
  move.expected_collision = col;
  ASSERT_TRUE(Peer::PlaceNode(*editor_, 0x99, 46, 44, move).ok());
  EXPECT_FALSE(col.HasOverride(source));
  EXPECT_FALSE(col.HasOverride(46 * 64 + 46));
  EXPECT_EQ(col.tiles[44 * 64 + 46], 0xB8);
  EXPECT_EQ(col.tiles[corner], 0xB5);
  EXPECT_EQ(ReadSource(), original_source_);
}

TEST_F(MinecartRailEditingTest, RemoteHomePrefersAuthoredCartOverColdRoom) {
  const zelda3::MinecartTrackStart home{10, 0x89, 0x1270, 0x1110};
  zelda3::Room shell(0x89, &rom_);
  EXPECT_TRUE(zelda3::ValidateRemoteDockHome(rom_, home, &shell).ok());
  EXPECT_FALSE(shell.AreSpritesLoaded());
  EXPECT_TRUE(shell.GetSprites().empty());
  auto wrong = home;
  wrong.id = 3;
  EXPECT_FALSE(zelda3::ValidateRemoteDockHome(rom_, wrong).ok());
  wrong = home;
  wrong.start_x += 16;
  EXPECT_FALSE(zelda3::ValidateRemoteDockHome(rom_, wrong).ok());
  shell.MarkSpritesDirty();
  EXPECT_FALSE(zelda3::ValidateRemoteDockHome(rom_, home, &shell).ok());
  shell.GetSprites().emplace_back(0xA3, 7, 17, 10, 0);
  EXPECT_TRUE(zelda3::ValidateRemoteDockHome(rom_, home, &shell).ok());
  shell.GetSprites().back().set_deleted(true);
  EXPECT_FALSE(zelda3::ValidateRemoteDockHome(rom_, home, &shell).ok());
}

TEST_F(MinecartRailEditingTest, MissingLocalCartRequiresExactStart) {
  const MinecartNodeBrush attach{MinecartNodeKind::kReturnDock, 19, 0xB9};
  const auto place = [&](int x) {
    return DungeonEditorV2MinecartRailEditingTestPeer::PlaceNode(*editor_, 0x99,
                                                                 x, 48, attach);
  };
  EXPECT_TRUE(absl::IsFailedPrecondition(place(38)));
  EXPECT_TRUE(room_->GetSprites().empty());
  EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 38));
  ASSERT_TRUE(place(36).ok());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_TRUE(room_->GetSprites().empty());
  EXPECT_EQ(ReadSource(), original_source_);
}

TEST_F(MinecartRailEditingTest, AttachAndRedoRecheckHomeButUndoCanRecover) {
  const MinecartNodeBrush attach{MinecartNodeKind::kReturnDock, 10, 0xB9};
  const auto place = [&]() {
    return DungeonEditorV2MinecartRailEditingTestPeer::PlaceNode(
        *editor_, 0x99, 42, 48, attach);
  };
  const auto original = panel_.GetTracks().at(10);
  auto shifted = original;
  shifted.start_x += 16;
  ASSERT_TRUE(panel_.UpdateTrack(10, shifted).ok());
  EXPECT_TRUE(absl::IsFailedPrecondition(place()));
  EXPECT_EQ(DungeonEditorV2MinecartRailEditingTestPeer::UndoCount(*editor_),
            0u);
  EXPECT_TRUE(room_->GetSprites().empty());
  EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 42));
  ASSERT_TRUE(panel_.UpdateTrack(10, original).ok());
  ASSERT_TRUE(place().ok());
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(panel_.UpdateTrack(10, shifted).ok());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_FALSE(editor_->Redo().ok());
  EXPECT_TRUE(room_->GetSprites().empty());
  EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 42));
  EXPECT_EQ(panel_.GetTracks().at(10), shifted);
  EXPECT_EQ(ReadSource(), original_source_);
}

TEST_F(MinecartRailEditingTest, AttachRejectsChangedSourceWithoutHistory) {
  const MinecartNodeBrush attach{MinecartNodeKind::kReturnDock, 10, 0xB9};
  std::ofstream(source_, std::ios::binary | std::ios::app) << "\n; external\n";
  const auto edited = ReadSource();
  ASSERT_NE(edited, original_source_);
  const auto status = DungeonEditorV2MinecartRailEditingTestPeer::PlaceNode(
      *editor_, 0x99, 42, 48, attach);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(DungeonEditorV2MinecartRailEditingTestPeer::UndoCount(*editor_),
            0u);
  EXPECT_TRUE(room_->GetSprites().empty());
  EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 42));
  EXPECT_EQ(ReadSource(), edited);
}

TEST_F(MinecartRailEditingTest,
       AttachAndMoveReturnDockSingleUndoLeavesStartTableUntouched) {
  MinecartNodeBrush attach{MinecartNodeKind::kReturnDock, 10, 0xB9};
  ASSERT_TRUE(DungeonEditorV2MinecartRailEditingTestPeer::PlaceNode(
                  *editor_, 0x99, 42, 48, attach)
                  .ok());
  EXPECT_EQ(DungeonEditorV2MinecartRailEditingTestPeer::UndoCount(*editor_),
            1u);
  ASSERT_EQ(room_->GetSprites().size(), 1u);
  EXPECT_EQ(room_->GetSprites()[0].id(), 0xA3);
  EXPECT_EQ(room_->GetSprites()[0].subtype(), 10);
  EXPECT_EQ(room_->GetSprites()[0].x() * 2, 42);
  EXPECT_EQ(room_->GetSprites()[0].y() * 2, 48);
  EXPECT_EQ(room_->custom_collision().tiles[48 * 64 + 42], 0xB9);
  EXPECT_FALSE(panel_.HasPairedTrackDraft());
  EXPECT_EQ(ReadSource(), original_source_);

  MinecartNodeBrush move{MinecartNodeKind::kReturnDock, 10, 0xB9, 42, 48};
  // A valid-looking table edit alone must not create a new physical home.
  const auto original = panel_.GetTracks().at(10);
  auto shifted = original;
  shifted.start_x += 16;
  ASSERT_TRUE(panel_.UpdateTrack(10, shifted).ok());
  const auto rejected = DungeonEditorV2MinecartRailEditingTestPeer::PlaceNode(
      *editor_, 0x99, 44, 48, move);
  EXPECT_TRUE(absl::IsFailedPrecondition(rejected)) << rejected;
  EXPECT_EQ(DungeonEditorV2MinecartRailEditingTestPeer::UndoCount(*editor_),
            1u);
  EXPECT_EQ(room_->GetSprites()[0].x() * 2, 42);
  EXPECT_EQ(room_->custom_collision().tiles[48 * 64 + 42], 0xB9);
  EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 44));
  EXPECT_EQ(panel_.GetTracks().at(10), shifted);
  ASSERT_TRUE(panel_.UpdateTrack(10, original).ok());
  ASSERT_TRUE(DungeonEditorV2MinecartRailEditingTestPeer::PlaceNode(
                  *editor_, 0x99, 44, 48, move)
                  .ok());
  EXPECT_EQ(DungeonEditorV2MinecartRailEditingTestPeer::UndoCount(*editor_),
            2u);
  EXPECT_EQ(room_->GetSprites()[0].x() * 2, 44);
  EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 42));
  EXPECT_EQ(room_->custom_collision().tiles[48 * 64 + 44], 0xB9);

  MinecartNodeBrush again{MinecartNodeKind::kReturnDock, 10, 0xBA, 44, 48};
  auto second = [&] {
    return DungeonEditorV2MinecartRailEditingTestPeer::PlaceNode(*editor_, 0x99,
                                                                 46, 48, again);
  };
  room_->GetSprites()[0].set_subtype(19);
  EXPECT_FALSE(second().ok());
  room_->GetSprites()[0].set_subtype(10);
  room_->GetSprites()[0].set_layer(1);
  EXPECT_FALSE(second().ok());
  room_->GetSprites()[0].set_layer(0);
  room_->GetSprites().emplace_back(0xA3, 22, 24, 19, 0);
  EXPECT_FALSE(second().ok());
  ASSERT_EQ(room_->GetSprites().size(), 2u);
  EXPECT_EQ(room_->GetSprites()[1].subtype(), 19);
  room_->GetSprites().pop_back();
  EXPECT_EQ(DungeonEditorV2MinecartRailEditingTestPeer::UndoCount(*editor_),
            2u);
  EXPECT_EQ(room_->GetSprites()[0].x() * 2, 44);
  EXPECT_EQ(room_->custom_collision().tiles[48 * 64 + 44], 0xB9);
  EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 46));

  ASSERT_TRUE(second().ok());
  EXPECT_EQ(DungeonEditorV2MinecartRailEditingTestPeer::UndoCount(*editor_),
            3u);
  auto check_second = [&] {
    EXPECT_EQ(room_->GetSprites()[0].x() * 2, 46);
    EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 44));
    EXPECT_EQ(room_->custom_collision().tiles[48 * 64 + 46], 0xBA);
    EXPECT_EQ(panel_.GetTracks().at(10), original);
    EXPECT_EQ(ReadSource(), original_source_);
  };
  check_second();
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(room_->GetSprites()[0].x() * 2, 44);
  EXPECT_EQ(room_->custom_collision().tiles[48 * 64 + 44], 0xB9);
  EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 46));
  ASSERT_TRUE(editor_->Redo().ok());
  check_second();
  ASSERT_TRUE(editor_->Undo().ok());

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(room_->GetSprites()[0].x() * 2, 42);
  EXPECT_EQ(room_->custom_collision().tiles[48 * 64 + 42], 0xB9);
  EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 44));

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_TRUE(room_->GetSprites().empty());
  EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 42));
}

TEST_F(MinecartRailEditingTest,
       RailStrokeAndSwitchChannelMutationsUndoCleanly) {
  std::vector<std::pair<int, int>> path = {{10, 16}, {16, 16}, {16, 22}};
  auto plan = zelda3::PlanRailCenterlineStroke(*room_, path);
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_TRUE(DungeonEditorV2MinecartRailEditingTestPeer::ApplyRailStroke(
                  *editor_, 0x99, *plan)
                  .ok());
  EXPECT_FALSE(room_->GetTileObjects().empty());
  EXPECT_EQ(room_->custom_collision().tiles[16 * 64 + 16], 0xB4);  // TR corner

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_TRUE(room_->GetTileObjects().empty());
  EXPECT_FALSE(room_->custom_collision().HasOverride(16 * 64 + 16));

  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(room_->custom_collision().tiles[16 * 64 + 16], 0xB4);

  // Switch channel single-Undo.
  room_->GetSprites().emplace_back(0xB0, 8, 8, 1, 0);
  ASSERT_TRUE(DungeonEditorV2MinecartRailEditingTestPeer::ApplySwitchChannel(
                  *editor_, 0x99, 0, 5)
                  .ok());
  EXPECT_EQ(room_->GetSprites()[0].subtype(), 5);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(room_->GetSprites()[0].subtype(), 1);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(room_->GetSprites()[0].subtype(), 5);
}

TEST_F(MinecartRailEditingTest,
       RideInputReadsColdNeighborFromRomNotEmptyShell) {
  // Room 0x9A: ROM stream holds one sprite ($A3 dock) at tile (5,6).
  ASSERT_TRUE(rom_.WriteVector(0x049300, {0x00, 0x03, 0x05, 0xA3, 0xFF}).ok());
  DungeonRoomStore store(&rom_);

  // Cold: TryEnsureRoom yields an unloaded shell with nothing in it...
  const auto* shell = store.TryEnsureRoom(0x9A);
  ASSERT_NE(shell, nullptr);
  ASSERT_FALSE(shell->IsLoaded());
  EXPECT_TRUE(shell->GetSprites().empty());

  // ...but the ride input must come from the ROM and leave the store alone.
  auto cold = BuildMinecartRideRoomInput(store, 0x9A);
  ASSERT_TRUE(cold.has_value());
  EXPECT_EQ(cold->room_id, 0x9A);
  ASSERT_EQ(cold->sprites.size(), 1u);
  EXPECT_EQ(cold->sprites[0].id(), 0xA3);
  EXPECT_FALSE(store.GetIfMaterialized(0x9A)->IsLoaded());
  EXPECT_TRUE(store.GetIfMaterialized(0x9A)->GetSprites().empty());

  // Loaded rooms keep live (unsaved) edits instead of re-reading the ROM.
  auto& live = store[0x9A];
  live.SetLoaded(true);
  live.GetSprites().emplace_back(0xB0, 8, 8, 1, 0);
  auto warm = BuildMinecartRideRoomInput(store, 0x9A);
  ASSERT_TRUE(warm.has_value());
  ASSERT_EQ(warm->sprites.size(), 1u);
  EXPECT_EQ(warm->sprites[0].id(), 0xB0);

  // Unsaved live collision beats the ROM and survives the cold-neighbor path.
  live.SetCollisionTile(5, 6, 0xB9);
  ASSERT_TRUE(live.custom_collision_dirty());
  auto edited = BuildMinecartRideRoomInput(store, 0x9A);
  ASSERT_TRUE(edited.has_value());
  EXPECT_TRUE(edited->custom_collision.HasOverride(6 * 64 + 5));
  EXPECT_EQ(edited->custom_collision.tiles[6 * 64 + 5], 0xB9);
  // The same cell on a cold sibling (ROM has no override there) stays empty.
  auto cold_other = BuildMinecartRideRoomInput(store, 0x99 + 2);
  ASSERT_TRUE(cold_other.has_value());
  EXPECT_FALSE(cold_other->custom_collision.HasOverride(6 * 64 + 5));

  EXPECT_FALSE(BuildMinecartRideRoomInput(store, -1).has_value());
  EXPECT_FALSE(BuildMinecartRideRoomInput(store, 0x7FFF).has_value());
}

}  // namespace
}  // namespace yaze::editor
