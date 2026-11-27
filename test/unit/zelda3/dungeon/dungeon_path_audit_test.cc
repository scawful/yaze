#include "zelda3/dungeon/dungeon_path_audit.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "cli/handlers/game/minecart_commands.h"
#include "cli/service/resources/command_context.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::zelda3 {
namespace {

using ::testing::HasSubstr;

// Helper: build a room surrounded by a 4-tile solid masonry perimeter
// (x in [0..3] U [60..63], y in [0..3] U [60..63]) and dry walkable floor
// (0x00) inside.
DungeonPathRoomInput MakeWalledFloorRoom(int room_id) {
  DungeonPathRoomInput room;
  room.room_id = room_id;
  room.has_collision_maps = true;
  room.upper_collision.fill(0x00);
  room.lower_collision.fill(0x01);
  for (int y = 0; y < 64; ++y) {
    for (int x = 0; x < 64; ++x) {
      if (x < 4 || x >= 60 || y < 4 || y >= 60) {
        room.upper_collision[static_cast<size_t>(y * 64 + x)] = 0x01;
      }
    }
  }
  return room;
}

void FillRectAttr(DungeonPathRoomInput& room, int x0, int y0, int x1, int y1,
                  uint8_t attr) {
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      if (x >= 0 && x < 64 && y >= 0 && y < 64) {
        room.upper_collision[static_cast<size_t>(y * 64 + x)] = attr;
      }
    }
  }
}

void SetRail(DungeonPathRoomInput& room, int x, int y, uint8_t tile) {
  room.custom_collision.SetOverride(static_cast<size_t>(y * 64 + x), tile);
}

void AddHorizRail(DungeonPathRoomInput& room, int x0, int x1, int y,
                  bool cap_west, bool cap_east) {
  for (int x = x0; x <= x1; ++x) {
    uint8_t tile = 0xB0;
    if (cap_west && x == x0) {
      tile = 0xB9;
    } else if (cap_east && x == x1) {
      tile = 0xBA;
    }
    SetRail(room, x, y, tile);
  }
  for (int x = x0; x <= x1; x += 2) {
    room.objects.emplace_back(0x31, static_cast<uint8_t>(x),
                              static_cast<uint8_t>(y), 7, 0);
  }
}

void AddVertRail(DungeonPathRoomInput& room, int x, int y0, int y1,
                 bool cap_north, bool cap_south) {
  for (int y = y0; y <= y1; ++y) {
    uint8_t tile = 0xB1;
    if (cap_north && y == y0) {
      tile = 0xB7;
    } else if (cap_south && y == y1) {
      tile = 0xB8;
    }
    SetRail(room, x, y, tile);
  }
  for (int y = y0; y <= y1; y += 2) {
    room.objects.emplace_back(0x31, static_cast<uint8_t>(x),
                              static_cast<uint8_t>(y), 6, 0);
  }
}

Room::Door MakeDoor(uint8_t position, DoorDirection dir, uint8_t raw_type) {
  const uint8_t b1 = static_cast<uint8_t>(((position & 0x0F) << 4) |
                                          (static_cast<uint8_t>(dir) & 0x03));
  return Room::Door::FromRomBytes(b1, raw_type);
}

int CountFindings(const std::vector<DungeonPathAuditFinding>& findings,
                  const std::string& code) {
  int count = 0;
  for (const auto& f : findings) {
    if (f.code == code) {
      ++count;
    }
  }
  return count;
}

// ---------------------------------------------------------------------------
// 1. Cart bypass on foot vs wide chasm requiring cart
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditTest, DetectsCartBypassOnFootAroundPitWithWitnessPath) {
  // Room 0x97 style: horizontal rail bridges a pit at x=24..31, y=40..54,
  // but rows y=20..39 are dry sand so Link can walk around the pit on foot!
  auto room = MakeWalledFloorRoom(0x97);
  FillRectAttr(room, 24, 40, 31, 59, 0x20);  // Pit on bottom half only
  AddHorizRail(room, 14, 42, 48, /*cap_west=*/true, /*cap_east=*/true);

  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  const auto& audit = report.rooms[0];

  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_on_foot"), 1);
  ASSERT_EQ(audit.portal_pairs.size(), 1u);
  EXPECT_EQ(audit.portal_pairs[0].min_capability, PathCapability::kFoot);
  EXPECT_TRUE(audit.portal_pairs[0].cart_connected);
  EXPECT_TRUE(audit.portal_pairs[0].cart_crosses_hazard);
  EXPECT_FALSE(audit.portal_pairs[0].witness_path.empty());
  EXPECT_EQ(audit.portal_pairs[0].witness_path.front().mode, "start");
}

