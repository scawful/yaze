#include "zelda3/dungeon/dungeon_design_audit.h"

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_pattern.h"

namespace yaze::zelda3 {
namespace {

DungeonDesignObject Object(int id, int x, int y, int layer = 0, int order = 0,
                           int stair_slot = -1) {
  DungeonDesignObject object;
  object.id = id;
  object.x = x;
  object.y = y;
  object.layer = layer;
  object.order = order;
  object.stair_slot = stair_slot;
  return object;
}

DungeonDesignObject BoundedObject(int id, int x, int y, int w, int h,
                                  int order = 0) {
  DungeonDesignObject object = Object(id, x, y, 0, order);
  object.has_bounds = true;
  object.bx = x;
  object.by = y;
  object.bw = w;
  object.bh = h;
  return object;
}

DungeonDesignSprite Sprite(int index, int id, int x = 0, int y = 0) {
  DungeonDesignSprite sprite;
  sprite.index = index;
  sprite.id = id;
  sprite.x = x;
  sprite.y = y;
  return sprite;
}

DungeonDesignRoomInput Room(int room_id) {
  DungeonDesignRoomInput room;
  room.room_id = room_id;
  return room;
}

DungeonDesignAuditReport Audit(const std::vector<DungeonDesignRoomInput>& rooms,
                               std::set<int> report_rooms,
                               std::set<std::string> rules = {}) {
  DungeonDesignAuditOptions options;
  options.rules = std::move(rules);
  return AuditDungeonDesign(rooms, report_rooms, options);
}

size_t CountRule(const DungeonDesignAuditReport& report,
                 const std::string& rule) {
  return static_cast<size_t>(std::count_if(
      report.findings.begin(), report.findings.end(),
      [&](const DungeonDesignFinding& f) { return f.rule == rule; }));
}

TEST(DungeonDesignAuditTest, ListsExactlyTheEightCoreRules) {
  const auto& rules = DungeonDesignAuditRuleIds();
  EXPECT_EQ(rules.size(), 8u);
  const std::set<std::string> expected = {"ceiling_oob_wrap",
                                          "spiral_stair_anchor_mismatch",
                                          "room_tag_contention_or_deadlock",
                                          "freezor_missing_wall_socket",
                                          "puzzle_grid_parity_violation",
                                          "door_seam_and_duplicate_slot",
                                          "pot_item_parity_drift",
                                          "sprite_slot_order_conflict"};
  EXPECT_EQ(std::set<std::string>(rules.begin(), rules.end()), expected);
}

TEST(DungeonDesignAuditTest, CleanRoomHasNoFindingsAndReportsUnmodeledChecks) {
  auto room = Room(0x10);
  room.objects.push_back(BoundedObject(0x0C0, 0, 0, 4, 4));
  const auto report = Audit({room}, {0x10});
  EXPECT_TRUE(report.findings.empty());
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(report.rooms[0].object_count, 1);
  EXPECT_EQ(report.error_count, 0);
  EXPECT_FALSE(report.unmodeled_checks.empty());
}

TEST(DungeonDesignAuditTest, CeilingWrapsPastRow63AndColumn63) {
  auto room = Room(0x10);
  room.objects.push_back(BoundedObject(0x0C0, 60, 10, 8, 4));  // x+w = 68
  room.objects.push_back(BoundedObject(0x0C0, 10, 62, 4, 4));  // y+h = 66
  room.objects.push_back(BoundedObject(0x0C0, 60, 60, 4, 4));  // exactly 64: ok
  const auto report = Audit({room}, {0x10});
  EXPECT_EQ(CountRule(report, kRuleCeilingOobWrap), 2u);
  EXPECT_EQ(report.error_count, 2);
  EXPECT_EQ(report.findings[0].x, 60);
  EXPECT_EQ(report.findings[1].y, 62);
}

TEST(DungeonDesignAuditTest, CeilingWithoutBoundsAssumesFourByFourFootprint) {
  auto room = Room(0x10);
  room.objects.push_back(Object(0x0C0, 62, 0));
  EXPECT_EQ(CountRule(Audit({room}, {0x10}), kRuleCeilingOobWrap), 1u);
}

TEST(DungeonDesignAuditTest, SpiralStairNeedsHostWallBeforeIt) {
  auto room = Room(0x10);
  room.objects.push_back(Object(0x138, 20, 20, 0, 5));
  EXPECT_EQ(CountRule(Audit({room}, {0x10}), kRuleSpiralStairAnchorMismatch),
            1u);

  room.objects.push_back(Object(0x001, 18, 20, 0, 6));  // After the stair.
  EXPECT_EQ(CountRule(Audit({room}, {0x10}), kRuleSpiralStairAnchorMismatch),
            1u);

  room.objects.push_back(Object(0x001, 18, 20, 0, 2));  // Before the stair.
  EXPECT_EQ(CountRule(Audit({room}, {0x10}), kRuleSpiralStairAnchorMismatch),
            0u);
}

TEST(DungeonDesignAuditTest, SpiralStairPairsAcrossRoomsAndComparesAnchorX) {
  auto upper = Room(0x55);
  upper.stair_targets = {0x80, -1, -1, -1};
  upper.objects.push_back(Object(0x001, 10, 10, 0, 0));
  upper.objects.push_back(Object(0x138, 12, 12, 0, 1, 0));
  auto lower = Room(0x80);
  lower.stair_targets = {0x55, -1, -1, -1};
  lower.objects.push_back(Object(0x001, 10, 10, 0, 0));
  lower.objects.push_back(
      Object(0x139, 14, 12, 0, 1, 0));  // 2 tile8 = 16px off

  auto report = Audit({upper, lower}, {0x55});
  ASSERT_EQ(CountRule(report, kRuleSpiralStairAnchorMismatch), 1u);
  EXPECT_EQ(report.findings[0].related_room_id, 0x80);
  EXPECT_NE(report.findings[0].message.find("anchor_x=12"), std::string::npos);

  lower.objects.back().x = 12;
  report = Audit({upper, lower}, {0x55});
  EXPECT_EQ(CountRule(report, kRuleSpiralStairAnchorMismatch), 0u);

  // A stair whose target links elsewhere is not a pair and is not compared.
  lower.objects.back().x = 14;
  lower.stair_targets = {0x20, -1, -1, -1};
  report = Audit({upper, lower}, {0x55});
  EXPECT_EQ(CountRule(report, kRuleSpiralStairAnchorMismatch), 0u);
}

TEST(DungeonDesignAuditTest,
     ComparesOnlyTheStairsThatReturnThroughMatchingSlots) {
  auto gallery = Room(0xCC);
  gallery.stair_targets = {0xDC, 0x12F, -1, -1};
  gallery.objects = {Object(0x001, 0, 0), Object(0x139, 9, 6, 0, 1, 0),
                     Object(0x139, 50, 41, 0, 2, 1)};
  auto estate = Room(0xDC);
  estate.stair_targets = {0xCC, 0xAE, -1, -1};
  estate.objects = {Object(0x001, 0, 0), Object(0x138, 9, 6, 0, 1, 0),
                    Object(0x138, 50, 41, 0, 2, 1)};
  auto cellar = Room(0x12F);
  cellar.stair_targets = {0xCC, -1, -1, -1};
  cellar.objects = {Object(0x001, 0, 0), Object(0x138, 50, 41, 0, 1, 0)};
  EXPECT_EQ(Audit({gallery, estate, cellar}, {0xCC}).error_count, 0);

  // An unrelated estate stair at x=50 must not hide the real mismatch.
  gallery.objects[1].x = 50;
  EXPECT_EQ(Audit({gallery, estate, cellar}, {0xCC}).error_count, 1);
  gallery.objects[1].stair_slot = -1;
  const auto unresolved = Audit({gallery, estate, cellar}, {0xCC});
  EXPECT_EQ(unresolved.error_count, 0);
  EXPECT_EQ(unresolved.warning_count, 1);
}

TEST(DungeonDesignAuditTest, SpiralStairPartnerMissingIsAWarning) {
  auto upper = Room(0x55);
  upper.stair_targets = {0x80, -1, -1, -1};
  upper.objects.push_back(Object(0x001, 10, 10, 0, 0));
  upper.objects.push_back(Object(0x138, 12, 12, 0, 1, 0));
  auto lower = Room(0x80);
  lower.stair_targets = {0x55, -1, -1, -1};
  const auto report = Audit({upper, lower}, {0x55});
  ASSERT_EQ(report.findings.size(), 1u);
  EXPECT_EQ(report.findings[0].severity, DungeonDesignSeverity::kWarning);
  EXPECT_EQ(report.warning_count, 1);
}

TEST(DungeonDesignAuditTest, RoomTagsContendAndDeadlock) {
  auto room = Room(0x20);
  room.tag1 = 0x04;
  room.tag2 = 0x08;
  EXPECT_EQ(CountRule(Audit({room}, {0x20}), kRuleRoomTagContentionOrDeadlock),
            1u);

  room.tag1 = 0x08;
  room.tag2 = 0x00;
  EXPECT_EQ(CountRule(Audit({room}, {0x20}), kRuleRoomTagContentionOrDeadlock),
            0u);

  room.tag1 = 0x16;
  EXPECT_EQ(CountRule(Audit({room}, {0x20}), kRuleRoomTagContentionOrDeadlock),
            1u);  // No switch, block or pot.
  DungeonDesignObject pot = Object(0xFAF, 4, 4);
  room.objects.push_back(pot);
  EXPECT_EQ(CountRule(Audit({room}, {0x20}), kRuleRoomTagContentionOrDeadlock),
            0u);
}

TEST(DungeonDesignAuditTest, Tag17AcceptsPushBlockSprites) {
  auto room = Room(0x20);
  room.tag2 = 0x17;
  EXPECT_EQ(CountRule(Audit({room}, {0x20}), kRuleRoomTagContentionOrDeadlock),
            1u);
  room.sprites.push_back(Sprite(0, 0xD5));
  EXPECT_EQ(CountRule(Audit({room}, {0x20}), kRuleRoomTagContentionOrDeadlock),
            0u);
}

TEST(DungeonDesignAuditTest, Tag33NeedsFourLightableTorches) {
  auto room = Room(0x20);
  room.tag1 = 0x33;
  for (int i = 0; i < 3; ++i) {
    DungeonDesignObject torch = Object(0x150, 4 * i, 4);
    torch.is_torch = true;
    room.objects.push_back(torch);
  }
  // Wall lamps (0x120) never count toward tag 0x33.
  room.objects.push_back(Object(0x120, 30, 4));
  auto report = Audit({room}, {0x20});
  ASSERT_EQ(CountRule(report, kRuleRoomTagContentionOrDeadlock), 1u);
  EXPECT_NE(report.findings[0].message.find("0x120"), std::string::npos);

  DungeonDesignObject fourth = Object(0x150, 20, 4);
  fourth.is_torch = true;
  room.objects.push_back(fourth);
  EXPECT_EQ(CountRule(Audit({room}, {0x20}), kRuleRoomTagContentionOrDeadlock),
            0u);
}

TEST(DungeonDesignAuditTest, FreezorNeedsOneToOneWallSocket) {
  auto room = Room(0x30);
  room.sprites.push_back(Sprite(0, 0xA1, 8, 6));  // tile8 (16,12)
  auto report = Audit({room}, {0x30});
  EXPECT_EQ(CountRule(report, kRuleFreezorMissingWallSocket), 1u);

  room.objects.push_back(Object(0xFF9, 16, 8));
  report = Audit({room}, {0x30});
  EXPECT_EQ(CountRule(report, kRuleFreezorMissingWallSocket), 0u);

  // Two Freezors cannot share one socket.
  room.sprites.push_back(Sprite(1, 0xA1, 8, 6));
  report = Audit({room}, {0x30});
  EXPECT_EQ(CountRule(report, kRuleFreezorMissingWallSocket), 1u);
}

TEST(DungeonDesignAuditTest, FreezorOrphanSocketAndConcaveCornerClearance) {
  auto room = Room(0x30);
  room.objects.push_back(Object(0xFF9, 16, 8));
  auto report = Audit({room}, {0x30});
  ASSERT_EQ(CountRule(report, kRuleFreezorMissingWallSocket), 1u);
  EXPECT_EQ(report.findings[0].severity, DungeonDesignSeverity::kWarning);

  room.sprites.push_back(Sprite(0, 0xA1, 8, 6));
  room.objects.push_back(Object(0x101, 17, 8));  // Adjacent concave corner.
  report = Audit({room}, {0x30});
  ASSERT_EQ(CountRule(report, kRuleFreezorMissingWallSocket), 1u);
  EXPECT_EQ(report.findings[0].severity, DungeonDesignSeverity::kError);
}

TEST(DungeonDesignAuditTest, PuzzleObjectsOnOddTilesNeedPushBlockRoom) {
  auto room = Room(0x40);
  room.objects.push_back(Object(0xF98, 11, 10));
  room.objects.push_back(Object(0x05E, 10, 11));
  room.objects.push_back(Object(0xFD0, 10, 10));  // Even: fine.
  EXPECT_EQ(CountRule(Audit({room}, {0x40}), kRulePuzzleGridParityViolation),
            0u);  // No $D5 block in the room.

  room.sprites.push_back(Sprite(0, 0xD5));
  EXPECT_EQ(CountRule(Audit({room}, {0x40}), kRulePuzzleGridParityViolation),
            2u);
}

TEST(DungeonDesignAuditTest, StopOverlappingWallOrPegIsAnError) {
  auto room = Room(0x40);
  room.objects.push_back(BoundedObject(0x05E, 10, 10, 2, 2));
  DungeonDesignObject wall = BoundedObject(0x001, 11, 10, 4, 4);
  wall.is_solid_scenery = true;
  room.objects.push_back(wall);
  const auto report = Audit({room}, {0x40});
  ASSERT_EQ(CountRule(report, kRulePuzzleGridParityViolation), 1u);
  EXPECT_EQ(report.findings[0].severity, DungeonDesignSeverity::kError);
}

TEST(DungeonDesignAuditTest, DuplicateDoorSlotIsAnError) {
  auto room = Room(0x30);
  room.doors.push_back({2, 1, 0x00});
  room.doors.push_back({2, 1, 0x18});
  room.doors.push_back({3, 1, 0x00});
  const auto report = Audit({room}, {0x30}, {"door_seam_and_duplicate_slot"});
  size_t duplicates = 0;
  for (const auto& f : report.findings) {
    if (f.message.find("share") != std::string::npos) {
      ++duplicates;
    }
  }
  EXPECT_EQ(duplicates, 1u);
}

TEST(DungeonDesignAuditTest, ExitMarkerAndNormalDoorUseOneSlot) {
  auto room = Room(0x147);
  room.doors = {{1, 1, 0}, {1, 1, 0x12}};
  EXPECT_EQ(
      CountRule(Audit({room}, {room.room_id}), kRuleDoorSeamAndDuplicateSlot),
      0u);
  room.doors.push_back({1, 1, 0x12});
  EXPECT_EQ(
      CountRule(Audit({room}, {room.room_id}), kRuleDoorSeamAndDuplicateSlot),
      1u);
}

// The writer's slot check and the audit must agree on every pair of records.
TEST(DungeonDesignAuditTest, MarkersShareASlotOnlyWithTheirFrames) {
  const std::set<std::pair<int, int>> allowed = {
      {0x00, 0x12}, {0x02, 0x12},                               // Exit marker.
      {0x00, 0x16}, {0x02, 0x16}, {0x40, 0x16}, {0x18, 0x16}};  // Layer swap.
  const std::vector<int> types = {0x00, 0x02, 0x0A, 0x12, 0x14, 0x16,
                                  0x18, 0x1C, 0x40, 0x44, 0x46};
  const auto slot_ok = [](const std::vector<int>& held, int added) {
    zelda3::Room room(0x30, nullptr);
    for (int type : held) {
      const auto [b1, b2] = DoorPositionManager::EncodeDoorBytes(
          2, DoorTypeFromRaw(static_cast<uint8_t>(type)), DoorDirection::South);
      room.AddDoor(zelda3::Room::Door::FromRomBytes(b1, b2));
    }
    return CheckDoorSlotOccupancy(room, DoorDirection::South, 2,
                                  DoorTypeFromRaw(static_cast<uint8_t>(added)),
                                  std::nullopt)
        .ok();
  };
  const auto audit_ok = [](const std::vector<int>& held) {
    auto room = Room(0x30);
    for (int type : held)
      room.doors.push_back({2, 1, type});
    const auto report = Audit({room}, {0x30}, {"door_seam_and_duplicate_slot"});
    return std::none_of(report.findings.begin(), report.findings.end(),
                        [](const auto& finding) {
                          return finding.message.find("share") !=
                                 std::string::npos;
                        });
  };
  for (int a : types) {
    for (int b : types) {
      SCOPED_TRACE(testing::Message() << std::hex << a << " + " << b);
      const bool expected = allowed.count({a, b}) || allowed.count({b, a});
      EXPECT_EQ(slot_ok({a}, b), expected);
      EXPECT_EQ(audit_ok({a, b}), expected);
      if (!expected)
        continue;
      for (int third : types) {
        SCOPED_TRACE(testing::Message() << "third " << std::hex << third);
        EXPECT_FALSE(slot_ok({a, b}, third));
        EXPECT_FALSE(audit_ok({a, b, third}));
      }
    }
  }
}

TEST(DungeonDesignAuditTest, CompiledDoorChecksTheActualReturnRoom) {
  auto source = Room(0x01);
  auto target = Room(0x50);
  source.doors = {{10, 1, 0x18, 0x50}, {10, 1, 0x16}};
  target.doors = {{4, 0, 0x18, 0x01}, {4, 0, 0x16}};
  EXPECT_EQ(DungeonDesignContextRooms(source, 0x128), (std::set<int>{0x50}));
  EXPECT_EQ(CountRule(Audit({source, target, Room(0x11)}, {0x01}),
                      kRuleDoorSeamAndDuplicateSlot),
            0u);
  target.doors[0].cardinal_target = 0x40;
  EXPECT_EQ(
      CountRule(Audit({source, target}, {0x01}), kRuleDoorSeamAndDuplicateSlot),
      1u);
}

TEST(DungeonDesignAuditTest, ExitSlotDoesNotNeedOrSupplyAReturnDoor) {
  auto upper = Room(0x31);
  auto lower = Room(0x41);
  for (int type : {0x00, 0x02}) {
    upper.doors = {{10, 1, type}, {10, 1, 0x12}};
    lower.doors.clear();
    EXPECT_EQ(CountRule(Audit({upper, lower}, {0x31, 0x41}),
                        kRuleDoorSeamAndDuplicateSlot),
              0u);
    lower.doors.push_back({4, 0, type});
    const auto report = Audit({upper, lower}, {0x31, 0x41});
    ASSERT_EQ(CountRule(report, kRuleDoorSeamAndDuplicateSlot), 1u);
    EXPECT_EQ(report.findings.front().room_id, 0x41);
    upper.doors.back().type = 0x16;
    EXPECT_EQ(CountRule(Audit({upper, lower}, {0x31, 0x41}),
                        kRuleDoorSeamAndDuplicateSlot),
              0u);
  }
}

TEST(DungeonDesignAuditTest, DoorSeamPartnerPositionAndShutterSymmetry) {
  // Room 0x31's south wall meets room 0x41's north wall.
  auto upper = Room(0x31);
  upper.doors.push_back({2, 1, 0x00});  // South, pos 2.
  auto lower = Room(0x41);
  lower.doors.push_back({4, 0, 0x00});  // North, pos 4: misaligned.
  auto report = Audit({upper, lower}, {0x31, 0x41});
  // A misaligned seam is reported once, from the lower-numbered room.
  EXPECT_EQ(CountRule(report, kRuleDoorSeamAndDuplicateSlot), 1u);
  size_t errors = 0;
  for (const auto& f : report.findings) {
    if (f.severity == DungeonDesignSeverity::kError) {
      ++errors;
    }
  }
  EXPECT_EQ(errors, 1u);

  lower.doors[0].position = 2;
  report = Audit({upper, lower}, {0x31, 0x41});
  EXPECT_EQ(CountRule(report, kRuleDoorSeamAndDuplicateSlot), 0u);

  lower.doors[0].type = 0x18;  // Shutter on only one side.
  report = Audit({upper, lower}, {0x31, 0x41});
  ASSERT_EQ(CountRule(report, kRuleDoorSeamAndDuplicateSlot), 1u);
  EXPECT_EQ(report.findings[0].severity, DungeonDesignSeverity::kWarning);

  upper.doors[0].type = 0x18;
  report = Audit({upper, lower}, {0x31, 0x41});
  EXPECT_EQ(CountRule(report, kRuleDoorSeamAndDuplicateSlot), 0u);
}

TEST(DungeonDesignAuditTest, DoorSeamIgnoresExitsAndExpandedPortalPairs) {
  auto upper = Room(0x31);
  upper.doors.push_back({2, 1, 0x80});  // OOSD minecart.portal_open
  auto lower = Room(0x41);
  lower.doors.push_back({2, 0, 0x81});  // minecart.portal_shutter
  auto report = Audit({upper, lower}, {0x31, 0x41});
  ASSERT_EQ(CountRule(report, kRuleDoorSeamAndDuplicateSlot), 1u);

  lower.doors[0].type = 0x80;
  report = Audit({upper, lower}, {0x31, 0x41});
  EXPECT_EQ(CountRule(report, kRuleDoorSeamAndDuplicateSlot), 0u);

  auto exit_room = Room(0x31);
  exit_room.doors.push_back({2, 1, 0x0A});  // Fancy dungeon exit: unpaired.
  report = Audit({exit_room, Room(0x41)}, {0x31});
  EXPECT_EQ(CountRule(report, kRuleDoorSeamAndDuplicateSlot), 0u);
}

TEST(DungeonDesignAuditTest,
     DoorSeamMatchesCanonicalOuterSeamPlusMinusSixOffset) {
  // Real ROM encoding: room 0x058 east wall (dir 3, pos 8) meets room 0x059
  // west wall (dir 2, pos 2).
  auto west_room = Room(0x58);
  west_room.doors.push_back({8, 3, 0x00});
  auto east_room = Room(0x59);
  east_room.doors.push_back({2, 2, 0x00});
  auto report = Audit({west_room, east_room}, {0x58, 0x59});
  EXPECT_EQ(CountRule(report, kRuleDoorSeamAndDuplicateSlot), 0u);

  // Real ROM encoding: room 0x031 south wall (dir 1, pos 7) meets room 0x041
  // north wall (dir 0, pos 1).
  auto upper = Room(0x31);
  upper.doors.push_back({7, 1, 0x00});
  auto lower = Room(0x41);
  lower.doors.push_back({1, 0, 0x00});
  report = Audit({upper, lower}, {0x31, 0x41});
  EXPECT_EQ(CountRule(report, kRuleDoorSeamAndDuplicateSlot), 0u);

  // Shutter asymmetry still warns when paired across the +/-6 outer offset.
  upper.doors[0].type = 0x18;
  report = Audit({upper, lower}, {0x31, 0x41});
  ASSERT_EQ(CountRule(report, kRuleDoorSeamAndDuplicateSlot), 1u);
  EXPECT_EQ(report.findings[0].severity, DungeonDesignSeverity::kWarning);

  // Wrong lane on an outer wall still fails as an error.
  east_room.doors[0].position = 3;
  report = Audit({west_room, east_room}, {0x58, 0x59});
  ASSERT_EQ(CountRule(report, kRuleDoorSeamAndDuplicateSlot), 1u);
  EXPECT_EQ(report.findings[0].severity, DungeonDesignSeverity::kError);

  // Non-outer divider slots (South pos=2 vs North pos=8) must not pair as +/-6.
  auto bad_upper = Room(0x31);
  bad_upper.doors.push_back({2, 1, 0x00});
  auto bad_lower = Room(0x41);
  bad_lower.doors.push_back({8, 0, 0x00});
  report = Audit({bad_upper, bad_lower}, {0x31, 0x41});
  ASSERT_EQ(CountRule(report, kRuleDoorSeamAndDuplicateSlot), 1u);
  EXPECT_EQ(report.findings[0].severity, DungeonDesignSeverity::kError);
}

TEST(DungeonDesignAuditTest, PotItemsPairOneToOneWithPotObjects) {
  auto room = Room(0x50);
  room.objects.push_back(Object(0xFAF, 6, 6));
  EXPECT_EQ(CountRule(Audit({room}, {0x50}), kRulePotItemParityDrift), 1u);

  room.pot_items.push_back({6, 6, 0x01});
  EXPECT_EQ(CountRule(Audit({room}, {0x50}), kRulePotItemParityDrift), 0u);

  room.pot_items.push_back({30, 30, 0x01});  // Orphan.
  const auto report = Audit({room}, {0x50});
  ASSERT_EQ(CountRule(report, kRulePotItemParityDrift), 1u);
  EXPECT_EQ(report.findings[0].severity, DungeonDesignSeverity::kError);
  EXPECT_EQ(report.findings[0].x, 30);
}

TEST(DungeonDesignAuditTest, RepeatedPotRunsExpandPerCell) {
  auto room = Room(0x50);
  DungeonDesignObject run = Object(0x095, 4, 4);  // Downwards 2x2 pots.
  run.size = 2;                                   // size+1 = 3 pots.
  room.objects.push_back(run);
  room.pot_items.push_back({4, 4, 1});
  room.pot_items.push_back({4, 6, 1});
  auto report = Audit({room}, {0x50});
  ASSERT_EQ(CountRule(report, kRulePotItemParityDrift), 1u);
  EXPECT_EQ(report.findings[0].y, 8);  // Third pot at (4,8) has no entry.
}

TEST(DungeonDesignAuditTest, PotItemUnderOtherLiftableIsNotOrphaned) {
  auto room = Room(0x50);
  room.objects.push_back(Object(0xFAC, 10, 10));  // Big gray rock, 4x4.
  room.pot_items.push_back({11, 11, 0x01});
  EXPECT_EQ(CountRule(Audit({room}, {0x50}), kRulePotItemParityDrift), 0u);
}

TEST(DungeonDesignAuditTest, StatueBeforePushBlockLosesToStz0642) {
  auto room = Room(0x60);
  room.sprites.push_back(Sprite(1, 0x1C));
  room.sprites.push_back(Sprite(4, 0xD5));
  EXPECT_EQ(CountRule(Audit({room}, {0x60}), kRuleSpriteSlotOrderConflict), 1u);

  room.sprites[0].index = 5;  // Statue now runs first (higher slot).
  EXPECT_EQ(CountRule(Audit({room}, {0x60}), kRuleSpriteSlotOrderConflict), 0u);

  auto no_block = Room(0x61);
  no_block.sprites.push_back(Sprite(0, 0x1C));
  EXPECT_EQ(CountRule(Audit({no_block}, {0x61}), kRuleSpriteSlotOrderConflict),
            0u);
}

TEST(DungeonDesignAuditTest, RuleFilterAndReportRoomsRestrictOutput) {
  auto bad = Room(0x10);
  bad.objects.push_back(BoundedObject(0x0C0, 62, 0, 4, 4));
  bad.sprites.push_back(Sprite(0, 0x1C));
  bad.sprites.push_back(Sprite(1, 0xD5));
  auto other = Room(0x11);
  other.objects.push_back(BoundedObject(0x0C0, 62, 0, 4, 4));

  auto report = Audit({bad, other}, {0x10});
  EXPECT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(report.findings.size(), 2u);

  report = Audit({bad, other}, {0x10, 0x11}, {"ceiling_oob_wrap"});
  EXPECT_EQ(report.findings.size(), 2u);
  EXPECT_EQ(report.rules_run, std::vector<std::string>{"ceiling_oob_wrap"});

  report = Audit({bad, other}, {0x99});
  EXPECT_TRUE(report.rooms.empty());
}

TEST(DungeonDesignAuditTest, ContextRoomsCoverStairTargetsAndDoorNeighbors) {
  auto room = Room(0x31);
  room.stair_targets = {0x80, -1, 0x31, -1};
  room.doors.push_back({0, 1, 0x00});  // South -> 0x41.
  const auto context = DungeonDesignContextRooms(room, 0x128);
  EXPECT_TRUE(context.contains(0x80));
  EXPECT_TRUE(context.contains(0x41));
  EXPECT_FALSE(context.contains(0x31));
}

}  // namespace
}  // namespace yaze::zelda3
