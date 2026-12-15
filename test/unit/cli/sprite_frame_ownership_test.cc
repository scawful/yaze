#include "cli/handlers/game/sprite_frame_ownership.h"

#include <cstdlib>
#include <filesystem>

#include "app/gfx/types/snes_tile.h"
#include "gtest/gtest.h"
#include "rom/snes.h"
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

TEST(SpriteFrameOwnershipTest, CompiledSlotOnlyMovesAutomaticSparkTiles) {
  auto rules = LoadSpriteRequirementsFromJson(kRules);
  ASSERT_TRUE(rules.ok()) << rules.status();
  SpriteLocationContext context;
  context.context_id = 0x00C;
  context.effective_spr_gfx = 0x7A;
  context.raw_sheets = {0xB0, 0xAB, 0x98, 0xC5};
  context.effective_sheets = {0xB0, 0xAB, 0x92, 0x8E};
  FrameOwnershipRequest request{.room = 0x00C, .id = 0x5C};
  const auto inspect = [&] {
    return AnalyzeSpriteFrame(request, context, {0x5C, 0xCD}, &*rules);
  };
  auto raw = inspect();
  ASSERT_TRUE(raw.ok());
  EXPECT_EQ(raw->data["conflicting_cells"], 4);
  context.spark_slot2_draw = true;
  auto remapped = inspect();
  ASSERT_TRUE(remapped.ok());
  EXPECT_EQ(remapped->data["expected_slot"], 2);
  EXPECT_EQ(remapped->data["conflicting_cells"], 0);
  EXPECT_EQ(remapped->data["pieces"][0]["tile"], 0x1A8);
  EXPECT_EQ(remapped->data["pieces"][3]["tile"], 0x1B9);
  EXPECT_EQ(remapped->data["pose_source"], "compiled_spark_tiles");
  EXPECT_EQ(remapped->data["raw_page1"][2], 0x98);
  EXPECT_EQ(remapped->data["page1"][2], 0x92);
  request.pose = {{.tile = 0x128, .large = true}};
  const auto manual = inspect();
  ASSERT_TRUE(manual.ok());
  EXPECT_EQ(manual->data["pieces"][0]["tile"], 0x128);
  request = {.room = 12, .id = 0xCD};
  auto ghost = inspect();
  ASSERT_TRUE(ghost.ok());
  EXPECT_EQ(ghost->data["expected_slot"], 0);
  EXPECT_EQ(ghost->data["page1"][0], 0xB0);
}

TEST(SpriteFrameOwnershipTest, RoomIdAloneCannotEnableCompiledSheets) {
  auto fixture = test::BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 1;
  fixture.bytes[kSpriteBlocksetTablePc + 0x7A * 4 + 2] = 0x25;
  fixture.bytes[kSpriteBlocksetTablePc + 0x7A * 4 + 3] = 0x52;
  fixture.bytes[kSpriteBlocksetTablePc + 0x77 * 4 + 3] = 0x38;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto spark = BuildDungeonSpriteLocationContext(rom, 12, 0x3A, {});
  ASSERT_TRUE(spark.ok());
  EXPECT_FALSE(spark->spark_slot2_draw);
  EXPECT_EQ(spark->effective_sheets[2], 0x98);
  EXPECT_EQ(spark->effective_sheets[3], 0xC5);
  const auto spike = BuildDungeonSpriteLocationContext(rom, 0x13D, 0x37, {});
  ASSERT_TRUE(spike.ok());
  EXPECT_EQ(spike->effective_sheets[3], 0xAB);
}