TEST(DungeonPathAuditTest, FourTileFullChasmRequiresCartWithZeroBypasses) {
  // Seal the entire north-south corridor with a 4-tile-wide chasm (x=28..31,
  // 32px) from wall to wall: foot blocked, Roc's Feather (span=3) blocked,
  // minecart required!
  auto room = MakeWalledFloorRoom(0x97);
  FillRectAttr(room, 28, 4, 31, 59, 0x20);  // 4-tile chasm (32px)
  AddHorizRail(room, 14, 42, 48, /*cap_west=*/true, /*cap_east=*/true);

  DungeonPathAuditOptions opts;
  opts.feather_span_tiles = 3;
  const auto report = AuditDungeonPaths({room}, opts);
  ASSERT_EQ(report.rooms.size(), 1u);
  const auto& audit = report.rooms[0];

  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_with_feather"), 0);
  EXPECT_EQ(CountFindings(audit.findings, "unreachable_portal"), 0);
  ASSERT_EQ(audit.portal_pairs.size(), 1u);
  EXPECT_EQ(audit.portal_pairs[0].min_capability,
            PathCapability::kFootFeatherCart);
  EXPECT_TRUE(audit.portal_pairs[0].cart_crosses_hazard);
  EXPECT_FALSE(audit.portal_pairs[0].witness_path.empty());
}

