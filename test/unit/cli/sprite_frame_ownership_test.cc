#include "cli/handlers/game/sprite_frame_ownership.h"

#include <filesystem>

#include "app/gfx/types/snes_tile.h"
#include "gtest/gtest.h"
#include "unique_temp_path.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "util/indexed_png.h"
#include "zelda3/sprite/sprite_frame_ownership.h"

namespace yaze::cli::handlers {
namespace {
using namespace yaze::zelda3;
using Json = nlohmann::json;

constexpr auto kRules = R"({
  "schema":"oracle.sprite_requirements.v1",
  "sprites":[
    {"id":"0x5C","name":"Spark","kind":"static_sheet","slot":0,
     "allowed_sheets":["0x92"],"specific_tiles":[{"slot":0,"tiles":[40,41,56,57]}]},
    {"id":"0xCD","name":"Ghost","kind":"static_sheet","slot":0,
     "allowed_sheets":["0xAF","0xB0"],"alt_slot":{"slot":2,"allowed_sheets":["0xB0"]}},
    {"id":"0x8A","name":"Spike","kind":"static_sheet","slot":3,
     "allowed_sheets":["0xC5","0xC6"],"specific_tiles":[{"slot":3,"tiles":[230,231,246,247]}]}
  ]})";

TEST(SpriteFrameOwnershipTest, DistinguishesSharedBindingFromObservedWriter) {
  const auto rules = LoadSpriteRequirementsFromJson(kRules);
  ASSERT_TRUE(rules.ok()) << rules.status();
  SpriteLocationContext context;
  context.context_id = 12;
  context.effective_spr_gfx = 0x73;
  context.effective_sheets[0] = 0xB0;
  const FrameOwnershipRequest request{.room = 12, .id = 0x5C};
  const auto result = AnalyzeSpriteFrame(
      request, context, {0x5C, 0xCD, 0xCD, 0xCD}, &*rules, nullptr, 0x33);
  ASSERT_TRUE(result.ok()) << result.status();
  const auto& d = result->data;
  EXPECT_EQ(d["spriteset"], 0x33);
  EXPECT_EQ(d["effective_spr_gfx"], 0x73);
  EXPECT_NE(result->text.find("header spriteset $33"), std::string::npos);
  EXPECT_NE(result->text.find("effective_spr_gfx $73"), std::string::npos);
  EXPECT_EQ(d["load_status"], "missing_sheet");
  EXPECT_EQ(d["conflicting_cells"], 4);
  EXPECT_EQ(d["pieces"][0]["cells"][0]["tile"], 0x128);
  EXPECT_TRUE(d["pieces"][0]["cells"][0]["writer"].is_null());
  EXPECT_EQ(d["peers"][0]["placements"], 3);
  EXPECT_EQ(d["peers"][0]["shared_slots"][0]["slot"], 0);
  EXPECT_EQ(d["peers"][0]["shared_slots"][0]["matched"], true);
}

TEST(SpriteFrameOwnershipTest, SpikeSheetDonorAndMismatches) {
  auto rules = LoadSpriteRequirementsFromJson(kRules);
  ASSERT_TRUE(rules.ok()) << rules.status();
  for (auto [room, sheet] : {std::pair{0x138, 0xCD}, std::pair{0x13D, 0xAB},
                             std::pair{0x035, 0xC6}, std::pair{0x035, 0xC5}}) {
    SpriteLocationContext context;
    context.context_id = room;
    context.effective_sheets[3] = sheet;
    const auto result = AnalyzeSpriteFrame({.room = room, .id = 0x8A}, context,
                                           {0x8A}, &*rules);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->data["conflicting_cells"], room == 0x035 ? 0 : 4);
    EXPECT_EQ(result->data["pieces"][3]["cells"][0]["sheet_tile"], 0x37);
  }
}

