#include "cli/handlers/game/sprite_render_commands.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/status/status.h"
#include "cli/service/command_registry.h"
#include "cli/service/resources/command_context.h"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "util/indexed_png.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"

ABSL_DECLARE_FLAG(bool, sandbox);

namespace yaze::cli {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

TEST(SpriteRenderCommandTest, CommandIsRegistered) {
  EXPECT_TRUE(CommandRegistry::Instance().HasCommand("sprite-render"));
}

TEST(SpriteRenderCommandTest, ValidatesModesAndContexts) {
  handlers::SpriteRenderCommandHandler handler;
  const auto validate = [&handler](std::vector<std::string> args) {
    resources::ArgumentParser parser(args);
    return handler.ValidateArgs(parser);
  };
  EXPECT_TRUE(validate({"--id=0x41", "--room=0x12", "--out=a.png"}).ok());
  EXPECT_TRUE(
      validate({"--id=0x41", "--area=0x1B", "--phase=1", "--out=a.png"}).ok());
  EXPECT_TRUE(validate({"--all-used", "--out-dir=d"}).ok());

  // A single render needs exactly one context.
  EXPECT_FALSE(validate({"--id=0x41", "--out=a.png"}).ok());
  EXPECT_FALSE(
      validate({"--id=0x41", "--room=1", "--area=2", "--out=a.png"}).ok());
  EXPECT_FALSE(validate({"--id=0x41", "--room=1"}).ok());
  EXPECT_FALSE(validate({"--room=1", "--out=a.png"}).ok());
  // Phases are overworld game states.
  EXPECT_FALSE(
      validate({"--id=0x41", "--room=1", "--phase=1", "--out=a.png"}).ok());
  // Batch mode writes only into its directory.
  EXPECT_FALSE(validate({"--all-used"}).ok());
  EXPECT_FALSE(validate({"--all-used", "--out-dir=d", "--id=0x41"}).ok());
  EXPECT_FALSE(validate({"--all-used", "--out-dir=d", "--out=a.png"}).ok());
}

class SpriteRenderRunTest : public ::testing::Test {
 protected:
  void SetUp() override {
    previous_sandbox_ = absl::GetFlag(FLAGS_sandbox);
    absl::SetFlag(&FLAGS_sandbox, false);
    directory_ = test::UniqueTempPath("yaze_sprite_render");
    ASSERT_TRUE(fs::create_directories(directory_));
  }
  void TearDown() override {
    absl::SetFlag(&FLAGS_sandbox, previous_sandbox_);
    std::error_code error;
    fs::remove_all(directory_, error);
  }

  bool previous_sandbox_ = false;
  fs::path directory_;
};

// End to end on a blank ROM: the command runs, reports a status for the
// sprite, and writes a PNG exactly when the status is "ok".
TEST_F(SpriteRenderRunTest, SingleRoomRenderReportsStatusAndAnchor) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  const fs::path out = directory_ / "sprite.png";
  handlers::SpriteRenderCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--id=0x00", "--room=0x000", "--out=" + out.string(), "--format=json"},
      &rom, &output);
  ASSERT_TRUE(status.ok()) << status;
  const auto json = Json::parse(output.substr(output.find('{')));
  const Json& result =
      json.contains("Sprite Render") ? json["Sprite Render"] : json;
  ASSERT_TRUE(result.contains("status")) << output;
  EXPECT_EQ(result["context"], "room:0x000");
  // Single mode writes --out and nothing else.
  const auto written = std::distance(fs::directory_iterator(directory_),
                                     fs::directory_iterator());
  EXPECT_EQ(written, result["status"] == "ok" ? 1 : 0);
  if (result["status"] == "ok") {
    EXPECT_TRUE(fs::exists(out));
    EXPECT_TRUE(result.contains("offset_x"));
    const auto png = ::yaze::util::ReadBinaryFile(out.string());
    ASSERT_TRUE(png.ok());
    const auto decoded = ::yaze::util::DecodePng(*png);
    ASSERT_TRUE(decoded.ok());
    EXPECT_TRUE(decoded->indexed);
    EXPECT_EQ(decoded->width, result["width"].get<int>());
  } else {
    EXPECT_FALSE(fs::exists(out));
    EXPECT_FALSE(result["reason"].get<std::string>().empty());
  }
}