TEST(DungeonPathAuditTest,
     SparseVisualStraightTrackCoastsOverWideChasmMatchingOracleRuntime) {
  // Real Oracle rooms (e.g. $097/$098) place custom collision stops at the
  // ends and rely on visual 0x31 straight track objects across the chasm.
  auto room = MakeWalledFloorRoom(0x97);
  FillRectAttr(room, 20, 4, 35, 59, 0x20);  // 16-tile wide chasm
  for (int x = 14; x <= 42; x += 2) {
    room.objects.emplace_back(0x31, static_cast<uint8_t>(x), 48,
                              (x >= 20 && x <= 34) ? 0 : 7, 0);
  }
  // Sparse collision: only StopWest (14,48) and StopEast (42,48).
  SetRail(room, 14, 48, 0xB9);
  SetRail(room, 42, 48, 0xBA);

  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(CountFindings(report.rooms[0].findings, "unreachable_portal"), 0);
  EXPECT_EQ(CountFindings(report.rooms[0].findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(report.rooms[0].findings, "cart_bypass_with_feather"),
            0);
  ASSERT_EQ(report.rooms[0].portal_pairs.size(), 1u);
  EXPECT_EQ(report.rooms[0].portal_pairs[0].min_capability,
            PathCapability::kFootFeatherCart);
  EXPECT_TRUE(report.rooms[0].portal_pairs[0].cart_connected);
  EXPECT_TRUE(report.rooms[0].portal_pairs[0].cart_crosses_hazard);
}

TEST(DungeonPathAuditTest,
     EvenAnchorCornerWithSparseStraightRunConnectsAcrossChasm) {
  // Reproduce preview_097_v4 topology: horizontal sparse track from (48,48)
  // across a 4-tile chasm to even-anchor CornerBL (8,48) [8..9, 48..49], then
  // north to StopNorth (8,41), with NW canyon pinch sealing the BL pocket.
  auto room = MakeWalledFloorRoom(0x97);
  FillRectAttr(room, 14, 4, 17, 59, 0x20);  // 4-tile chasm sealing west pocket
  for (int x = 10; x <= 48; x += 2) {
    room.objects.emplace_back(0x31, static_cast<uint8_t>(x), 48, 0, 0);
  }
  room.objects.emplace_back(0x31, 8, 48, 10, 0);  // CornerBL (N, E)
  // Overlapping 1-tile (41,42) then 44, 46 pieces cover y=41..47 contiguously
  // (matching the real $097 west spur layout).
  for (int y : {41, 42, 44, 46}) {
    room.objects.emplace_back(0x31, 8, static_cast<uint8_t>(y), 6, 0);
  }
  // Sparse collision: StopEast (48,48), CornerBL (8,48), StopNorth (8,41).
  SetRail(room, 48, 48, 0xBA);
  SetRail(room, 8, 48, 0xB3);
  SetRail(room, 8, 41, 0xB7);

  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(CountFindings(report.rooms[0].findings, "unreachable_portal"), 0);
  EXPECT_EQ(CountFindings(report.rooms[0].findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(report.rooms[0].findings, "cart_bypass_with_feather"),
            0);
  ASSERT_EQ(report.rooms[0].portal_pairs.size(), 1u);
  EXPECT_EQ(report.rooms[0].portal_pairs[0].min_capability,
            PathCapability::kFootFeatherCart);
  EXPECT_TRUE(report.rooms[0].portal_pairs[0].cart_connected);
  EXPECT_TRUE(report.rooms[0].portal_pairs[0].cart_crosses_hazard);
}

// ---------------------------------------------------------------------------
// 2. Roc's Feather bypass boundary (3-tile pit jumpable vs 4-tile chasm)
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditTest, DetectsCartBypassWithFeatherOnThreeTilePit) {
  // 3-tile pit (x=28..30, 24px) blocks walking on foot, but is jumpable with
  // Roc's Feather (default --feather-span=3).
  auto room = MakeWalledFloorRoom(0x87);
  FillRectAttr(room, 28, 4, 30, 59, 0x20);  // 3-tile pit (24px)
  AddHorizRail(room, 14, 42, 48, /*cap_west=*/true, /*cap_east=*/true);

  DungeonPathAuditOptions opts;
  opts.feather_span_tiles = 3;
  const auto report = AuditDungeonPaths({room}, opts);
  ASSERT_EQ(report.rooms.size(), 1u);
  const auto& audit = report.rooms[0];

  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_with_feather"), 1);
  ASSERT_EQ(audit.portal_pairs.size(), 1u);
  EXPECT_EQ(audit.portal_pairs[0].min_capability, PathCapability::kFootFeather);

  bool saw_feather_jump = false;
  for (const auto& step : audit.portal_pairs[0].witness_path) {
    if (step.mode == "feather_jump") {
      saw_feather_jump = true;
      break;
    }
  }
  EXPECT_TRUE(saw_feather_jump);

  // Reducing --feather-span to 2 makes the 3-tile pit cart-only!
  opts.feather_span_tiles = 2;
  const auto tight_report = AuditDungeonPaths({room}, opts);
  EXPECT_EQ(
      CountFindings(tight_report.rooms[0].findings, "cart_bypass_with_feather"),
      0);
  EXPECT_EQ(tight_report.rooms[0].portal_pairs[0].min_capability,
            PathCapability::kFootFeatherCart);
}

// ---------------------------------------------------------------------------
// 3. Unreachable portal detection
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditTest, DetectsBoxedOffUnreachableStairPortal) {
  // Reproduce $077 NW blocks boxing off Stair A (7,4) from the rest of the room.
  auto room = MakeWalledFloorRoom(0x77);
  // Solid wall ring around NW corner (4..12, 4..12) sealing the stair inside.
  FillRectAttr(room, 4, 12, 13, 13, 0x01);
  FillRectAttr(room, 12, 4, 13, 13, 0x01);
  // Place stair object 0x138 (spiral stair) at (6,6) and a chest at (30,30).
  room.objects.emplace_back(0x138, 6, 6, 0, 0);
  room.objects.emplace_back(0xF99, 30, 30, 0, 0);
  room.objects.emplace_back(0xF99, 40, 30, 0, 0);

  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_GE(CountFindings(report.rooms[0].findings, "unreachable_portal"), 1);

  bool stair_unreachable = false;
  for (const auto& f : report.rooms[0].findings) {
    if (f.code == "unreachable_portal" &&
        f.from_portal_id.find("stair") != std::string::npos) {
      stair_unreachable = true;
      break;
    }
  }
  EXPECT_TRUE(stair_unreachable);
}

