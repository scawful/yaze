#include "zelda3/overworld/overworld_grouping_preflight.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>

#include "absl/strings/str_join.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::zelda3 {
namespace {

GroupingMapSnapshot Snap(int map_id, int parent, AreaSizeEnum size,
                         uint8_t gfx = 1, uint8_t pal = 2, uint8_t main = 3,
                         uint8_t anim = 4, uint16_t overlay = 0x00FF) {
  GroupingMapSnapshot snap;
  snap.map_id = map_id;
  snap.parent = parent;
  snap.size = size;
  snap.area_graphics = gfx;
  snap.area_palette = pal;
  snap.main_palette = main;
  snap.animated_gfx = anim;
  snap.subscreen_overlay = overlay;
  return snap;
}

TEST(OverworldGroupingPreflightTest, EdgeChildrenNeverStartAnotherFootprint) {
  GroupingPreflightRequest request;
  request.parent = 0x76;
  request.size = AreaSizeEnum::LargeArea;
  request.members = {0x76, 0x77, 0x7E, 0x7F};
  for (int member : request.members)
    request.current.push_back(Snap(member, 0x76, AreaSizeEnum::LargeArea));
  auto same = BuildGroupingPreflightReport(request);
  ASSERT_TRUE(same.ok()) << same.status();
  EXPECT_TRUE(same->ok) << absl::StrJoin(same->blocking, " | ");

  request.size = AreaSizeEnum::WideArea;
  request.members = {0x76, 0x77};
  auto partial = BuildGroupingPreflightReport(request);
  ASSERT_TRUE(partial.ok()) << partial.status();
  EXPECT_FALSE(partial->ok);
  ASSERT_EQ(partial->blocking.size(), 2u);
  EXPECT_NE(partial->blocking[0].find("$7E"), std::string::npos);
  EXPECT_NE(partial->blocking[1].find("$7F"), std::string::npos);

  for (int parent : {0x76, 0x7E}) {
    request.parent = parent;
    request.members = {parent, parent + 1};
    request.current = {Snap(parent, parent, AreaSizeEnum::WideArea),
                       Snap(parent + 1, parent, AreaSizeEnum::WideArea)};
    auto wide = BuildGroupingPreflightReport(request);
    ASSERT_TRUE(wide.ok()) << wide.status();
    EXPECT_TRUE(wide->ok) << absl::StrJoin(wide->blocking, " | ");
    request.current[1].parent = parent + 1;
    auto invalid = BuildGroupingPreflightReport(request);
    ASSERT_TRUE(invalid.ok()) << invalid.status();
    EXPECT_FALSE(invalid->ok);
  }
}

TEST(OverworldGroupingPreflightTest, TallFootprint90Plus98) {
  auto maps = ProposedGroupingFootprint(0x90, AreaSizeEnum::TallArea);
  ASSERT_TRUE(maps.ok()) << maps.status();
  EXPECT_EQ(*maps, (std::vector<int>{0x90, 0x98}));
}

TEST(OverworldGroupingPreflightTest, WideFootprintA0PlusA1) {
  auto maps = ProposedGroupingFootprint(0xA0, AreaSizeEnum::WideArea);
  ASSERT_TRUE(maps.ok()) << maps.status();
  EXPECT_EQ(*maps, (std::vector<int>{0xA0, 0xA1}));
}

TEST(OverworldGroupingPreflightTest, SplitUsesOnlyExistingTwoPageFootprint) {
  for (auto size : {AreaSizeEnum::WideArea, AreaSizeEnum::TallArea}) {
    const int child = size == AreaSizeEnum::WideArea ? 0x85 : 0x8C;
    GroupingPreflightRequest request;
    request.parent = 0x84;
    request.size = AreaSizeEnum::SmallArea;
    request.members = {0x84, child};
    request.current = {Snap(0x84, 0x84, size), Snap(child, 0x84, size)};
    auto report = BuildGroupingPreflightReport(request);
    ASSERT_TRUE(report.ok()) << report.status();
    EXPECT_TRUE(report->ok) << absl::StrJoin(report->blocking, " | ");
    EXPECT_EQ(report->proposed_footprint, request.members);
    EXPECT_EQ(report->proposed_size, AreaSizeEnum::SmallArea);
    request.parent = child;
    EXPECT_FALSE(BuildGroupingPreflightReport(request).ok());
    request.parent = 0x84;
    request.members = {0x84};
    report = BuildGroupingPreflightReport(request);
    ASSERT_TRUE(report.ok());
    EXPECT_FALSE(report->ok);
    request.members.push_back(child);
    request.current.back().parent = child;
    report = BuildGroupingPreflightReport(request);
    ASSERT_TRUE(report.ok());
    EXPECT_FALSE(report->ok);
    request.current.front().size = AreaSizeEnum::LargeArea;
    EXPECT_FALSE(BuildGroupingPreflightReport(request).ok());
    request.current.front().size = AreaSizeEnum::SmallArea;
    EXPECT_FALSE(BuildGroupingPreflightReport(request).ok());
  }
}

TEST(OverworldGroupingPreflightTest, CompatibleTallPassesWithContactLabels) {
  GroupingPreflightRequest request;
  request.parent = 0x90;
  request.size = AreaSizeEnum::TallArea;
  request.members = {0x90, 0x98};
  request.contacts = {{"beach_99_98", "99↔98 beach"},
                      {"no_99_a1", "no direct 99↔A1 beach"}};
  request.current = {Snap(0x90, 0x90, AreaSizeEnum::SmallArea),
                     Snap(0x98, 0x98, AreaSizeEnum::SmallArea)};

  auto report = BuildGroupingPreflightReport(request);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_TRUE(report->ok);
  EXPECT_TRUE(report->blocking.empty());
  ASSERT_EQ(report->contacts.size(), 2u);
  EXPECT_FALSE(report->warnings.empty());  // contact disclaimer
  EXPECT_NE(report->contact_disclaimer.find("not collision proof"),
            std::string::npos);
}

TEST(OverworldGroupingPreflightTest,
     NativeSplitRebasesParentKeyedDoorAndLegacyReturnAtomically) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to a native Sky area fixture";
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(path).ok());
  rom.EnableExperimentalPageTile16();
  if (!rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()))
    GTEST_SKIP() << "Native area fixture required";
  Overworld world(&rom);
  ASSERT_TRUE(world.Load(&rom).ok());
  const auto* root = world.overworld_map(0x84);
  if (!root || root->parent() != 0x84 ||
      root->area_size() != AreaSizeEnum::WideArea)
    GTEST_SKIP() << "Use a pre-split Sky fixture";
  // Exercise the conversion independently of whatever entrance IDs that
  // fixture uses. All edits stay in the in-memory model.
  auto& doors = *world.mutable_entrances();
  auto& exits = *world.mutable_exits();
  doors.emplace_back(2848, 160, 0x71, 0x84, 0x0564, false);
  exits.emplace_back(0xF7, 0x84, 0x01D6, 120, 2736, 200, 2856, 231, 2863, 0, 0,
                     0, 0);
  auto split = [&] {
    return world.ConfigureMultiAreaMap(0x84, AreaSizeEnum::SmallArea);
  };
  const auto before = world.CaptureNativeAreaSnapshot();
  ASSERT_TRUE(before.ok()) << before.status();
  doors.back().map_pos_ ^= 2;
  EXPECT_FALSE(split().ok());
  doors.back().map_pos_ ^= 2;
  exits.back().x_camera_++;
  EXPECT_FALSE(split().ok());
  exits.back().x_camera_--;
  exits.back().map_pos_ ^= 2;
  EXPECT_FALSE(split().ok());
  exits.back().map_pos_ ^= 2;
  EXPECT_EQ(world.CaptureNativeAreaSnapshot().value(), *before);
  const auto result = split();
  ASSERT_TRUE(result.ok()) << result;
  EXPECT_EQ(doors.back().map_id_, 0x85);
  EXPECT_EQ(doors.back().map_pos_, 0x0524);
  EXPECT_EQ(doors.back().x_, 2848);
  EXPECT_EQ(doors.back().y_, 160);
  EXPECT_EQ(doors.back().game_x_, 18);
  EXPECT_EQ(doors.back().game_y_, 10);
  EXPECT_EQ(exits.back().map_id_, 0x85);
  EXPECT_EQ(exits.back().x_player_, 2856);
  EXPECT_EQ(exits.back().y_player_, 200);
  EXPECT_EQ(exits.back().map_pos_, 0x0396);
  ASSERT_TRUE(world.RestoreNativeAreaSnapshot(*before).ok());
  EXPECT_EQ(world.CaptureNativeAreaSnapshot().value(), *before);
}