TEST(SpriteFrameOwnershipTest, CannonSheetNeedsMatchingLoadersRoomAndGroup) {
  auto fixture = test::BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 1;
  for (int group : {0x75, 0x7A})
    fixture.bytes[kSpriteBlocksetTablePc + group * 4 + 2] = 0x25;
  const auto write = [&](uint32_t addr, std::initializer_list<uint8_t> code) {
    for (uint8_t value : code)
      fixture.bytes.at(SnesToPc(addr++)) = value;
  };
  write(0x00E1DE, {0x22, 0x00, 0x80, 0x05});
  write(0x00D757, {0x22, 0x00, 0x80, 0x05});
  write(0x058048, {0x68, 0x5c, 0x00, 0x81, 0x05});
  write(0x058100,
        {0xc9, 0x25, 0xd0, 0x2e, 0x48, 0xa5, 0x1b, 0xc9, 0x01, 0xd0, 0x26,
         0xa5, 0xa1, 0xd0, 0x22, 0xa5, 0xa0, 0xc9, 0x0b, 0xd0, 0x0c, 0xad,
         0xa3, 0x0a, 0xc9, 0x75, 0xd0, 0x15, 0x68, 0xa9, 0x2e, 0x80, 0x11,
         0xc9, 0x0c, 0xd0, 0x0c, 0xad, 0xa3, 0x0a, 0xc9, 0x7a, 0xd0, 0x05,
         0x68, 0xa9, 0x1f, 0x80, 0x01, 0x68, 0x8f, 0xfe, 0xc2, 0x7e, 0x6b});
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto source = [&](int room, uint8_t set) {
    return BuildDungeonSpriteLocationContext(rom, room, set, {});
  };
  const auto cannon = source(0x00B, 0x35);
  ASSERT_TRUE(cannon.ok());
  EXPECT_EQ(cannon->raw_sheets[2], 0x98);
  EXPECT_EQ(cannon->effective_sheets[2], 0xA1);
  EXPECT_FALSE(cannon->spark_slot2_draw);
  EXPECT_EQ(source(0x10B, 0x35)->effective_sheets[2], 0x98);
  EXPECT_EQ(source(0x04B, 0x35)->effective_sheets[2], 0x98);
  EXPECT_EQ(source(0x00B, 0x3A)->effective_sheets[2], 0x98);
  EXPECT_EQ(source(0x00C, 0x3A)->effective_sheets[2], 0x98);
  for (uint32_t addr : {0x00E1DE, 0x00D758, 0x058048, 0x05811E, 0x058132}) {
    SCOPED_TRACE(addr);
    auto& byte = rom.mutable_vector().at(SnesToPc(addr));
    byte ^= 1;
    EXPECT_EQ(source(0x00B, 0x35)->effective_sheets[2], 0x98);
    byte ^= 1;
  }
  rom.mutable_vector().at(kSpriteBlocksetTablePc + 0x75 * 4 + 2) = 0x1F;
  EXPECT_EQ(source(0x00B, 0x35)->effective_sheets[2], 0x92);
}

TEST(SpriteFrameOwnershipTest, BothLoadPathsAndDrawMustMatchOnOracle) {
  const char* path = std::getenv("YAZE_ORACLE_HAZARD_ROM");
  if (!path || !*path)
    GTEST_SKIP() << "Set YAZE_ORACLE_HAZARD_ROM for the compiled fixture";
  Rom rom;
  auto bytes = util::ReadBinaryFile(path);
  ASSERT_TRUE(bytes.ok()) << bytes.status();
  const auto loaded = rom.LoadFromData({bytes->begin(), bytes->end()});
  ASSERT_TRUE(loaded.ok()) << loaded;
  const auto source = [&](int room, uint8_t set) {
    return BuildDungeonSpriteLocationContext(rom, room, set, {});
  };
  const auto spark = source(0x00C, 0x3A);
  ASSERT_TRUE(spark.ok());
  EXPECT_TRUE(spark->spark_slot2_draw);
  EXPECT_EQ(spark->effective_sheets,
            (std::array<uint8_t, 4>{0xB0, 0xAB, 0x92, 0x8E}));
  EXPECT_EQ(source(0x13D, 0x37)->effective_sheets[3], 0xC5);
  EXPECT_EQ(source(0x0F6, 0x37)->effective_sheets[3], 0xAB);
  EXPECT_EQ(source(0x00D, 0x3A)->effective_sheets[2], 0x98);
  EXPECT_EQ(BuildDungeonSpriteLocationContext(rom, 12, 0x3A, {}, false)
                ->effective_sheets,
            spark->raw_sheets);
  for (uint32_t addr :
       {0x00E1DE, 0x00D757, 0x05933F, 0x06DB60, 0x06DA7D, 0x00E1ED, 0x00D775}) {
    SCOPED_TRACE(addr);
    auto& byte = rom.mutable_vector().at(SnesToPc(addr));
    byte ^= 1;
    const auto probe = source(12, 0x3A);
    const auto other = source(0x13D, 0x37);
    byte ^= 1;
    ASSERT_TRUE(probe.ok() && other.ok());
    const bool slot3 = addr == 0x00E1ED || addr == 0x00D775;
    EXPECT_EQ(probe->spark_slot2_draw, slot3);
    EXPECT_EQ(probe->effective_sheets[2], slot3 ? 0x92 : 0x98);
    EXPECT_EQ(other->effective_sheets[3], slot3 ? 0xAB : 0xC5);
  }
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