TEST(SpriteFrameOwnershipTest, ComparesContiguousObjCellsAndBothAlternatives) {
  auto fixture = test::BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 1;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto rules = LoadSpriteRequirementsFromJson(kRules);
  ASSERT_TRUE(rules.ok()) << rules.status();
  SpriteLocationContext context;
  context.context_id = 0x138;
  context.effective_sheets[3] = 0xCD;
  auto report =
      AnalyzeSpriteFrame({.room = 0x138, .id = 0x8A}, context, {0x8A}, &*rules);
  ASSERT_TRUE(report.ok()) << report.status();
  const auto path = test::UniqueTempPath("obj_comparison", ".png");
  auto status = ExportSpriteFrameComparison(rom, path.string(), *report);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_FALSE(ExportSpriteFrameComparison(rom, path.string(), *report).ok());
  auto bytes = util::ReadBinaryFile(path.string());
  std::filesystem::remove(path);
  ASSERT_TRUE(bytes.ok()) << bytes.status();
  auto image = util::DecodePng(*bytes);
  ASSERT_TRUE(image.ok()) << image.status();
  const auto& groups = report->data.at("comparison_png").at("groups");
  ASSERT_EQ(groups.size(), 1u);
  EXPECT_EQ(groups[0]["tiles"], Json::array({0x1E6, 0x1E7, 0x1F6, 0x1F7}));
  EXPECT_EQ(groups[0]["loaded"], 0xCD);
  EXPECT_EQ(groups[0]["expected"], Json::array({0xC5, 0xC6}));
  ASSERT_EQ(image->width, 648);
  ASSERT_EQ(image->height, 276);
  ASSERT_EQ(image->rgba.size(), 648u * 276 * 4);
  int left = 12;
  for (int sheet : {0xCD, 0xC5, 0xC6}) {
    const auto page = gfx::SnesTo8bppSheet(fixture.sheets.at(sheet), 3);
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 16; ++x) {
        const int index = page[(16 + y) * 128 + 48 + x];
        const int p = ((70 + y * 12) * image->width + left + x * 12) * 4;
        for (int c = 0; c < 3; ++c)
          EXPECT_EQ(image->rgba[p + c], index * 255 / 7);
      }
    }
    left += 216;
  }
  EXPECT_EQ(rom.vector(), fixture.bytes);

  for (int sheet : {0, 0x71, 0xFF}) {
    context.effective_sheets[3] = sheet;
    auto invalid = AnalyzeSpriteFrame({.room = 0x138, .id = 0x8A}, context,
                                      {0x8A}, &*rules);
    ASSERT_TRUE(invalid.ok()) << invalid.status();
    EXPECT_FALSE(
        ExportSpriteFrameComparison(rom, path.string(), *invalid).ok());
    EXPECT_FALSE(std::filesystem::exists(path));
  }
}

Json Sample() {
  return Json::parse(R"({"room":12,"id":92,"frame":100,
   "oam":[{"index":0,"x_low":254,"y":72,"tile":40,"attr":37,"ext":3},
          {"index":1,"x_low":121,"y":88,"tile":15,"attr":0,"ext":2}],
   "writers":[{"source":"test trace","tile":296,"actor":205,"sheet":176}]})");
}

TEST(SpriteFrameOwnershipTest, SignedXNameTablePriorityAndWriterArePerCell) {
  SpriteLocationContext context;
  context.context_id = 12;
  context.effective_sheets[0] = 0x92;
  const auto evidence = Sample();
  const auto result = AnalyzeSpriteFrame({.room = 12, .id = 92}, context, {},
                                         nullptr, &evidence);
  ASSERT_TRUE(result.ok()) << result.status();
  const auto& pieces = result->data["pieces"];
  EXPECT_EQ(pieces[0]["x"], -2);
  EXPECT_EQ(pieces[1]["x"], 121);
  EXPECT_EQ(pieces[0]["priority"], 2);
  EXPECT_EQ(pieces[0]["palette"], 2);
  EXPECT_EQ(pieces[0]["cells"].size(), 4u);
  EXPECT_EQ(pieces[0]["cells"][0]["sheet"], 0x92);
  EXPECT_EQ(pieces[0]["cells"][0]["writer"]["sheet"], 0xB0);
  EXPECT_EQ(pieces[0]["cells"][0]["writer_differs_from_load"], true);
  EXPECT_TRUE(pieces[0]["cells"][1]["writer"].is_null());
  EXPECT_EQ(pieces[0]["cells"][3]["tile"], 0x139);
  EXPECT_EQ(pieces[1]["cells"][1]["tile"], 0);
}

TEST(SpriteFrameOwnershipTest, RejectsAmbiguousOrMismatchedEvidence) {
  SpriteLocationContext context;
  context.context_id = 12;
  auto doc = Sample();
  auto inspect = [&] {
    return AnalyzeSpriteFrame({.room = 12, .id = 92}, context, {}, nullptr,
                              &doc);
  };
  doc["room"] = 13;
  EXPECT_FALSE(inspect().ok());
  doc = Sample();
  doc["oam"][0]["ext"] = 4;
  EXPECT_FALSE(inspect().ok());
  doc = Sample();
  doc["oam"][1]["index"] = 0;
  EXPECT_FALSE(inspect().ok());
  doc = Sample();
  doc["writers"].push_back(Sample()["writers"][0]);
  EXPECT_FALSE(inspect().ok());
}

TEST(SpriteFrameOwnershipTest, RequiresOnePoseSource) {
  SpriteFrameOwnershipCommandHandler command;
  EXPECT_FALSE(command
                   .ValidateArgs(resources::ArgumentParser(
                       {"--room=0x0C", "--id=0x5C", "--frame=trace.json",
                        "--png=static.png"}))
                   .ok());
  EXPECT_FALSE(command
                   .ValidateArgs(resources::ArgumentParser(
                       {"--room=0x0C", "--id=0x5C", "--frame=trace.json",
                        "--tile=0x128"}))
                   .ok());
  EXPECT_FALSE(command
                   .ValidateArgs(resources::ArgumentParser(
                       {"--room=0x0C", "--id=0x5C", "--large"}))
                   .ok());
  EXPECT_TRUE(command
                  .ValidateArgs(resources::ArgumentParser(
                      {"--room=0x0C", "--id=0x5C", "--tile=0x128", "--large"}))
                  .ok());
}
}  // namespace
}  // namespace yaze::cli::handlers