TEST_F(SpriteRenderRunTest, BatchRefusesAnOutDirAliasingTheRom) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  // The manifest path would be the ROM itself.
  const fs::path rom_path = directory_ / "manifest.json";
  {
    std::ofstream file(rom_path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(rom.data()),
               static_cast<std::streamsize>(rom.size()));
  }
  rom.set_filename(rom_path.string());
  handlers::SpriteRenderCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--all-used", "--out-dir=" + directory_.string(),
                   "--skip-areas", "--rooms=0-1"},
                  &rom, &output);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  EXPECT_NE(status.message().find("aliases"), absl::string_view::npos)
      << status;
}

TEST_F(SpriteRenderRunTest, CountsOneSpriteIdAcrossTwoUnsupportedStatuses) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  // Room 0 has an ordinary $14 and an overlord placement of the same ID.
  ASSERT_TRUE(rom.WriteWord(zelda3::kRoomsSpritePointer, 0x8000).ok());
  ASSERT_TRUE(rom.WriteWord(0x48000, 0xD8B0).ok());
  ASSERT_TRUE(rom.WriteVector(zelda3::kSpritesData,
                              {0, 1, 1, 0x14, 2, 0xE2, 0x14, 0xFF})
                  .ok());

  handlers::SpriteRenderCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--all-used", "--rooms=0-0", "--skip-areas",
                   "--out-dir=" + directory_.string(), "--format=json"},
                  &rom, &output);
  ASSERT_TRUE(status.ok()) << status;
  std::ifstream file(directory_ / "manifest.json");
  const Json manifest = Json::parse(file);
  EXPECT_EQ(manifest["summary"]["unsupported_sprites"], 1);
  EXPECT_EQ(manifest["summary"]["unsupported_placements"], 2);
  std::set<std::string> reasons;
  for (const auto& entry : manifest["unsupported"]) {
    EXPECT_EQ(entry["id"], "0x14");
    reasons.insert(entry["status"].get<std::string>());
  }
  EXPECT_EQ(reasons, (std::set<std::string>{"overlord", "placeholder"}));
}

// Oracle batch export: every placement is accounted for and every image the
// manifest names exists with the stated size. Needs a private ROM copy.
TEST_F(SpriteRenderRunTest, OracleAllUsedManifestIsComplete) {
  const char* rom_path = std::getenv("YAZE_TEST_ROM_OOS");
  if (rom_path == nullptr || !fs::exists(rom_path)) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to a private Oracle ROM copy";
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path).ok());
  const fs::path out_dir = directory_ / "sprites";
  handlers::SpriteRenderCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--all-used", "--out-dir=" + out_dir.string(), "--format=json"}, &rom,
      &output);
  ASSERT_TRUE(status.ok()) << status;

  std::ifstream file(out_dir / "manifest.json");
  const Json manifest = Json::parse(file);
  EXPECT_EQ(manifest["schema"], "z3ed.sprite-render.v1");
  ASSERT_GT(manifest["placements"].size(), 0u);
  std::set<std::string> images;
  for (const auto& image : manifest["images"]) {
    const fs::path path = out_dir / image["file"].get<std::string>();
    ASSERT_TRUE(fs::exists(path)) << path;
    const auto png = ::yaze::util::ReadBinaryFile(path.string());
    ASSERT_TRUE(png.ok());
    const auto decoded = ::yaze::util::DecodePng(*png);
    ASSERT_TRUE(decoded.ok());
    EXPECT_EQ(decoded->width, image["width"].get<int>());
    EXPECT_EQ(decoded->height, image["height"].get<int>());
    images.insert(image["file"].get<std::string>());
  }
  int ok = 0;
  for (const auto& placement : manifest["placements"]) {
    ASSERT_TRUE(placement.contains("status")) << placement.dump();
    if (placement["status"] == "ok") {
      ++ok;
      EXPECT_TRUE(images.count(placement["image"].get<std::string>()));
    } else {
      EXPECT_FALSE(placement["reason"].get<std::string>().empty());
    }
  }
  EXPECT_GT(ok, 0);
  EXPECT_EQ(ok, manifest["summary"]["ok_placements"].get<int>());
}

}  // namespace
}  // namespace yaze::cli