TEST(OverworldGroupingPreflightTest, WrongMembersFail) {
  GroupingPreflightRequest request;
  request.parent = 0x90;
  request.size = AreaSizeEnum::TallArea;
  request.members = {0x90, 0x91};  // not the tall footprint
  request.current = {Snap(0x90, 0x90, AreaSizeEnum::SmallArea),
                     Snap(0x91, 0x91, AreaSizeEnum::SmallArea),
                     Snap(0x98, 0x98, AreaSizeEnum::SmallArea)};
  auto report = BuildGroupingPreflightReport(request);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_FALSE(report->ok);
  ASSERT_FALSE(report->blocking.empty());
  EXPECT_NE(report->blocking[0].find("do not match"), std::string::npos);
}

TEST(OverworldGroupingPreflightTest, ForeignParentRefused) {
  GroupingPreflightRequest request;
  request.parent = 0x90;
  request.size = AreaSizeEnum::TallArea;
  request.members = {0x90, 0x98};
  // $98 already belongs to a different multi-area parent $88.
  request.current = {Snap(0x90, 0x90, AreaSizeEnum::SmallArea),
                     Snap(0x98, 0x88, AreaSizeEnum::TallArea)};
  auto report = BuildGroupingPreflightReport(request);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_FALSE(report->ok);
  ASSERT_EQ(report->members.size(), 2u);
  EXPECT_TRUE(report->members[1].foreign_parent);
  ASSERT_FALSE(report->blocking.empty());
  EXPECT_NE(report->blocking[0].find("foreign parent"), std::string::npos);
}