// ---------------------------------------------------------------------------
// 4. OOSD 0x80 (minecart.portal_open) & 0x81 (minecart.portal_shutter)
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditTest,
     IntraRoomOosd081ShutterBlocksFootAndFeatherButAllowsCart) {
  // Horizontal inner wall at y=28..37 splits the room into North and South
  // halves. Place an inner North-facing OOSD 0x81 cart-only shutter at pos 6
  // (anchor x=14, y=36 -> aperture x=15..16) with vertical rail on x=16 from
  // y=16..50.
  auto room = MakeWalledFloorRoom(0x98);
  FillRectAttr(room, 4, 28, 59, 37, 0x01);  // Solid inner quadrant wall
  room.doors.push_back(MakeDoor(/*position=*/6, DoorDirection::North,
                                kOosdMinecartPortalShutterDoorType));
  // North rail segment (16, 16..27) and South rail segment (16, 38..50)
  // approaching the 0x81 inner shutter on-axis (x=16 in [14..16]).
  AddVertRail(room, 16, 16, 27, /*cap_north=*/true, /*cap_south=*/false);
  AddVertRail(room, 16, 38, 50, /*cap_north=*/false, /*cap_south=*/true);

  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  const auto& audit = report.rooms[0];

  EXPECT_EQ(CountFindings(audit.findings, "door_cart_mismatch"), 0);
  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_with_feather"), 0);

  // StopNorth (16,16) <-> StopSouth (16,50) MUST require cart!
  bool checked_pair = false;
  for (const auto& pair : audit.portal_pairs) {
    if (pair.from_portal_id.find("stop_0xB7") != std::string::npos &&
        pair.to_portal_id.find("stop_0xB8") != std::string::npos) {
      checked_pair = true;
      EXPECT_EQ(pair.min_capability, PathCapability::kFootFeatherCart);
      EXPECT_TRUE(pair.cart_connected);
      EXPECT_TRUE(pair.cart_crosses_hazard);
    }
  }
  EXPECT_TRUE(checked_pair);
}

TEST(DungeonPathAuditTest,
     IntraRoomOosd080OpenPortalAllowsFootUnlessProtectedByChasm) {
  // Same inner wall at y=28..37, but with OOSD 0x80 (minecart.portal_open) on
  // dry sand (no pit) -> Link can walk straight through the open archway on
  // foot, triggering cart_bypass_on_foot!
  auto room = MakeWalledFloorRoom(0x98);
  FillRectAttr(room, 4, 28, 59, 37, 0x01);
  room.doors.push_back(MakeDoor(/*position=*/6, DoorDirection::North,
                                kOosdMinecartPortalOpenDoorType));
  AddVertRail(room, 16, 16, 27, /*cap_north=*/true, /*cap_south=*/false);
  AddVertRail(room, 16, 38, 50, /*cap_north=*/false, /*cap_south=*/true);

  const auto dry_report = AuditDungeonPaths({room});
  ASSERT_EQ(dry_report.rooms.size(), 1u);
  EXPECT_EQ(CountFindings(dry_report.rooms[0].findings, "door_cart_mismatch"),
            0);
  EXPECT_GE(CountFindings(dry_report.rooms[0].findings, "cart_bypass_on_foot"),
            1);

  // Now protect the north approach of the 0x80 archway with a 4-tile pit
  // (y=22..25) -> foot & Feather are blocked; cart is required!
  FillRectAttr(room, 4, 22, 59, 25, 0x20);
  const auto pit_report = AuditDungeonPaths({room});
  EXPECT_EQ(CountFindings(pit_report.rooms[0].findings, "cart_bypass_on_foot"),
            0);
  EXPECT_EQ(
      CountFindings(pit_report.rooms[0].findings, "cart_bypass_with_feather"),
      0);
}

