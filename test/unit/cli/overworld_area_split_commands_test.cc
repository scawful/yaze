#include "cli/handlers/game/overworld_area_split_commands.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "absl/strings/match.h"
#include "cli/service/command_registry.h"
#include "rom/rom.h"
#include "unique_temp_path.h"

namespace yaze::cli {
namespace {

std::vector<uint8_t> FileBytes(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(input)), {});
}

TEST(OverworldSplitLargeAreaCommandTest, RegisteredWithDryRunAndOutputHelp) {
  auto& registry = CommandRegistry::Instance();
  const auto commands = registry.GetCommandsInCategory("overworld");
  EXPECT_NE(
      std::find(commands.begin(), commands.end(), "overworld-split-large-area"),
      commands.end());
  const std::string help = registry.GenerateHelp("overworld-split-large-area");
  EXPECT_NE(help.find("--map"), std::string::npos) << help;
  EXPECT_NE(help.find("--output"), std::string::npos) << help;
  EXPECT_NE(help.find("--write"), std::string::npos) << help;
}

TEST(OverworldSplitLargeAreaCommandTest, RequiresMap) {
  OverworldSplitLargeAreaCommandHandler handler;
  std::string out;
  Rom empty;
  const absl::Status status = handler.Run({"--format=json"}, &empty, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_TRUE(absl::StrContains(status.message(), "map")) << status;
}

// The staged save and reopen need a native-layout ROM with a complete large
// area: YAZE_TEST_ROM_OOS, owner in YAZE_TEST_SPLIT_AREA (hex, default 76).
class OverworldSplitLargeAreaRomTest : public testing::Test {
 protected:
  void SetUp() override {
    const char* path = std::getenv("YAZE_TEST_ROM_OOS");
    if (!path || !std::filesystem::exists(path))
      GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for the staged split";
    if (const char* area = std::getenv("YAZE_TEST_SPLIT_AREA"))
      area_ = area;
    dir_ = test::UniqueTempPath("ow_area_split");
    std::filesystem::create_directories(dir_);
    input_ = dir_ / "input.sfc";
    output_ = dir_ / "output.sfc";
    std::filesystem::copy_file(path, input_);
    std::filesystem::permissions(input_, std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::add);
    original_ = FileBytes(input_);
    ASSERT_TRUE(rom_.LoadFromFile(input_.string()).ok());
  }
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  absl::Status Run(std::vector<std::string> args,
                   nlohmann::json* report = nullptr) {
    args.push_back("--map=" + area_);
    args.push_back("--allow-lyra-layout-writes");
    args.push_back("--format=json");
    if (accept_sprite_sets_)
      args.push_back("--accept-south-sprite-sets");
    OverworldSplitLargeAreaCommandHandler handler;
    std::string out;
    const absl::Status status = handler.Run(args, &rom_, &out);
    if (report != nullptr)
      *report =
          nlohmann::json::parse(out, nullptr, false)
              .value("Overworld Split Large Area", nlohmann::json::object());
    return status;
  }
  void ExpectInputUntouched() {
    EXPECT_EQ(FileBytes(input_), original_);
    EXPECT_EQ(rom_.vector(), original_);
  }

  std::string area_ = "76";
  bool accept_sprite_sets_ = true;
  std::filesystem::path dir_, input_, output_;
  std::vector<uint8_t> original_;
  Rom rom_;
};

TEST_F(OverworldSplitLargeAreaRomTest, DryRunVerifiesAndWritesNothing) {
  nlohmann::json report;
  const absl::Status status = Run({"--output=" + output_.string()}, &report);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(report["write_status"], "dry-run");
  EXPECT_EQ(report["verified_reload"], true);
  EXPECT_EQ(report["foreign_changes"], 0);
  EXPECT_EQ(report["geometry_rows_compared"], 192);
  EXPECT_GT(report["changed_bytes"].get<int>(), 0);
  EXPECT_FALSE(std::filesystem::exists(output_));
  ExpectInputUntouched();
  // No output named at all is also a dry run.
  ASSERT_TRUE(Run({}, &report).ok());
  EXPECT_EQ(report["write_status"], "dry-run");
  ExpectInputUntouched();
}

TEST_F(OverworldSplitLargeAreaRomTest, WritePublishesOnlyTheNewOutput) {
  nlohmann::json report;
  const absl::Status status =
      Run({"--output=" + output_.string(), "--write"}, &report);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(report["write_status"], "new-output");
  ExpectInputUntouched();
  const std::vector<uint8_t> written = FileBytes(output_);
  ASSERT_EQ(written.size(), original_.size());
  int changed = 0;
  for (size_t i = 0; i < written.size(); ++i)
    changed += written[i] != original_[i];
  EXPECT_EQ(changed, report["changed_bytes"].get<int>());

  // The published file has no large area left to split, and is never
  // overwritten.
  Rom published;
  ASSERT_TRUE(published.LoadFromFile(output_.string()).ok());
  OverworldSplitLargeAreaCommandHandler handler;
  std::string out;
  EXPECT_FALSE(handler
                   .Run({"--map=" + area_, "--allow-lyra-layout-writes",
                         "--format=json"},
                        &published, &out)
                   .ok());
  EXPECT_EQ(FileBytes(output_), written);
  const absl::Status again = Run({"--output=" + output_.string(), "--write"});
  EXPECT_TRUE(absl::IsAlreadyExists(again)) << again;
  EXPECT_EQ(FileBytes(output_), written);
}

TEST_F(OverworldSplitLargeAreaRomTest, SpriteSetChangesNeedAcceptance) {
  nlohmann::json report;
  ASSERT_TRUE(Run({}, &report).ok());
  bool sprites_change_set = false;
  for (const auto& change : report["appearance"])
    sprites_change_set |= change["moved_sprites"].get<int>() > 0;
  accept_sprite_sets_ = false;
  const absl::Status status =
      Run({"--output=" + output_.string(), "--write"}, &report);
  EXPECT_EQ(status.ok(), !sprites_change_set) << status;
  if (sprites_change_set) {
    EXPECT_TRUE(absl::StrContains(status.message(), "sprite")) << status;
    EXPECT_FALSE(std::filesystem::exists(output_));
  }
  ExpectInputUntouched();
}

TEST_F(OverworldSplitLargeAreaRomTest, RefusesUnsafeDestinationsAndHalves) {
  // --write alone, the input as output, and a missing write admission.
  EXPECT_FALSE(Run({"--write"}).ok());
  EXPECT_FALSE(Run({"--output=" + input_.string(), "--write"}).ok());
  OverworldSplitLargeAreaCommandHandler handler;
  std::string out;
  EXPECT_FALSE(handler
                   .Run({"--map=" + area_, "--output=" + output_.string(),
                         "--write", "--format=json"},
                        &rom_, &out)
                   .ok());
  // A child of the area is not an owner.
  const int child =
      static_cast<int>(std::strtol(area_.c_str(), nullptr, 16)) + 8;
  char hex[8];
  std::snprintf(hex, sizeof(hex), "%02X", child);
  EXPECT_FALSE(
      handler
          .Run({std::string("--map=") + hex, "--output=" + output_.string(),
                "--write", "--allow-lyra-layout-writes", "--format=json"},
               &rom_, &out)
          .ok());
  EXPECT_FALSE(std::filesystem::exists(output_));
  ExpectInputUntouched();
}

}  // namespace
}  // namespace yaze::cli
