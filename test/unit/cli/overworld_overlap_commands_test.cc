#include "cli/handlers/game/overworld_overlap_commands.h"

#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include "unique_temp_path.h"
#include "zelda3/overworld/overworld_overlap.h"

namespace yaze::cli::handlers {
namespace {
namespace probe = zelda3::overlap;

TEST(OverworldOverlapTest, PalmOpaqueSandAndLeavesCoverButBackdropDoesNot) {
  EXPECT_EQ(probe::PhysicalPage(0x33, 632, 606), 0x3C);
  EXPECT_EQ(probe::PhysicalPage(0x33, 511, 511), 0x33);
  EXPECT_EQ(probe::PhysicalPage(0x33, 512, 512), 0x3C);
  EXPECT_EQ(probe::PhysicalPage(0xA5, 344, 364), 0xA5);
  for (int screen : {0x3C, 0xA5}) {
    probe::Report report;
    probe::Source crown{screen, 0,     0, 0xC9B, 0x17D, 0x48,
                        4,      0x17D, 0, true,  false};
    // Two nonzero indices in the same priority quadrant, then two transparent
    // entries in the low/high halves of the 3bpp palette.
    for (int index : {0x43, 0x46, 0x40, 0x48})
      probe::Sample(report, crown, 0, 0, index, true, false, true);
    EXPECT_EQ(crown.covered, 2);
    EXPECT_EQ(crown.transparent, 2);
    EXPECT_EQ(report.covered, 2);
    EXPECT_EQ(report.visible, 2);
    EXPECT_EQ(report.blocked, 0);
    EXPECT_EQ(report.pixels.front().ink, probe::Ink::kCovered);
  }
}

TEST(OverworldOverlapTest, OpenCoverIsIndependentOfBlockedFeetAndTransparency) {
  probe::Report report;
  probe::Source head{0x3C, 0, 0, 2, 3, 4, 4, 5, 0, true, false};
  head.backdrop = 0x1234;
  probe::Sample(report, head, 0, 0, 0x43, true, false, true, 0x1234);
  probe::Sample(report, head, 1, 0, 0x44, true, false, true, 0x1235);
  probe::Sample(report, head, 2, 0, 0x48, true, false, true, 0x1234);
  probe::Source feet{0x3C, 0, 8, 2, 3, 4, 4, 5, 1, true, false};
  feet.backdrop = 0x1234;
  probe::Sample(report, feet, 0, 8, 0x43, true, true, false, 0x1234);
  probe::Source unknown{0x3C, 8, 8, 2, 3, 4, 4, 5, -1, true, false};
  probe::Sample(report, unknown, 8, 8, 0x43, true, false, false);
  EXPECT_EQ(report.blocked, 1);
  EXPECT_EQ(report.unknown, 0);
  EXPECT_EQ(report.coverage.body_open, 3);
  EXPECT_EQ(report.coverage.body_blocked, 1);
  EXPECT_EQ(report.coverage.body_unknown, 1);
  EXPECT_EQ(report.coverage.covered_open, 2);
  EXPECT_EQ(report.coverage.covered_blocked, 1);
  EXPECT_EQ(report.coverage.covered_unknown, 1);
  EXPECT_EQ(report.coverage.backdrop_matches, 2);
  EXPECT_EQ(report.coverage.open_backdrop_matches, 1);
  EXPECT_EQ(report.coverage.unresolved_colors, 1);
  EXPECT_EQ(head.coverage.open_backdrop_matches, 1);
  EXPECT_EQ(feet.coverage.open_backdrop_matches, 0);
}

TEST(OverworldOverlapTest, LowPriorityTwinStillHasSolidGround) {
  probe::Report report;
  probe::Source twin{0x3B, 0, 0, 0xCB6, 0x140, 0x48, 4, 0x140, 1, false, false};
  probe::Sample(report, twin, 0, 0, 0x43, true, true, false);
  EXPECT_EQ(report.covered, 0);
  EXPECT_EQ(report.visible, 1);
  EXPECT_EQ(report.blocked, 1);
  ASSERT_EQ(report.pixels.size(), 2u);
  EXPECT_EQ(report.pixels.back().ink, probe::Ink::kBlockedFoot);
}

TEST(OverworldOverlapTest, OverrideUsesFourBitAlphaAndKeepsGroundIndependent) {
  probe::Report report;
  probe::Source tile{1, 0, 0, 2, 3, -1, 4, 5, -1, true, true};
  probe::Sample(report, tile, 1, 1, 0x48, true, true, false);
  EXPECT_EQ(report.covered, 1);
  EXPECT_EQ(report.blocked, 0);
  EXPECT_EQ(report.unknown, 1);
  EXPECT_EQ(report.pixels.back().ink, probe::Ink::kUnknownFoot);
  tile.mirrored_donor = true;
  probe::Sample(report, tile, 1, 1, 0x48, true, false, false);
  EXPECT_EQ(report.covered, 1);
  EXPECT_EQ(report.visible, 1);
}

TEST(OverworldOverlapTest, SmallSilhouetteRequiresPairedPassableQuadrants) {
  using probe::Form;
  EXPECT_TRUE(probe::Silhouette(Form::kLink, 0, -18));
  EXPECT_FALSE(probe::Silhouette(Form::kMinish, 0, -18));
  EXPECT_TRUE(probe::Silhouette(Form::kMinish, 0, -9));
  EXPECT_FALSE(probe::OpenGround(0x65, Form::kLink, {0x65, 0x65, 1, 1}));
  EXPECT_TRUE(probe::OpenGround(0x65, Form::kMinish, {0x65, 0x65, 1, 1}));
  EXPECT_FALSE(probe::OpenGround(0x65, Form::kMinish, {0x65, 1, 1, 1}));
  EXPECT_FALSE(probe::OpenGround(0x65, Form::kMinish, {0x65, 0, 1, 0x20}));
  EXPECT_TRUE(probe::OpenGround(0, Form::kLink, {}));
}

TEST(OverworldOverlapTest, AnchorIsMeasuredInParentTilesFromFeet) {
  probe::Report area;
  area.area_width = area.area_height = 1024;
  auto anchor = probe::MeasureAnchor(area, 632, 606, 40, 39);
  ASSERT_TRUE(anchor.ok());
  EXPECT_EQ(anchor->dx, 1);
  EXPECT_EQ(anchor->dy, 2);
  EXPECT_EQ(anchor->pixels, 31);
  area.area_width = 512;
  EXPECT_FALSE(probe::MeasureAnchor(area, 10, 10, 40, 39).ok());
}

TEST(OverworldOverlapTest, RejectsExistingAndDanglingOutputPaths) {
  OverworldOverlapCommandHandler command;
  const auto dest = test::UniqueTempPath("ow_overlap", ".png");
  const auto link = test::UniqueTempPath("ow_overlap_link", ".png");
  auto valid = [&](const std::filesystem::path& path) {
    return command
        .ValidateArgs(resources::ArgumentParser(
            {"--map=0x33", "--x=632", "--y=606", "--out=" + path.string()}))
        .ok();
  };
  EXPECT_TRUE(valid(dest));
  ASSERT_TRUE(std::ofstream(dest).good());
  EXPECT_FALSE(valid(dest));
  std::error_code ec;
  std::filesystem::create_symlink(dest, link, ec);
  if (!ec)
    EXPECT_FALSE(valid(link));
  std::filesystem::remove(dest);
  if (ec)
    GTEST_SKIP() << ec.message();
  EXPECT_FALSE(valid(link));
  std::filesystem::remove(link);
}

TEST(OverworldOverlapTest, ValidatesPixelCoordinatesAndOutput) {
  OverworldOverlapCommandHandler command;
  auto validate = [&](std::string extra) {
    return command
        .ValidateArgs(resources::ArgumentParser(
            {"--map=0x33", "--x=632", "--y=606", extra}))
        .ok();
  };
  EXPECT_TRUE(validate("--form=minish"));
  EXPECT_FALSE(validate("--form=tile8"));
  EXPECT_FALSE(validate("--scale=0"));
  EXPECT_FALSE(validate("--out=rom.sfc"));
  EXPECT_FALSE(validate("--write"));
  EXPECT_FALSE(validate("--anchor-x=40"));
  EXPECT_TRUE(command
                  .ValidateArgs(resources::ArgumentParser(
                      {"--map=0x33", "--x=632", "--y=606", "--anchor-x=40",
                       "--anchor-y=39"}))
                  .ok());
  EXPECT_FALSE(command
                   .ValidateArgs(resources::ArgumentParser(
                       {"--map=0x33", "--x=1024", "--y=606"}))
                   .ok());
}
}  // namespace
}  // namespace yaze::cli::handlers
