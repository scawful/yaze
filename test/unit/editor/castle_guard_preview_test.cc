#include "app/editor/dungeon/castle_guard_preview.h"
#include "app/editor/dungeon/castle_guard_first_sight.h"
#include "app/editor/dungeon/castle_guard_sight_proposal.h"

#include <array>
#include <chrono>
#include <filesystem>

#include "gtest/gtest.h"

namespace yaze::editor::castle_guard {
namespace {

TEST(GuardSightProposalTest, DraftDoesNotChangeLiveDetection) {
  std::array<uint8_t, 4096> map{};
  const auto g = Resolve(0x64, 0x41, 0x11, 14, 6, 0);
  auto draft = CurrentSight(g);
  ASSERT_EQ(draft.reach, 80);
  EXPECT_EQ(CurrentSight(Resolve(0x64, 0x43, 0x13, 16, 25, 2)).reach, 88);
  auto check = [&](int dx, int dy, int layer = 0) {
    return DetectProfile(g, g.start, {g.start.x + dx, g.start.y + dy}, map,
                         layer, SightRule::kStepped, draft);
  };
  EXPECT_EQ(check(81, 0), Detection::kOutside);
  DragSightHandle(draft, 0, {100, 0});
  EXPECT_EQ(check(100, 0), Detection::kSight);
  EXPECT_EQ(check(101, 0), Detection::kOutside);
  EXPECT_EQ(check(100, 0, 1), Detection::kOutside);
  DragSightHandle(draft, 1, {16, -32});
  DragSightHandle(draft, 2, {100, 12});
  EXPECT_EQ(check(24, 32), Detection::kSight);
  EXPECT_EQ(check(25, 32), Detection::kOutside);
  EXPECT_EQ(check(25, 12), Detection::kSight);
  EXPECT_EQ(check(0, 0), Detection::kContact);
  map[13 * 64 + 35] = 1;
  EXPECT_EQ(check(100, 0), Detection::kHidden);
  map.fill(0);
  draft.facing = Facing::kWest;
  EXPECT_EQ(check(-100, 0), Detection::kSight);
  EXPECT_EQ(check(100, 0), Detection::kOutside);
  EXPECT_EQ(Detect(g, g.start, g.facing, {324, 96}, map), Detection::kOutside);
  const auto vertical = Resolve(0x14a, 0x42, 0, 23, 22, 0);
  draft.facing = Facing::kSouth;
  EXPECT_EQ(DetectProfile(vertical, vertical.start, {368, 440}, map, 0,
                          SightRule::kStepped, draft),
            Detection::kDoor);
  for (auto facing :
       {Facing::kEast, Facing::kWest, Facing::kNorth, Facing::kSouth}) {
    draft.facing = facing;
    DragSightHandle(draft, 0, SightOffset(facing, 180, 0));
    DragSightHandle(draft, 1, SightOffset(facing, 16, -1));
    DragSightHandle(draft, 2, SightOffset(facing, 128, 90));
    EXPECT_EQ(draft.reach, 128);
    EXPECT_EQ(draft.near_half, 8);
    EXPECT_EQ(draft.far_half, 64);
  }
}

TEST(GuardSightProposalTest, ColdReopenPreservesOtherNotesAndDeduplicates) {
  // A previous run's saved proposal would deduplicate the first stroke
  // and turn Undo into a removal of the unrelated note.
  const auto root =
      std::filesystem::path(testing::TempDir()) /
      ("guard-sight-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(std::filesystem::create_directory(root));
  struct DirectoryGuard {
    std::filesystem::path path;
    ~DirectoryGuard() {
      std::error_code ec;
      std::filesystem::remove_all(path, ec);
    }
  } cleanup{root};
  const auto path = root / "annotations.json";
  core::CanvasAnnotationStore store(path);
  ASSERT_TRUE(store.Load().ok());
  core::CanvasAnnotation other;
  other.target = {core::AnnotationTargetKind::kRoom, 0x14a};
  other.note = "Keep me";
  other.shapes.push_back({core::AnnotationShapeType::kMarker, {{3, 4}}});
  auto id = store.Add(other);
  ASSERT_TRUE(id.ok()) << id.status();
  auto g = Resolve(0x64, 0x41, 0x11, 14, 6, 0, 1);
  auto draft = CurrentSight(g);
  const std::string sha(40, 'a');
  auto save = [&]() {
    return SaveSightProposal(store, g, 0, 0x41, 0x11, draft, sha);
  };
  EXPECT_FALSE(save().ok());
  draft.reach = 112;
  draft.facing = Facing::kWest;
  auto note = save();
  ASSERT_TRUE(note.ok()) << note.status();
  ASSERT_EQ(save(), note);
  core::CanvasAnnotationStore reopened(path);
  ASSERT_TRUE(reopened.Load().ok());
  ASSERT_NE(reopened.Find(*id), nullptr);
  const auto* mark = reopened.Find(*note);
  ASSERT_NE(mark, nullptr);
  EXPECT_EQ(mark->status, core::AnnotationStatus::kOpen);
  EXPECT_EQ(mark->rom_sha1, sha);
  EXPECT_EQ(mark->target,
            (core::AnnotationTarget{core::AnnotationTargetKind::kRoom, 0x64}));
  EXPECT_EQ(mark->shapes.at(0).points.at(0), (core::AnnotationPoint{29, 13}));
  for (auto part :
       {"layer 1", "subtype $11", "east, reach 80", "west, reach 112"})
    EXPECT_NE(mark->note.find(part), std::string::npos);
  ASSERT_TRUE(store.Undo().ok());
  EXPECT_EQ(store.Find(*note), nullptr);
  EXPECT_NE(store.Find(*id), nullptr);
  ASSERT_TRUE(store.Redo().ok());
}

TEST(CastleGuardPreviewTest, FirstCheckFollowsMotionWithoutMovingTheAnchor) {
  std::array<uint8_t, 4096> map{};
  const auto g = Resolve(0x64, 0x41, 0x11, 14, 6, 0);
  const auto span = Travel(g, map);
  constexpr auto rule = SightRule::kStepped;
  const auto first = SightPose(g, span, Phase::kStart, true);
  EXPECT_EQ(first.start, (Point{225, 96}));
  EXPECT_EQ(first.spawn, (Point{224, 96}));
  EXPECT_EQ(Detect(g, g.start, g.facing, {243, 96}, map, 0, rule),
            Detection::kSight);
  EXPECT_EQ(Detect(first, first.start, first.facing, {243, 96}, map, 0, rule),
            Detection::kContact);
  EXPECT_EQ(SightPose(g, span, Phase::kStart, false).start, g.start);
  EXPECT_EQ(SightPose(g, Travel(g, {}), Phase::kStart, true).start, g.start);
  EXPECT_EQ(SightPose(g, span, Phase::kLastTurn, true).start.x, span.last);

  const auto post = Resolve(0x64, 0x43, 0x13, 16, 25, 2);
  EXPECT_EQ(SightPose(post, Travel(post, map), Phase::kStart, true).start,
            post.start);
  const auto vertical = Resolve(0x14a, 0x42, 0, 23, 18, 1);
  EXPECT_EQ(
      SightPose(vertical, Travel(vertical, map), Phase::kStart, true).start,
      (Point{368, 287}));
  map[36 * 64 + 47] = 1;
  const auto blocked =
      SightPose(vertical, Travel(vertical, map), Phase::kStart, true);
  EXPECT_EQ(blocked.start, vertical.start);
  EXPECT_EQ(blocked.facing, Facing::kSouth);
}

TEST(CastleGuardPreviewTest, DevFirstCheckRetainsThreePointContact) {
  std::array<uint8_t, 4096> map{};
  const auto g = Resolve(0x64, 0x41, 0x11, 14, 6, 0);
  const auto first = SightPose(g, Travel(g, map), Phase::kStart, true);
  EXPECT_EQ(Detect(first, first.start, first.facing, {243, 104}, map),
            Detection::kContact);
  EXPECT_EQ(Detect(first, first.start, first.facing, {206, 104}, map),
            Detection::kOutside);
  EXPECT_EQ(Detect(first, first.start, first.facing, {305, 104}, map),
            Detection::kSight);
  const auto legacy = Resolve(0x64, 0x41, 0, 15, 6, 0);
  EXPECT_EQ(SightPose(legacy, Travel(legacy, map), Phase::kStart, true).start,
            (Point{241, 128}));
  const auto wall = Resolve(0x64, 0x41, 0x11, 13, 6, 0);
  map[13 * 64 + 27] = 1;
  const auto turn = SightPose(wall, Travel(wall, map), Phase::kStart, true);
  EXPECT_EQ(turn.start, wall.start);
  EXPECT_EQ(turn.facing, Facing::kWest);
}

TEST(CastleGuardPreviewTest, BetaChecksCoverNearGuardAndDuringContact) {
  const auto g = Resolve(0x64, 0x41, 0x11, 15, 8, 0);
  std::array<uint8_t, 4096> map{};
  const auto beta = [&](Point link) {
    return Detect(g, g.start, g.facing, link, map, 0, SightRule::kStepped);
  };
  map[17 * 64 + 32] = 1;
  EXPECT_EQ(beta({320, 128}), Detection::kHidden);
  EXPECT_EQ(Detect(g, g.start, g.facing, {320, 128}, map), Detection::kSight);
  map[17 * 64 + 32] = 0x65;
  EXPECT_EQ(beta({320, 128}), Detection::kSight);
  map[17 * 64 + 30] = 1;
  EXPECT_EQ(beta({222, 128}), Detection::kHidden);
  EXPECT_EQ(Detect(g, g.start, g.facing, {222, 128}, map), Detection::kContact);
  map[17 * 64 + 30] = 0;
  EXPECT_EQ(beta({222, 128}), Detection::kContact);
  EXPECT_EQ(
      Detect(g, g.start, g.facing, {222, 128}, {}, 0, SightRule::kStepped),
      Detection::kUnknown);
}

TEST(CastleGuardPreviewTest, BetaSwitchesFromSevenToFifteenInteriorProbes) {
  const auto g = Resolve(0x64, 0x41, 0x11, 15, 8, 0);
  std::array<uint8_t, 4096> map{};
  map[16 * 64 + 31] = 1;
  const auto rule = SightRule::kStepped;
  EXPECT_EQ(Detect(g, g.start, g.facing, {272, 100}, map, 0, rule),
            Detection::kSight);
  EXPECT_EQ(Detect(g, g.start, g.facing, {273, 100}, map, 0, rule),
            Detection::kHidden);
  EXPECT_EQ(Detect(g, g.start, g.facing, {272, 100}, map, 1, rule),
            Detection::kOutside);
  const auto wing = Resolve(0x14a, 0x42, 0, 14, 27, 0);
  EXPECT_EQ(Detect(wing, wing.start, wing.facing, {224, 440}, {}, 0, rule),
            Detection::kDoor);
}

TEST(CastleGuardPreviewTest, LegacyStartIsDistinctFromAuthoredPosition) {
  const auto upper = Resolve(0x64, 0x41, 0, 15, 6, 0);
  EXPECT_EQ(upper.role, Role::kUpper);
  EXPECT_EQ(upper.spawn.y, 96);
  EXPECT_EQ(upper.start.y, 128);
  const auto lower = Resolve(0x64, 0x41, 0, 8, 22, 1);
  EXPECT_EQ(lower.role, Role::kLower);
  EXPECT_EQ(lower.start.y, 376);
  EXPECT_EQ(Resolve(0x64, 0x43, 0, 15, 26, 2).role, Role::kWarden);
  EXPECT_EQ(Resolve(0x64, 0x41, 0, 14, 6, 0).role, Role::kOrdinary);
  EXPECT_EQ(Travel(upper, {}).first, 64);
  EXPECT_EQ(Travel(lower, {}).last, 432);
  EXPECT_FALSE(upper.editable_span());
  EXPECT_FALSE(lower.editable_span());
}

// Returned control 1: same subtype, different job after a replacement.
TEST(CastleGuardPreviewTest, ReplacementCanChangeJobWithIdenticalSubtype) {
  EXPECT_EQ(Resolve(0x64, 0x41, 0, 15, 6, 0).role, Role::kUpper);
  EXPECT_EQ(Resolve(0x64, 0x43, 0, 15, 6, 0).role, Role::kOrdinary);
  const auto short_upper = Resolve(0x64, 0x41, 0x13, 14, 8, 0);
  EXPECT_EQ(short_upper.role, Role::kUpper);
  EXPECT_TRUE(short_upper.short_span);
  EXPECT_EQ(Resolve(0x64, 0x43, 0x13, 14, 8, 0).role, Role::kWarden);
  EXPECT_EQ(Resolve(0x63, 0x43, 0x13, 14, 8, 0).role, Role::kOrdinary);
}

// Returned control 2: removing the first $14A guard turns the others.
TEST(CastleGuardPreviewTest, CellblockRemovalReversesBothFollowingGuards) {
  struct Actor {
    int type, x, y;
    int id() const { return type; }
    int subtype() const { return 0; }
  };
  const std::array<Actor, 3> roster{
      {{0x41, 16, 20}, {0x42, 23, 18}, {0x41, 19, 8}}};
  auto facing = [](std::span<const Actor> actors, size_t i) {
    const auto& a = actors[i];
    return Resolve(0x14a, a.id(), a.subtype(), a.x, a.y, RuntimeSlot(actors, i))
        .facing;
  };
  EXPECT_EQ(facing(roster, 0), Facing::kEast);
  EXPECT_EQ(facing(roster, 1), Facing::kNorth);
  EXPECT_EQ(facing(roster, 2), Facing::kEast);
  const auto remaining = std::span(roster).subspan(1);
  EXPECT_EQ(facing(remaining, 0), Facing::kSouth);
  EXPECT_EQ(facing(remaining, 1), Facing::kWest);
  auto moved = roster;
  moved[0].x++;
  EXPECT_EQ(facing(moved, 1), Facing::kNorth);
  EXPECT_EQ(facing(moved, 2), Facing::kEast);
}

// ---- Roster delta shown before a consequential edit. ----

TEST(CastleGuardPreviewTest, LegacyUpperReplacedByRedLosesPatrol) {
  const std::array<Actor, 2> roster{{{0x41, 0, 15, 6, 0}, {0x41, 0, 8, 22, 0}}};
  const auto d = ReplacementDelta(0x64, roster, 0, {0x43, 0, 15, 6, 0});
  ASSERT_EQ(d.size(), 1u);
  EXPECT_TRUE(d[0].edited);
  EXPECT_EQ(d[0].from.role, Role::kUpper);
  EXPECT_EQ(d[0].to.role, Role::kOrdinary);
  EXPECT_EQ(DescribeChange(d[0]),
            "Guard at (15, 6): Upper patrol -> No patrol");
}

TEST(CastleGuardPreviewTest, SpanChangeNamesBothSettingsAndOriginalRoute) {
  const std::array<Actor, 1> upper{{{0x41, 0x11, 14, 8, 0}}};
  auto delta = ReplacementDelta(0x64, upper, 0, {0x41, 0x13, 14, 8, 0});
  ASSERT_EQ(delta.size(), 1u);
  EXPECT_EQ(DescribeChange(delta.front()),
            "Guard at (14, 8): Upper patrol, 10 tiles -> 4 tiles");
  const std::array<Actor, 1> lower{{{0x41, 0x14, 8, 22, 0}}};
  delta = ReplacementDelta(0x64, lower, 0, {0x41, 0, 8, 22, 0});
  ASSERT_EQ(delta.size(), 1u);
  EXPECT_EQ(DescribeChange(delta.front()),
            "Guard at (8, 22): Lower patrol, 4 tiles -> original route");
  const std::array<Actor, 1> original{{{0x41, 0, 15, 6, 0}}};
  delta = ReplacementDelta(0x64, original, 0, {0x41, 0x13, 15, 6, 0});
  ASSERT_EQ(delta.size(), 1u);
  EXPECT_EQ(DescribeChange(delta.front()),
            "Guard at (15, 6): Upper patrol, original route -> 4 tiles");
}

TEST(CastleGuardPreviewTest, Tag13ChangesJobInBothDirections) {
  const std::array<Actor, 2> blue{
      {{0x41, 0x13, 14, 8, 0}, {0x41, 0x12, 9, 22, 0}}};
  const auto to_warden =
      ReplacementDelta(0x64, blue, 0, {0x43, 0x13, 14, 8, 0});
  ASSERT_EQ(to_warden.size(), 1u);
  EXPECT_EQ(to_warden[0].from.role, Role::kUpper);
  EXPECT_TRUE(to_warden[0].from.short_span);
  EXPECT_EQ(to_warden[0].to.role, Role::kWarden);
  const std::array<Actor, 1> warden{{{0x43, 0x13, 14, 8, 0}}};
  const auto to_upper =
      ReplacementDelta(0x64, warden, 0, {0x41, 0x13, 14, 8, 0});
  ASSERT_EQ(to_upper.size(), 1u);
  EXPECT_EQ(to_upper[0].from.role, Role::kWarden);
  EXPECT_EQ(to_upper[0].to.role, Role::kUpper);
}

TEST(CastleGuardPreviewTest, CellblockDeletionReportsSurvivorFacing) {
  const std::array<Actor, 3> roster{
      {{0x41, 0, 16, 20, 0}, {0x42, 0, 23, 18, 0}, {0x41, 0, 19, 8, 0}}};
  const auto d = DeletionDelta(0x14a, roster, 0);
  ASSERT_EQ(d.size(), 2u);  // the deleted guard itself is not listed
  EXPECT_EQ(d[0].index, 1u);
  EXPECT_EQ(d[0].from.facing, Facing::kNorth);
  EXPECT_EQ(d[0].to.facing, Facing::kSouth);
  EXPECT_EQ(d[1].index, 2u);
  EXPECT_EQ(d[1].to.facing, Facing::kWest);
  EXPECT_EQ(DescribeChange(d[0]),
            "Guard at (23, 18): North-south patrol, facing north -> "
            "North-south patrol, facing south");
  // Deleting the last guard turns nobody.
  EXPECT_TRUE(DeletionDelta(0x14a, roster, 2).empty());
}

TEST(CastleGuardPreviewTest,
     CellblockReplacementKeepsSlotsAndOnlyRetagsItself) {
  const std::array<Actor, 3> roster{
      {{0x41, 0, 16, 20, 0}, {0x42, 0, 23, 18, 0}, {0x41, 0, 19, 8, 0}}};
  // Slot is unchanged by replacement, so survivors keep their facing;
  // slot 0 $41 east-west -> $42 north-south changes only the edited actor.
  const auto d = ReplacementDelta(0x14a, roster, 0, {0x42, 0, 16, 20, 0});
  ASSERT_EQ(d.size(), 1u);
  EXPECT_TRUE(d[0].edited);
  EXPECT_EQ(DescribeChange(d[0]),
            "Guard at (16, 20): East-west patrol, facing east -> "
            "North-south patrol, facing south");
  EXPECT_EQ(d[0].to.role, Role::kVertical);
}

TEST(CastleGuardPreviewTest, OrdinaryRoomsAndSameJobReplacementsAreSilent) {
  const std::array<Actor, 2> plain{{{0x41, 0, 15, 6, 0}, {0x43, 0, 3, 3, 0}}};
  EXPECT_TRUE(ReplacementDelta(0x63, plain, 0, {0x10, 0, 15, 6, 0}).empty());
  EXPECT_TRUE(DeletionDelta(0x63, plain, 0).empty());
  // Non-guard replaced by non-guard in the prison: no change.
  const std::array<Actor, 2> mixed{{{0x20, 0, 5, 5, 0}, {0x41, 0, 15, 6, 0}}};
  EXPECT_TRUE(ReplacementDelta(0x64, mixed, 0, {0x21, 0, 5, 5, 0}).empty());
  // Deleting a non-guard in $64 changes no survivor job.
  EXPECT_TRUE(DeletionDelta(0x64, mixed, 0).empty());
  // Deleting a legacy guard itself is the request, not a side effect.
  EXPECT_TRUE(DeletionDelta(0x64, mixed, 1).empty());
}

TEST(CastleGuardPreviewTest, RuntimeSlotSkipsOverlordsButNotRegularActors) {
  struct Record {
    int type, flags;
    int id() const { return type; }
    int subtype() const { return flags; }
  };
  const std::array<Record, 4> actors{
      {{0x41, 0}, {0x42, 7}, {0xe4, 7}, {0x42, 0}}};
  EXPECT_EQ(RuntimeSlot(actors, 0), 0);
  EXPECT_EQ(RuntimeSlot(actors, 2), 1);
  EXPECT_EQ(RuntimeSlot(actors, 3), 2);
  EXPECT_EQ(Resolve(0x14a, 0x42, 0, 23, 20, RuntimeSlot(actors, 3)).facing,
            Facing::kSouth);
}

TEST(CastleGuardPreviewTest, DifferentFloorsAndOffBandSuppressSightAndContact) {
  std::array<uint8_t, 4096> open{};
  auto guard = Resolve(0x64, 0x41, 0x11, 14, 8, 0, 1);
  EXPECT_EQ(Detect(guard, guard.start, guard.facing, guard.start, open),
            Detection::kOutside);
  EXPECT_EQ(Detect(guard, guard.start, guard.facing, guard.start, open, 1),
            Detection::kContact);
  EXPECT_EQ(Detect(guard, guard.start, guard.facing, {260, 128}, open),
            Detection::kOutside);
  EXPECT_EQ(Detect(guard, guard.start, guard.facing, {260, 128}, open, 1),
            Detection::kSight);
  guard = Resolve(0x64, 0x41, 0x12, 14, 8, 0);
  EXPECT_EQ(Detect(guard, guard.start, guard.facing, guard.start, open),
            Detection::kOutside);
  EXPECT_TRUE(Travel(guard, open).known);
  guard = Resolve(0x14a, 0x42, 0, 14, 27, 0);
  EXPECT_FALSE(Travel(guard, open).known);
  EXPECT_EQ(Detect(guard, guard.start, guard.facing, guard.start, open),
            Detection::kContact);
}

TEST(CastleGuardPreviewTest, MoveTwiceAndReorderKeepTypeSpecificJobs) {
  EXPECT_EQ(MovedSubtype(0x64, 0x41, 0, 15, 6, 15, 6), 0);
  int subtype = MovedSubtype(0x64, 0x41, 0, 15, 6, 14, 6);
  EXPECT_EQ(subtype, 0x11);
  subtype = MovedSubtype(0x64, 0x41, subtype, 14, 6, 13, 7);
  const auto g = Resolve(0x64, 0x41, subtype, 13, 7, 2);
  EXPECT_EQ(g.role, Role::kUpper);
  EXPECT_EQ(g.start, (Point{208, 112}));
  EXPECT_EQ(MovedSubtype(0x64, 0x41, 0, 8, 22, 9, 23), 0x12);
  EXPECT_EQ(MovedSubtype(0x64, 0x43, 0, 15, 26, 16, 25), 0x13);
  EXPECT_EQ(Resolve(0x64, 0x41, 0x13, 15, 6, 0).role, Role::kUpper);
  EXPECT_EQ(Resolve(0x64, 0x43, 0x13, 16, 25, 0).role, Role::kWarden);
  EXPECT_EQ(Resolve(0x64, 0x41, 0x14, 9, 23, 0).role, Role::kLower);
  for (int id : {0x41, 0x43}) {
    for (int old = 1; old <= 31; ++old)
      EXPECT_EQ(MovedSubtype(0x64, id, old, 15, 6, 14, 6), old);
    EXPECT_EQ(MovedSubtype(0x63, id, 0, 15, 6, 14, 6), 0);
    EXPECT_EQ(MovedSubtype(0x14a, id, 0, 15, 6, 14, 6), 0);
  }
  EXPECT_EQ(Resolve(0x64, 0x42, 0, 15, 6, 0).role, Role::kOrdinary);
  EXPECT_EQ(Resolve(0x14a, 0x41, 0x11, 15, 6, 0).role, Role::kOrdinary);
}

TEST(CastleGuardPreviewTest, DoorAndRoomBandsPrecedeContactAndSight) {
  std::array<uint8_t, 4096> blocked;
  blocked.fill(2);
  const auto guard = Resolve(0x64, 0x41, 0x11, 27, 4, 0);
  auto at = [&](int x, int y) {
    return Detect(guard, guard.start, Facing::kWest, {x, y}, blocked);
  };
  EXPECT_EQ(at(444, 64), Detection::kDoor);
  EXPECT_EQ(at(443, 64), Detection::kContact);
  EXPECT_EQ(at(414, 84), Detection::kContact);
  EXPECT_EQ(at(413, 84), Detection::kHidden);
  EXPECT_EQ(at(414, 85), Detection::kHidden);
  EXPECT_EQ(at(432, 47), Detection::kOutside);
  EXPECT_EQ(at(432, 48), Detection::kContact);
  const auto wing = Resolve(0x14a, 0x42, 0, 15, 26, 1);
  EXPECT_EQ(Detect(wing, {240, 423}, Facing::kSouth, {240, 440}, blocked),
            Detection::kDoor);
  EXPECT_EQ(Detect(wing, {240, 423}, Facing::kSouth, {240, 439}, blocked),
            Detection::kContact);
}

TEST(CastleGuardPreviewTest, MovingBehindCoverChangesTheThreeSampleResult) {
  std::array<uint8_t, 4096> map{};
  const auto g = Resolve(0x64, 0x41, 0x11, 14, 6, 0);
  auto at = [&](Point p) {
    return Detect(g, p, Facing::kEast, {304, 96}, map);
  };
  EXPECT_EQ(at(g.start), Detection::kSight);
  // Quarter, midpoint, three-quarter sample cells. Each alone must block.
  for (int x : {31, 34, 36}) {
    map[13 * 64 + x] = 2;
    EXPECT_EQ(at(g.start), Detection::kHidden);
    map[13 * 64 + x] = 0;
  }
  map[13 * 64 + 31] = 2;
  EXPECT_EQ(at({240, 96}), Detection::kSight);
  for (int pass : {0, 9, 10, 0x64, 0x65}) {
    map[13 * 64 + 31] = pass;
    EXPECT_EQ(at(g.start), Detection::kSight);
  }
  EXPECT_EQ(Detect(g, g.start, Facing::kEast, {304, 96}, {}),
            Detection::kUnknown);
}

TEST(CastleGuardPreviewTest, ConeWidthsAndFacingBoundaries) {
  std::array<uint8_t, 4096> map{};
  const auto g = Resolve(0x14a, 0x42, 0, 14, 14, 1);
  auto at = [&](int dx, int dy) {
    return Detect(g, g.start, g.facing, {224 + dx, 224 + dy}, map);
  };
  EXPECT_EQ(g.facing, Facing::kNorth);
  EXPECT_EQ(at(24, -24), Detection::kSight);
  EXPECT_EQ(at(25, -24), Detection::kOutside);
  EXPECT_EQ(at(28, -25), Detection::kSight);
  EXPECT_EQ(at(29, -25), Detection::kOutside);
  EXPECT_EQ(at(0, -80), Detection::kSight);
  EXPECT_EQ(at(0, -81), Detection::kOutside);
  EXPECT_EQ(at(0, 21), Detection::kOutside);
  const auto w = Resolve(0x14a, 0x43, 0, 14, 14, 0);
  EXPECT_EQ(Detect(w, w.start, w.facing, {224, 136}, map), Detection::kSight);
  EXPECT_EQ(Detect(w, w.start, w.facing, {224, 135}, map), Detection::kOutside);
}

TEST(CastleGuardPreviewTest, TravelTestsCandidateFootAndTurnsBeforeCover) {
  std::array<uint8_t, 4096> map{};
  const auto g = Resolve(0x64, 0x41, 0x11, 14, 6, 0);
  map[13 * 64 + 21] = 0x65;
  map[13 * 64 + 44] = 2;
  const auto span = Travel(g, map);
  EXPECT_EQ(span.min, 64);
  EXPECT_EQ(span.max, 384);
  EXPECT_EQ(span.first, 178);
  EXPECT_EQ(span.last, 337);
  auto turn = g;
  PreviewPose(turn, span, Phase::kLastTurn);
  EXPECT_EQ(turn.facing, Facing::kWest);
  EXPECT_EQ(turn.start.x, 337);
  map[47 * 64 + 13] = 0x70;
  const auto lower = Travel(Resolve(0x64, 0x41, 0x14, 9, 23, 2), map);
  EXPECT_EQ(lower.first, 114);
  EXPECT_EQ(lower.last, 208);
  EXPECT_TRUE(ShortSpanForHandle(224, 160, false));
  EXPECT_FALSE(ShortSpanForHandle(224, 384, true));
  EXPECT_FALSE(ShortSpanForHandle(352, 429, true));
  EXPECT_TRUE(ShortSpanForHandle(352, 415, true));
  EXPECT_FALSE(Travel(g, {}).known);
}

TEST(CastleGuardPreviewTest, ExpandedWingUsesItsOwnAxisAndTurnLimits) {
  std::array<uint8_t, 4096> map{};
  const auto g = Resolve(0x14a, 0x42, 0, 12, 12, 0);
  EXPECT_EQ(g.facing, Facing::kSouth);
  EXPECT_EQ(Travel(g, map).first, 56);
  EXPECT_EQ(Travel(g, map).last, 423);
  map[28 * 64 + 25] = 10;
  EXPECT_EQ(Travel(g, map).last, 203);
  const auto h = Resolve(0x14a, 0x41, 0, 12, 12, 1);
  EXPECT_EQ(h.facing, Facing::kWest);
  EXPECT_EQ(Travel(h, map).first, 40);
  EXPECT_EQ(Travel(h, map).last, 447);
}

TEST(CastleGuardPreviewTest, WallBesideSpawnShortensItsReturn) {
  std::array<uint8_t, 4096> map;
  map.fill(2);
  for (int x = 29; x <= 36; ++x)
    map[13 * 64 + x] = 0;
  auto guard = Resolve(0x64, 0x41, 0x11, 14, 6, 0);
  const auto travel = Travel(guard, map);
  EXPECT_EQ(travel.first, 234);
  EXPECT_EQ(travel.last, 281);
  EXPECT_LT(guard.start.x, travel.first);
}

}  // namespace
}  // namespace yaze::editor::castle_guard