TEST(DungeonPathAuditTest,
     InterRoomPairedOosd081ShuttersAllowCartAcrossBorderAndBlockFoot) {
  // Room 0x97 (West) <-> Room 0x98 (East) paired on y=48 (E pos 8 <-> W pos 2,
  // aperture y=48..49) via OOSD 0x81 cart-only shutters.
  auto r97 = MakeWalledFloorRoom(0x97);
  r97.doors.push_back(MakeDoor(/*position=*/8, DoorDirection::East,
                               kOosdMinecartPortalShutterDoorType));
  AddHorizRail(r97, 46, 58, 48, /*cap_west=*/true, /*cap_east=*/false);

  auto r98 = MakeWalledFloorRoom(0x98);
  r98.doors.push_back(MakeDoor(/*position=*/2, DoorDirection::West,
                               kOosdMinecartPortalShutterDoorType));
  AddHorizRail(r98, 4, 18, 48, /*cap_west=*/false, /*cap_east=*/true);

  const auto report = AuditDungeonPaths({r97, r98});
  ASSERT_EQ(report.rooms.size(), 2u);
  EXPECT_EQ(CountFindings(report.all_findings, "door_cart_mismatch"), 0);
  EXPECT_EQ(CountFindings(report.all_findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(report.all_findings, "cart_bypass_with_feather"), 0);

  // Verify inter-room summary shows room 0x98's door is reachable ONLY via
  // cart from room 0x97!
  bool found_cart_crossing = false;
  for (const auto& pair : report.inter_room_pairs) {
    if (pair.from_room_id == 0x97 && pair.to_room_id == 0x98 &&
        pair.min_capability == PathCapability::kFootFeatherCart) {
      found_cart_crossing = true;
      break;
    }
  }
  EXPECT_TRUE(found_cart_crossing);
}

// ---------------------------------------------------------------------------
// 5. Door <-> Cart mismatch checks
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditTest, DetectsDoorCartMismatchForNonPortalAndMisaligned) {
  // Case A: Rail runs directly into a vanilla NormalDoor (0x00) at E pos 8
  // (anchor x=58, y=47 -> aperture y=48..49).
  auto r_vanilla = MakeWalledFloorRoom(0x97);
  r_vanilla.doors.push_back(
      MakeDoor(/*position=*/8, DoorDirection::East, 0x00));
  AddHorizRail(r_vanilla, 50, 62, 48, /*cap_west=*/true, /*cap_east=*/false);

  const auto rep_a = AuditDungeonPaths({r_vanilla});
  EXPECT_GE(CountFindings(rep_a.rooms[0].findings, "door_cart_mismatch"), 1);

  // Case B: OOSD 0x81 shutter at E pos 8 (aperture y=48..49) with NO rail.
  auto r_no_rail = MakeWalledFloorRoom(0x98);
  r_no_rail.doors.push_back(MakeDoor(/*position=*/8, DoorDirection::East,
                                     kOosdMinecartPortalShutterDoorType));
  const auto rep_b = AuditDungeonPaths({r_no_rail});
  EXPECT_GE(CountFindings(rep_b.rooms[0].findings, "door_cart_mismatch"), 1);

  // Case C: Outer 0x81 shutter in 0x97 paired with vanilla 0x00 door in 0x98.
  auto r97 = MakeWalledFloorRoom(0x97);
  r97.doors.push_back(MakeDoor(/*position=*/8, DoorDirection::East,
                               kOosdMinecartPortalShutterDoorType));
  AddHorizRail(r97, 46, 58, 48, /*cap_west=*/true, /*cap_east=*/false);

  auto r98 = MakeWalledFloorRoom(0x98);
  r98.doors.push_back(MakeDoor(/*position=*/2, DoorDirection::West, 0x00));

  const auto rep_c = AuditDungeonPaths({r97, r98});
  EXPECT_GE(CountFindings(rep_c.rooms[0].findings, "door_cart_mismatch"), 1);
}