TEST(OverworldGroupingPreflightTest, ProfileMismatchIsWarningNotBlocker) {
  GroupingPreflightRequest request;
  request.parent = 0xA0;
  request.size = AreaSizeEnum::WideArea;
  request.members = {0xA0, 0xA1};
  request.current = {Snap(0xA0, 0xA0, AreaSizeEnum::SmallArea, /*gfx=*/0x0A),
                     Snap(0xA1, 0xA1, AreaSizeEnum::SmallArea, /*gfx=*/0x02)};
  auto report = BuildGroupingPreflightReport(request);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_TRUE(report->ok);
  ASSERT_EQ(report->profile_mismatches.size(), 1u);
  EXPECT_EQ(report->profile_mismatches[0].field, "area_graphics");
  EXPECT_FALSE(report->warnings.empty());
}

TEST(OverworldGroupingPreflightTest, JsonMarksContactsNotCollisionProof) {
  GroupingPreflightRequest request;
  request.parent = 0x90;
  request.size = AreaSizeEnum::TallArea;
  request.members = {0x90, 0x98};
  request.contacts = {{"beach_99_98", "99↔98 beach"}};
  request.current = {Snap(0x90, 0x90, AreaSizeEnum::SmallArea),
                     Snap(0x98, 0x98, AreaSizeEnum::SmallArea)};
  auto report = BuildGroupingPreflightReport(request);
  ASSERT_TRUE(report.ok());
  const auto json = nlohmann::json::parse(GroupingPreflightToJson(*report));
  EXPECT_EQ(json["schema"], "yaze.overworld-grouping-preflight.v1");
  EXPECT_TRUE(json["ok"]);
  EXPECT_FALSE(json["contacts"][0]["collision_proof"]);
}

TEST(OverworldGroupingPreflightTest, DuplicateMembersRejected) {
  GroupingPreflightRequest request;
  request.parent = 0x90;
  request.size = AreaSizeEnum::TallArea;
  request.members = {0x90, 0x98, 0x98};
  request.current = {Snap(0x90, 0x90, AreaSizeEnum::SmallArea),
                     Snap(0x98, 0x98, AreaSizeEnum::SmallArea)};
  auto report = BuildGroupingPreflightReport(request);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_FALSE(report->ok);
  ASSERT_FALSE(report->blocking.empty());
  EXPECT_NE(report->blocking[0].find("duplicates"), std::string::npos);
}

TEST(OverworldGroupingPreflightTest,
     PartialRegroupOrphansSiblingFromWiderParent) {
  // Proposed tall 90+98 while 98 already owns wide 98+99 would strand 99.
  GroupingPreflightRequest request;
  request.parent = 0x90;
  request.size = AreaSizeEnum::TallArea;
  request.members = {0x90, 0x98};
  request.current = {
      Snap(0x90, 0x90, AreaSizeEnum::SmallArea),
      Snap(0x98, 0x98, AreaSizeEnum::WideArea),
      Snap(0x99, 0x98, AreaSizeEnum::WideArea),
  };
  auto report = BuildGroupingPreflightReport(request);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_FALSE(report->ok);
  ASSERT_FALSE(report->blocking.empty());
  bool saw_orphan = false;
  for (const auto& item : report->blocking) {
    if (item.find("$99") != std::string::npos &&
        item.find("orphaned") != std::string::npos)
      saw_orphan = true;
  }
  EXPECT_TRUE(saw_orphan) << absl::StrJoin(report->blocking, " | ");
}

TEST(OverworldGroupingPreflightTest,
     ShrinkingLargeToTallOrphansOmittedMembers) {
  // Existing large 90 owns 90/91/98/99; proposing tall 90+98 omits 91/99.
  GroupingPreflightRequest request;
  request.parent = 0x90;
  request.size = AreaSizeEnum::TallArea;
  request.members = {0x90, 0x98};
  request.current = {
      Snap(0x90, 0x90, AreaSizeEnum::LargeArea),
      Snap(0x91, 0x90, AreaSizeEnum::LargeArea),
      Snap(0x98, 0x90, AreaSizeEnum::LargeArea),
      Snap(0x99, 0x90, AreaSizeEnum::LargeArea),
  };
  auto report = BuildGroupingPreflightReport(request);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_FALSE(report->ok);
  std::string joined = absl::StrJoin(report->blocking, " | ");
  EXPECT_NE(joined.find("$91"), std::string::npos) << joined;
  EXPECT_NE(joined.find("$99"), std::string::npos) << joined;
  EXPECT_NE(joined.find("orphaned"), std::string::npos) << joined;
}

}  // namespace
}  // namespace yaze::zelda3
