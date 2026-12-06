#include "zelda3/dungeon/minecart_audit.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/minecart_object_semantics.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::zelda3 {
namespace {

void SetTile(MinecartRoomInput& room, int x, int y, uint8_t tile) {
  room.custom_collision.SetOverride(static_cast<size_t>(y * 64 + x), tile);
}

void AddTrack31(MinecartRoomInput& room, int x, int y, int subtype) {
  room.objects.emplace_back(0x31, static_cast<uint8_t>(x),
                            static_cast<uint8_t>(y),
                            static_cast<uint8_t>(subtype), 0);
}

void AddTrack32(MinecartRoomInput& room, int x, int y, int subtype) {
  room.objects.emplace_back(0x32, static_cast<uint8_t>(x),
                            static_cast<uint8_t>(y),
                            static_cast<uint8_t>(subtype), 0);
}

void AddResizableTrack(MinecartRoomInput& room, int16_t id, int x, int y,
                       int size_nibble) {
  room.objects.emplace_back(id, static_cast<uint8_t>(x),
                            static_cast<uint8_t>(y),
                            static_cast<uint8_t>(size_nibble), 0);
}

void AddSolidBlock(MinecartRoomInput& room, int x, int y) {
  room.objects.emplace_back(0x5E, static_cast<uint8_t>(x),
                            static_cast<uint8_t>(y), 0, 0);
}

int CountFindings(const RoomMinecartAudit& audit, const std::string& code) {
  int count = 0;
  for (const auto& f : audit.findings) {
    if (f.code == code) {
      ++count;
    }
  }
  return count;
}

bool HasFindingAt(const RoomMinecartAudit& audit, const std::string& code,
                  int x, int y) {
  for (const auto& f : audit.findings) {
    if (f.code == code && f.x == x && f.y == y) {
      return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// Clean valid layouts
// ---------------------------------------------------------------------------

TEST(MinecartAuditTopologyTest, CleanStraightTrackWithSolidBumpersHasNoIssues) {
  MinecartRoomInput room;
  room.room_id = 0x97;
  // Horizontal rail from x=10..21 on row y=48, backed by 2x2 solid blocks
  // at (8,48) and (22,48).
  for (int x = 10; x <= 20; x += 2) {
    AddTrack31(room, x, 48, 7);  // floor LR
  }
  AddSolidBlock(room, 8, 48);
  AddSolidBlock(room, 22, 48);

  SetTile(room, 10, 48, 0xB9);  // StopWest
  for (int x = 11; x <= 20; ++x) {
    SetTile(room, x, 48, 0xB0);  // HorizStraight
  }
  SetTile(room, 21, 48, 0xBA);  // StopEast

  const auto report = AuditMinecartRoomInputs({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(report.rooms[0].track_component_count, 1);
  EXPECT_TRUE(report.rooms[0].findings.empty())
      << "Unexpected issues: "
      << (report.rooms[0].issues.empty() ? "" : report.rooms[0].issues[0]);
  EXPECT_TRUE(report.rooms[0].issues.empty());
}

TEST(MinecartAuditTopologyTest, CleanTJunctionAndSwitchTrackHasNoIssues) {
  MinecartRoomInput room;
  room.room_id = 0x97;

  // Horizontal run (10..30, y=48) + north stem from (20,48) up to (20,30)
  // via object 0x32 subtype 3 (FloorTN) and SwitchBR (0xD3) at (20,48).
  for (int x = 10; x <= 18; x += 2) {
    AddTrack31(room, x, 48, 7);  // floor LR
  }
  AddTrack32(room, 20, 48, 3);  // FloorTN (open N, W, E)
  for (int x = 22; x <= 30; x += 2) {
    AddTrack31(room, x, 48, 7);
  }
  for (int y = 30; y <= 46; y += 2) {
    AddTrack31(room, 20, y, 6);  // floor UD
  }

  // Solid blocks behind every stop.
  AddSolidBlock(room, 8, 48);
  AddSolidBlock(room, 32, 48);
  AddSolidBlock(room, 20, 28);

  SetTile(room, 10, 48, 0xB9);  // StopWest
  for (int x = 11; x <= 19; ++x)
    SetTile(room, x, 48, 0xB0);
  SetTile(room, 20, 48, 0xD3);  // SwitchBR (N, W, E)
  for (int x = 21; x <= 30; ++x)
    SetTile(room, x, 48, 0xB0);
  SetTile(room, 31, 48, 0xBA);  // StopEast
  // Sparse straight vertical collision: stop at (20,30), visual fills middle.
  SetTile(room, 20, 30, 0xB7);  // StopNorth
  SetTile(room, 20, 31, 0xB1);
  SetTile(room, 20, 47, 0xB1);

  const auto report = AuditMinecartRoomInputs({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(report.rooms[0].t_junction_object_count, 1);
  EXPECT_EQ(report.rooms[0].track_component_count, 1);
  EXPECT_TRUE(report.rooms[0].findings.empty())
      << "Unexpected issue: "
      << (report.rooms[0].issues.empty() ? "" : report.rooms[0].issues[0]);
}

TEST(MinecartAuditTopologyTest, CleanResizableTrack57To5AWithStopsAndBumpers) {
  MinecartRoomInput room;
  room.room_id = 0x97;

  // Object 0x59 (horizontal floor track), size=4 => 5 segments => 10 tiles wide
  // covering x=10..19, y=48..49, auto-stamping 0xB0.
  AddResizableTrack(room, 0x59, 10, 48, 4);
  AddSolidBlock(room, 8, 48);
  AddSolidBlock(room, 20, 48);

  SetTile(room, 10, 48, 0xB9);  // StopWest
  SetTile(room, 19, 48, 0xBA);  // StopEast

  const auto report = AuditMinecartRoomInputs({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(report.rooms[0].resizable_track_object_count, 1);
  EXPECT_EQ(report.rooms[0].track_component_count, 1);
  EXPECT_TRUE(report.rooms[0].findings.empty())
      << "Unexpected issue: "
      << (report.rooms[0].issues.empty() ? "" : report.rooms[0].issues[0]);
}

TEST(MinecartAuditTopologyTest, CartStopCustomObjectSatisfiesBumperCheck) {
  auto& mgr = CustomObjectManager::Get();
  const auto saved = mgr.SnapshotState();
  auto state = saved;
  state.custom_file_map[0x6E] = {"prison_table.bin", "minish_wall_hole.bin",
                                 "cart_stop.bin"};
  mgr.RestoreState(state);

  MinecartRoomInput room;
  room.room_id = 0x97;
  for (int x = 10; x <= 18; x += 2) {
    AddTrack31(room, x, 48, 7);
  }
  // Place CartStop directly on the west stop (10,48) and behind the east stop
  // (20,48) to confirm both placement conventions satisfy the check.
  room.objects.emplace_back(0x6E, 10, 48, 2, 0);
  room.objects.emplace_back(0x6E, 20, 48, 2, 0);
  SetTile(room, 10, 48, 0xB9);
  for (int x = 11; x <= 18; ++x)
    SetTile(room, x, 48, 0xB0);
  SetTile(room, 19, 48, 0xBA);

  const auto report = AuditMinecartRoomInputs({room});
  mgr.RestoreState(saved);

  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(CountFindings(report.rooms[0], "missing_stop_visual_bumper"), 0);
  EXPECT_TRUE(report.rooms[0].findings.empty());
}

// ---------------------------------------------------------------------------
// Finding 1: unterminated_track_end
// ---------------------------------------------------------------------------

TEST(MinecartAuditTopologyTest, DetectsUnterminatedCollisionAndVisualEnds) {
  MinecartRoomInput room;
  room.room_id = 0x97;

  // Horizontal run (10..19, 48) capped on West with StopWest + block,
  // but open on East (no StopEast).
  for (int x = 10; x <= 18; x += 2) {
    AddTrack31(room, x, 48, 7);
  }
  AddSolidBlock(room, 8, 48);
  SetTile(room, 10, 48, 0xB9);
  for (int x = 11; x <= 19; ++x)
    SetTile(room, x, 48, 0xB0);

  const auto report = AuditMinecartRoomInputs({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_GE(CountFindings(report.rooms[0], "unterminated_track_end"), 1);
  EXPECT_TRUE(HasFindingAt(report.rooms[0], "unterminated_track_end", 19, 48));
}

TEST(MinecartAuditTopologyTest, BorderRailIsNotFlaggedAsUnterminated) {
  MinecartRoomInput room;
  room.room_id = 0x97;

  // Vertical track from north room border y=0 down to even-anchor StopSouth
  // (16,12) on 2x2 track [16..17, 12..13], backed by a non-overlapping solid
  // block at (16,14).
  for (int y = 0; y <= 12; y += 2) {
    AddTrack31(room, 16, y, 6);
  }
  AddSolidBlock(room, 16, 14);
  for (int y = 0; y <= 5; ++y)
    SetTile(room, 16, y, 0xB1);
  SetTile(room, 16, 12, 0xB8);

  const auto report = AuditMinecartRoomInputs({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(CountFindings(report.rooms[0], "unterminated_track_end"), 0);
  EXPECT_EQ(CountFindings(report.rooms[0], "missing_stop_visual_bumper"), 0);
  EXPECT_TRUE(report.rooms[0].findings.empty());
}

TEST(MinecartAuditTopologyTest,
     EvenAnchorEastAndSouthStopsAcceptExteriorSolidAndCartStopBumpers) {
  // 1. Even-anchor StopEast at (20,48) on 2x2 track [20..21, 48..49] with
  //    non-overlapping solid block at (22,48), and StopWest at (10,48) with
  //    solid block at (8,48).
  {
    MinecartRoomInput room;
    room.room_id = 0x97;
    for (int x = 10; x <= 20; x += 2) {
      AddTrack31(room, x, 48, 7);
    }
    AddSolidBlock(room, 8, 48);
    AddSolidBlock(room, 22, 48);
    SetTile(room, 10, 48, 0xB9);  // StopWest
    for (int x = 11; x <= 19; ++x) {
      SetTile(room, x, 48, 0xB0);
    }
    SetTile(room, 20, 48, 0xBA);  // Even-anchor StopEast

    const auto report = AuditMinecartRoomInputs({room});
    ASSERT_EQ(report.rooms.size(), 1u);
    EXPECT_EQ(CountFindings(report.rooms[0], "missing_stop_visual_bumper"), 0);
    EXPECT_TRUE(report.rooms[0].findings.empty());
  }

  // 2. Even-anchor StopEast (20,48) and StopSouth (16,12) backed by CartStop
  //    at exterior edge (22,48) and (16,14).
  {
    auto& mgr = CustomObjectManager::Get();
    const auto saved = mgr.SnapshotState();
    auto state = saved;
    state.custom_file_map[0x6E] = {"prison_table.bin", "minish_wall_hole.bin",
                                   "cart_stop.bin"};
    mgr.RestoreState(state);

    MinecartRoomInput room_e;
    room_e.room_id = 0x97;
    for (int x = 10; x <= 20; x += 2) {
      AddTrack31(room_e, x, 48, 7);
    }
    room_e.objects.emplace_back(0x6E, 8, 48, 2, 0);   // CartStop west
    room_e.objects.emplace_back(0x6E, 22, 48, 2, 0);  // CartStop east exterior
    SetTile(room_e, 10, 48, 0xB9);
    for (int x = 11; x <= 19; ++x) {
      SetTile(room_e, x, 48, 0xB0);
    }
    SetTile(room_e, 20, 48, 0xBA);

    MinecartRoomInput room_s;
    room_s.room_id = 0x99;
    for (int y = 0; y <= 12; y += 2) {
      AddTrack31(room_s, 16, y, 6);
    }
    room_s.objects.emplace_back(0x6E, 16, 14, 2, 0);  // CartStop south exterior
    for (int y = 0; y <= 5; ++y) {
      SetTile(room_s, 16, y, 0xB1);
    }
    SetTile(room_s, 16, 12, 0xB8);

    const auto report = AuditMinecartRoomInputs({room_e, room_s});
    mgr.RestoreState(saved);

    ASSERT_EQ(report.rooms.size(), 2u);
    EXPECT_EQ(CountFindings(report.rooms[0], "missing_stop_visual_bumper"), 0);
    EXPECT_TRUE(report.rooms[0].findings.empty());
    EXPECT_EQ(CountFindings(report.rooms[1], "missing_stop_visual_bumper"), 0);
    EXPECT_TRUE(report.rooms[1].findings.empty());
  }

  // 3. Even-anchor StopEast (50,42) with stray 0xB0 at (51,42) STILL fails
  //    both rail_past_stop_bumper and missing_stop_visual_bumper even if a
  //    solid block exists at (52,42).
  {
    MinecartRoomInput room;
    room.room_id = 0x97;
    for (int x = 46; x <= 50; x += 2) {
      AddTrack31(room, x, 42, 7);
    }
    AddSolidBlock(room, 44, 42);
    AddSolidBlock(room, 52, 42);
    SetTile(room, 46, 42, 0xB9);
    for (int x = 47; x <= 49; ++x) {
      SetTile(room, x, 42, 0xB0);
    }
    SetTile(room, 50, 42, 0xBA);
    SetTile(room, 51, 42, 0xB0);  // Stray rail behind StopEast!

    const auto report = AuditMinecartRoomInputs({room});
    ASSERT_EQ(report.rooms.size(), 1u);
    EXPECT_TRUE(HasFindingAt(report.rooms[0], "rail_past_stop_bumper", 51, 42));
    EXPECT_TRUE(
        HasFindingAt(report.rooms[0], "missing_stop_visual_bumper", 50, 42));
  }
}

// ---------------------------------------------------------------------------
// Finding 2: rail_past_stop_bumper
// ---------------------------------------------------------------------------

TEST(MinecartAuditTopologyTest, DetectsStrayRailBehindStopBumperAllDirections) {
  // Test East stop (0xBA) with stray 0xB0 at (51,42) — exact $097 rescue bug.
  MinecartRoomInput room;
  room.room_id = 0x97;
  for (int x = 46; x <= 50; x += 2) {
    AddTrack31(room, x, 42, 7);
  }
  AddSolidBlock(room, 44, 42);
  SetTile(room, 46, 42, 0xB9);  // StopWest
  for (int x = 47; x <= 49; ++x)
    SetTile(room, x, 42, 0xB0);
  SetTile(room, 50, 42, 0xBA);  // StopEast
  SetTile(room, 51, 42, 0xB0);  // Stray rail past East bumper!

  const auto report = AuditMinecartRoomInputs({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(CountFindings(report.rooms[0], "rail_past_stop_bumper"), 1);
  EXPECT_TRUE(HasFindingAt(report.rooms[0], "rail_past_stop_bumper", 51, 42));

  // Test North stop (0xB7) with stray 0xB1 at (20,19) behind it.
  MinecartRoomInput room_n;
  room_n.room_id = 0x98;
  AddTrack31(room_n, 20, 20, 6);
  AddTrack31(room_n, 20, 22, 6);
  AddSolidBlock(room_n, 20, 24);
  SetTile(room_n, 20, 19, 0xB1);  // Stray rail north of StopNorth
  SetTile(room_n, 20, 20, 0xB7);  // StopNorth
  SetTile(room_n, 20, 21, 0xB1);
  SetTile(room_n, 20, 22, 0xB1);
  SetTile(room_n, 20, 23, 0xB8);  // StopSouth
  const auto report_n = AuditMinecartRoomInputs({room_n});
  EXPECT_TRUE(HasFindingAt(report_n.rooms[0], "rail_past_stop_bumper", 20, 19));
}

// ---------------------------------------------------------------------------
// Finding 3: missing_stop_visual_bumper
// ---------------------------------------------------------------------------

TEST(MinecartAuditTopologyTest,
     FlagsMissingStopVisualBumperAndAcceptsBaseTileWall) {
  MinecartRoomInput bare;
  bare.room_id = 0x97;
  for (int x = 10; x <= 14; x += 2)
    AddTrack31(bare, x, 48, 7);
  SetTile(bare, 10, 48, 0xB9);
  for (int x = 11; x <= 14; ++x)
    SetTile(bare, x, 48, 0xB0);
  SetTile(bare, 15, 48, 0xBA);

  const auto bare_report = AuditMinecartRoomInputs({bare});
  EXPECT_EQ(CountFindings(bare_report.rooms[0], "missing_stop_visual_bumper"),
            2);
  EXPECT_TRUE(
      HasFindingAt(bare_report.rooms[0], "missing_stop_visual_bumper", 10, 48));
  EXPECT_TRUE(
      HasFindingAt(bare_report.rooms[0], "missing_stop_visual_bumper", 15, 48));

  // Now back both ends with vanilla drawn wall attributes (0x01 and 0x27).
  bare.has_base_tile_attributes = true;
  bare.base_tile_attributes[48 * 64 + 9] = 0x01;  // solid wall west of (10,48)
  bare.base_tile_attributes[48 * 64 + 16] =
      0x27;  // block/statue east of (15,48)
  const auto backed_report = AuditMinecartRoomInputs({bare});
  EXPECT_EQ(CountFindings(backed_report.rooms[0], "missing_stop_visual_bumper"),
            0);
  EXPECT_TRUE(backed_report.rooms[0].findings.empty());
}

// ---------------------------------------------------------------------------
// Finding 4: disconnected_track_component
// ---------------------------------------------------------------------------

TEST(MinecartAuditTopologyTest,
     DetectsSeveredGapAndRespectsIgnoreDisconnectedRooms) {
  MinecartRoomInput room;
  room.room_id = 0x97;

  // Component A: (10..46, 48)
  for (int x = 10; x <= 44; x += 2)
    AddTrack31(room, x, 48, 7);
  AddTrack31(room, 46, 48, 11);  // CornerBR (N, W)
  AddTrack31(room, 46, 46, 6);
  AddSolidBlock(room, 8, 48);
  AddSolidBlock(room, 46, 44);
  SetTile(room, 10, 48, 0xB9);
  for (int x = 11; x <= 45; ++x)
    SetTile(room, x, 48, 0xB0);
  SetTile(room, 46, 48, 0xB5);
  SetTile(room, 46, 47, 0xB1);
  SetTile(room, 46, 46, 0xB7);

  // 3-tile severed gap at x=47, 48, 49!
  // Component B: (50..63, 48)
  for (int x = 50; x <= 62; x += 2)
    AddTrack31(room, x, 48, 7);
  AddSolidBlock(room, 48, 48);
  SetTile(room, 50, 48, 0xB9);
  for (int x = 51; x <= 63; ++x)
    SetTile(room, x, 48, 0xB0);

  const auto report = AuditMinecartRoomInputs({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(report.rooms[0].track_component_count, 2);
  EXPECT_EQ(CountFindings(report.rooms[0], "disconnected_track_component"), 1);

  // Ignoring this room explicitly suppresses disconnected_track_component.
  MinecartAuditOptions opts;
  opts.ignore_disconnected_rooms.insert(0x97);
  const auto ignored_report = AuditMinecartRoomInputs({room}, opts);
  EXPECT_EQ(
      CountFindings(ignored_report.rooms[0], "disconnected_track_component"),
      0);
}

// ---------------------------------------------------------------------------
// Finding 5: misaligned_room_seam
// ---------------------------------------------------------------------------

TEST(MinecartAuditTopologyTest,
     DetectsVisualAndCollisionSeamMismatchBetweenAdjacentRooms) {
  MinecartRoomInput r97;
  r97.room_id = 0x97;
  for (int x = 50; x <= 62; x += 2)
    AddTrack31(r97, x, 48, 7);
  AddSolidBlock(r97, 48, 48);
  SetTile(r97, 50, 48, 0xB9);
  for (int x = 51; x <= 63; ++x)
    SetTile(r97, x, 48, 0xB0);

  // Adjacent east room 0x98: visual 0x31 placed at y=49 while collision is at
  // y=48 (the exact historical $098 seam mismatch).
  MinecartRoomInput r98;
  r98.room_id = 0x98;
  for (int x = 0; x <= 10; x += 2)
    AddTrack31(r98, x, 49, 7);
  AddSolidBlock(r98, 12, 48);
  for (int x = 0; x <= 10; ++x)
    SetTile(r98, x, 48, 0xB0);
  SetTile(r98, 11, 48, 0xBA);

  const auto mismatch_report = AuditMinecartRoomInputs({r97, r98});
  ASSERT_EQ(mismatch_report.rooms.size(), 2u);
  EXPECT_GE(CountFindings(mismatch_report.rooms[0], "misaligned_room_seam"), 1);
  EXPECT_GE(CountFindings(mismatch_report.rooms[1], "misaligned_room_seam"), 1);
  EXPECT_FALSE(mismatch_report.seam_findings.empty());

  // Fix 0x98 visual track to y=48 => seam is clean!
  r98.objects.clear();
  for (int x = 0; x <= 10; x += 2)
    AddTrack31(r98, x, 48, 7);
  AddSolidBlock(r98, 12, 48);
  const auto aligned_report = AuditMinecartRoomInputs({r97, r98});
  EXPECT_EQ(CountFindings(aligned_report.rooms[0], "misaligned_room_seam"), 0);
  EXPECT_EQ(CountFindings(aligned_report.rooms[1], "misaligned_room_seam"), 0);
  EXPECT_TRUE(aligned_report.seam_findings.empty());
  EXPECT_TRUE(aligned_report.rooms[0].findings.empty());
  EXPECT_TRUE(aligned_report.rooms[1].findings.empty());
}

TEST(MinecartAuditTopologyTest,
     DetectsCollisionRowMismatchAcrossEastWestRoomSeam) {
  MinecartRoomInput r97;
  r97.room_id = 0x97;
  for (int x = 50; x <= 62; x += 2)
    AddTrack31(r97, x, 48, 7);
  AddSolidBlock(r97, 48, 48);
  SetTile(r97, 50, 48, 0xB9);
  for (int x = 51; x <= 63; ++x)
    SetTile(r97, x, 48, 0xB0);

  // Room 0x98 shifted down by 2 rows (y=50 for both visual and collision).
  MinecartRoomInput r98;
  r98.room_id = 0x98;
  for (int x = 0; x <= 10; x += 2)
    AddTrack31(r98, x, 50, 7);
  AddSolidBlock(r98, 12, 50);
  for (int x = 0; x <= 10; ++x)
    SetTile(r98, x, 50, 0xB0);
  SetTile(r98, 11, 50, 0xBA);

  const auto report = AuditMinecartRoomInputs({r97, r98});
  EXPECT_GE(CountFindings(report.rooms[0], "misaligned_room_seam"), 1);
  EXPECT_GE(CountFindings(report.rooms[1], "misaligned_room_seam"), 1);
}

// ---------------------------------------------------------------------------
// Synthetic reproduction of broken Goron097-Rescue vs Scawful-097
// ---------------------------------------------------------------------------

TEST(MinecartAuditTopologyTest,
     BrokenGoron097RescueTriggersAllExpectedFindings) {
  MinecartRoomInput r97;
  r97.room_id = 0x97;

  // 1. NW track (16,0..12)
  for (int y = 0; y <= 12; y += 2)
    AddTrack31(r97, 16, y, 6);
  for (int y = 0; y <= 5; ++y)
    SetTile(r97, 16, y, 0xB1);
  SetTile(r97, 16, 12, 0xB8);

  // 2. Interior track (10..46,48) -> (46,20..48) + switch spur (46..50,42)
  for (int x = 10; x <= 44; x += 2)
    AddTrack31(r97, x, 48, x <= 12 ? 7 : 0);
  AddTrack31(r97, 46, 48, 11);  // CornerBR
  for (int y = 20; y <= 46; y += 2) {
    if (y == 42) {
      AddTrack32(r97, 46, 42, 5);  // FloorTE
    } else {
      AddTrack31(r97, 46, y, 6);
    }
  }
  AddTrack31(r97, 48, 42, 7);
  AddTrack31(r97, 50, 42, 7);

  SetTile(r97, 10, 48, 0xB9);  // StopWest (bare sand)
  for (int x = 11; x <= 45; ++x)
    SetTile(r97, x, 48, 0xB0);
  SetTile(r97, 46, 48, 0xB5);  // CornerBR
  for (int y = 43; y <= 47; ++y)
    SetTile(r97, 46, y, 0xB1);
  SetTile(r97, 46, 42, 0xD1);  // SwitchBL
  SetTile(r97, 46, 41, 0xB1);
  SetTile(r97, 46, 21, 0xB1);
  SetTile(r97, 46, 20, 0xB7);  // StopNorth (bare sand)
  for (int x = 47; x <= 49; ++x)
    SetTile(r97, x, 42, 0xB0);
  SetTile(r97, 50, 42, 0xBA);  // StopEast (bare sand)
  SetTile(r97, 51, 42, 0xB0);  // Stray rail past StopEast!

  // 3. Severed east track (50..63,48) separated by 3-tile gap (47..49,48)
  for (int x = 50; x <= 62; x += 2)
    AddTrack31(r97, x, 48, 7);
  SetTile(r97, 50, 48, 0xB9);  // StopWest (bare sand)
  for (int x = 51; x <= 63; ++x)
    SetTile(r97, x, 48, 0xB0);

  // Room 0x98 with visual y=49 vs collision y=48 seam mismatch
  MinecartRoomInput r98;
  r98.room_id = 0x98;
  for (int x = 0; x <= 62; x += 2)
    AddTrack31(r98, x, 49, x < 40 ? 0 : 7);
  for (int x = 0; x <= 11; ++x)
    SetTile(r98, x, 48, 0xB0);
  SetTile(r98, 50, 48, 0xBA);

  const auto report = AuditMinecartRoomInputs({r97, r98});
  ASSERT_EQ(report.rooms.size(), 2u);
  const auto& a97 = report.rooms[0];
  const auto& a98 = report.rooms[1];

  // Exact defect checks on broken 0x97:
  EXPECT_EQ(a97.track_component_count, 3);
  EXPECT_EQ(CountFindings(a97, "disconnected_track_component"), 1);
  EXPECT_EQ(CountFindings(a97, "rail_past_stop_bumper"), 1);
  EXPECT_TRUE(HasFindingAt(a97, "rail_past_stop_bumper", 51, 42));
  EXPECT_EQ(CountFindings(a97, "missing_stop_visual_bumper"), 5);
  EXPECT_TRUE(HasFindingAt(a97, "missing_stop_visual_bumper", 50, 48));
  EXPECT_TRUE(HasFindingAt(a97, "missing_stop_visual_bumper", 50, 42));
  EXPECT_TRUE(HasFindingAt(a97, "missing_stop_visual_bumper", 46, 20));
  EXPECT_TRUE(HasFindingAt(a97, "missing_stop_visual_bumper", 10, 48));
  EXPECT_GE(CountFindings(a97, "misaligned_room_seam"), 1);
  EXPECT_GE(CountFindings(a98, "misaligned_room_seam"), 1);
}

TEST(MinecartAuditTopologyTest,
     Scawful097ContinuousTrackHasZeroRailPastStopAndAlignedSeam) {
  MinecartRoomInput r97;
  r97.room_id = 0x97;

  // 1. NW track (16,0..12)
  for (int y = 0; y <= 12; y += 2) {
    AddTrack31(r97, 16, y, 6);
  }
  for (int y = 0; y <= 5; ++y) {
    SetTile(r97, 16, y, 0xB1);
  }
  SetTile(r97, 16, 12, 0xB8);

  // 2. Continuous horizontal track (10..62, 48) + FloorTN at (48,48) + north
  //    stem (48,20..46)
  for (int x = 10; x <= 46; x += 2) {
    AddTrack31(r97, x, 48, (x <= 12 || x == 46) ? 7 : 0);
  }
  AddTrack32(r97, 48, 48, 3);  // FloorTN
  for (int x = 50; x <= 62; x += 2) {
    AddTrack31(r97, x, 48, x == 50 ? 7 : 0);
  }
  for (int y = 20; y <= 46; y += 2) {
    AddTrack31(r97, 48, y, 6);
  }
  SetTile(r97, 10, 48, 0xB9);
  for (int x = 52; x <= 63; ++x) {
    SetTile(r97, x, 48, 0xB0);
  }

  // 3. West vertical spur (8,41..47)
  AddTrack31(r97, 8, 41, 6);
  AddTrack31(r97, 8, 42, 6);
  AddTrack31(r97, 8, 44, 6);
  AddTrack31(r97, 8, 46, 6);
  for (int y = 41; y <= 47; ++y) {
    SetTile(r97, 8, y, 0xB1);
    SetTile(r97, 9, y, 0xB1);
  }

  // Room 0x98 aligned at y=48
  MinecartRoomInput r98;
  r98.room_id = 0x98;
  for (int x = 0; x <= 62; x += 2) {
    AddTrack31(r98, x, 48, x < 40 ? 0 : 7);
  }
  for (int x = 0; x <= 11; ++x) {
    SetTile(r98, x, 48, 0xB0);
  }
  SetTile(r98, 44, 48, 0xBA);

  const auto report = AuditMinecartRoomInputs({r97, r98});
  ASSERT_EQ(report.rooms.size(), 2u);
  const auto& a97 = report.rooms[0];
  const auto& a98 = report.rooms[1];

  EXPECT_EQ(CountFindings(a97, "rail_past_stop_bumper"), 0);
  EXPECT_EQ(CountFindings(a97, "misaligned_room_seam"), 0);
  EXPECT_EQ(CountFindings(a98, "misaligned_room_seam"), 0);
  // North end (48,20) and west spur ends (8,41)/(8,47) lack stop tiles.
  EXPECT_GE(CountFindings(a97, "unterminated_track_end"), 3);
  EXPECT_TRUE(HasFindingAt(a97, "unterminated_track_end", 48, 20));
}

TEST(MinecartAuditTopologyTest,
     EvenAnchorCornerAndOverlappingStraightTrackHaveZeroFalsePositives) {
  MinecartRoomInput room;
  room.room_id = 0x97;

  // Vertical spur with 1-tile overlap at (8,41)+(8,42) running down to
  // even-anchor CornerBL (8,48) [8..9, 48..49], then east across (10..14,48)
  // to even-anchor StopEast (14,48), with solid bumpers at (8,39) and (16,48).
  AddTrack31(room, 8, 41, 6);
  AddTrack31(room, 8, 42, 6);
  AddTrack31(room, 8, 44, 6);
  AddTrack31(room, 8, 46, 6);
  AddTrack31(room, 8, 48, 10);  // CornerBL (N, E)
  AddTrack31(room, 10, 48, 7);  // floor LR
  AddTrack31(room, 12, 48, 7);
  AddTrack31(room, 14, 48, 7);
  AddSolidBlock(room, 8, 39);
  AddSolidBlock(room, 16, 48);

  // Sparse collision matching real Oracle rooms: only stop + corner + stop.
  SetTile(room, 8, 41, 0xB7);   // StopNorth
  SetTile(room, 8, 48, 0xB3);   // CornerBL at even anchor (no col at (9,48))
  SetTile(room, 14, 48, 0xBA);  // StopEast at even anchor

  const auto report = AuditMinecartRoomInputs({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(report.rooms[0].track_component_count, 1);
  EXPECT_EQ(CountFindings(report.rooms[0], "unterminated_track_end"), 0);
  EXPECT_EQ(CountFindings(report.rooms[0], "missing_stop_visual_bumper"), 0);
  EXPECT_TRUE(report.rooms[0].findings.empty());
}

TEST(MinecartAuditTopologyTest,
     StyleHygieneWarningsFlagCrowdedParallelWindyAndDuplicateWithOptOut) {
  MinecartRoomInput room;
  room.room_id = 0x89;

  // Two parallel horizontal tracks at y=40 (40..41) and y=44 (44..45) -> clear
  // gap = 2 Tile8 (< 6 recommended) => crowded_parallel_rails.
  for (int x = 10; x <= 20; x += 2) {
    AddTrack31(room, x, 40, 7);
    AddTrack31(room, x, 44, 7);
  }
  // Exact duplicate track object at (10,40) => duplicate_track_object.
  AddTrack31(room, 10, 40, 7);

  // Add 7 corner tiles to exceed bend threshold (>6) => excessive_track_windiness.
  for (int i = 0; i < 7; ++i) {
    SetTile(room, 30 + i * 2, 10, 0xB2);
  }
  SetTile(room, 10, 40, 0xB9);
  SetTile(room, 20, 40, 0xBA);
  SetTile(room, 10, 44, 0xB9);
  SetTile(room, 20, 44, 0xBA);

  const auto report = AuditMinecartRoomInputs({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(report.rooms[0].min_parallel_rail_gap, 2);
  EXPECT_GE(report.rooms[0].track_bend_count, 7);
  EXPECT_EQ(CountFindings(report.rooms[0], "crowded_parallel_rails"), 1);
  EXPECT_EQ(CountFindings(report.rooms[0], "duplicate_track_object"), 1);
  EXPECT_EQ(CountFindings(report.rooms[0], "excessive_track_windiness"), 1);

  // Opt-out disables style warnings while preserving telemetry.
  MinecartAuditOptions opts;
  opts.include_style_warnings = false;
  const auto opt_out = AuditMinecartRoomInputs({room}, opts);
  EXPECT_EQ(opt_out.rooms[0].min_parallel_rail_gap, 2);
  EXPECT_GE(opt_out.rooms[0].track_bend_count, 7);
  EXPECT_EQ(CountFindings(opt_out.rooms[0], "crowded_parallel_rails"), 0);
  EXPECT_EQ(CountFindings(opt_out.rooms[0], "duplicate_track_object"), 0);
  EXPECT_EQ(CountFindings(opt_out.rooms[0], "excessive_track_windiness"), 0);
}

TEST(MinecartAuditTopologyTest,
     VisualAnyPieceOnSwitchTileUsesCollisionPortsForTermination) {
  // 0x31 subtype 14 (track_any) at (20,20) over SwitchBL ($D1: N,S,E): the
  // west port must not be reported as an unterminated end.
  MinecartRoomInput room;
  room.room_id = 0x87;
  AddTrack31(room, 20, 20, 14);
  SetTile(room, 20, 20, 0xD1);
  const auto report = AuditMinecartRoomInputs({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  for (const auto& f : report.rooms[0].findings) {
    if (f.code == "unterminated_track_end") {
      EXPECT_EQ(f.message.find("ends west"), std::string::npos) << f.message;
    }
  }
}

}  // namespace
}  // namespace yaze::zelda3