// ---------------------------------------------------------------------------
// 5b. N/S paired 0x81 shutters ($097 N pos0 <-> $087 S pos6, x=16 rail)
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditTest,
     InterRoomNorthSouthPairedOosd081ShuttersAreCartOnlyAndAxisAligned) {
  // $087 is directly north of $097. N pos0 anchor (14,4) pairs with S pos6
  // anchor (14,58); aperture x=15..16, aligned rail x in [14..16].
  auto r97 = MakeWalledFloorRoom(0x97);
  r97.doors.push_back(MakeDoor(/*position=*/0, DoorDirection::North,
                               kOosdMinecartPortalShutterDoorType));
  AddVertRail(r97, 16, 5, 30, /*cap_north=*/false, /*cap_south=*/true);

  auto r87 = MakeWalledFloorRoom(0x87);
  r87.doors.push_back(MakeDoor(/*position=*/6, DoorDirection::South,
                               kOosdMinecartPortalShutterDoorType));
  AddVertRail(r87, 16, 40, 60, /*cap_north=*/true, /*cap_south=*/false);

  const auto report = AuditDungeonPaths({r97, r87});
  ASSERT_EQ(report.rooms.size(), 2u);
  EXPECT_EQ(CountFindings(report.all_findings, "door_cart_mismatch"), 0);
  EXPECT_EQ(CountFindings(report.all_findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(report.all_findings, "cart_bypass_with_feather"), 0);

  bool found_cart_crossing = false;
  for (const auto& pair : report.inter_room_pairs) {
    if (pair.from_room_id == 0x97 && pair.to_room_id == 0x87 &&
        pair.min_capability == PathCapability::kFootFeatherCart) {
      found_cart_crossing = true;
      break;
    }
  }
  EXPECT_TRUE(found_cart_crossing);

  // Shifting the $087 rail to x=20 (outside the [14..16] slot) is a mismatch.
  auto r87_bad = MakeWalledFloorRoom(0x87);
  r87_bad.doors.push_back(MakeDoor(/*position=*/6, DoorDirection::South,
                                   kOosdMinecartPortalShutterDoorType));
  AddVertRail(r87_bad, 20, 40, 60, /*cap_north=*/true, /*cap_south=*/false);
  const auto bad_report = AuditDungeonPaths({r97, r87_bad});
  EXPECT_GE(CountFindings(bad_report.all_findings, "door_cart_mismatch"), 1);
}

TEST(DungeonPathAuditTest,
     CrystalPegDown0x66WalkableWhilePegUp0x67BlocksFootAndWideFeather) {
  auto make_peg_room = [](uint8_t tile_attr, int width) {
    auto room = MakeWalledFloorRoom(0xB9);
    room.doors.push_back(MakeDoor(/*position=*/2, DoorDirection::West, 0x00));
    room.doors.push_back(MakeDoor(/*position=*/8, DoorDirection::East, 0x00));
    FillRectAttr(room, 28, 4, 28 + width - 1, 59, tile_attr);
    return room;
  };

  auto find_door_pair = [](const DungeonPathAuditReport& rep) {
    for (const auto& pair : rep.rooms[0].portal_pairs) {
      if (pair.from_portal_id.find("door_W") != std::string::npos &&
          pair.to_portal_id.find("door_E") != std::string::npos) {
        return pair.min_capability;
      }
    }
    return PathCapability::kUnreachable;
  };

  DungeonPathAuditOptions opts;
  opts.feather_span_tiles = 3;

  // 0x66 (Crystal peg down / Orange 0x00B9) is lowered at entry ($7EC172 == 0)
  // and therefore walkable on foot regardless of barrier width.
  EXPECT_EQ(find_door_pair(AuditDungeonPaths({make_peg_room(0x66, 4)}, opts)),
            PathCapability::kFoot);

  // 0x67 (Crystal peg up / Blue 0x00B8) is raised at entry: 4 tiles exceeds
  // feather_span_tiles=3 (unreachable), while 2 tiles is Feather-jumpable.
  EXPECT_EQ(find_door_pair(AuditDungeonPaths({make_peg_room(0x67, 4)}, opts)),
            PathCapability::kUnreachable);
  EXPECT_EQ(find_door_pair(AuditDungeonPaths({make_peg_room(0x67, 2)}, opts)),
            PathCapability::kFootFeather);
}

// ---------------------------------------------------------------------------
// 6. CLI DungeonPathAuditCommandHandler end-to-end JSON & text tests
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditCliTest, ValidateArgsAndRunOnSyntheticRom) {
  cli::handlers::DungeonPathAuditCommandHandler handler;
  EXPECT_FALSE(handler.ValidateArgs(cli::resources::ArgumentParser({})).ok());
  EXPECT_TRUE(
      handler.ValidateArgs(cli::resources::ArgumentParser({"--room=0x25"}))
          .ok());
  EXPECT_TRUE(handler
                  .ValidateArgs(cli::resources::ArgumentParser(
                      {"--rooms=0x97,0x98", "--feather-span=3"}))
                  .ok());
  EXPECT_FALSE(handler
                   .ValidateArgs(cli::resources::ArgumentParser(
                       {"--room=0x25", "--feather-span=99"}))
                   .ok());

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  std::string json_out;
  ASSERT_TRUE(handler
                  .Run({"--room=0x25", "--feather-span=3", "--format=json"},
                       &rom, &json_out)
                  .ok());
  EXPECT_THAT(json_out, HasSubstr("\"feather_span_tiles\": 3"));
  EXPECT_THAT(json_out, HasSubstr("\"rooms_emitted\": 1"));
  EXPECT_THAT(json_out, HasSubstr("\"status\": \"success\""));

  std::string text_out;
  ASSERT_TRUE(
      handler.Run({"--room=0x25", "--format=text"}, &rom, &text_out).ok());
  EXPECT_THAT(text_out, HasSubstr("Dungeon Path Audit"));
}

}  // namespace
}  // namespace yaze::zelda3
