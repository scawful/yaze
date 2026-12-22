#include "cli/handlers/game/sprite_frame_ownership.h"

#include <array>
#include <cstdlib>
#include <filesystem>

#include "app/gfx/types/snes_tile.h"
#include "gtest/gtest.h"
#include "hacks/oracle/fortress_sprite_graphics.h"
#include "rom/snes.h"
#include "unique_temp_path.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "util/indexed_png.h"
#include "zelda3/dungeon/room_default_entrance.h"
#include "zelda3/sprite/sprite_frame_ownership.h"

namespace yaze::cli::handlers {
namespace {
using namespace yaze::zelda3;
using Json = nlohmann::json;

constexpr auto kRules = R"({
  "schema":"oracle.sprite_requirements.v1",
  "sprites":[
    {"id":"0x1D","name":"Darknut","kind":"static_sheet","slot":3,
     "allowed_sheets":["0x8E"],"specific_tiles":[{"slot":3,"tiles":[228,229,244,245]}]},
    {"id":"0x2C","name":"Goriya","kind":"static_sheet","slot":3,
     "allowed_sheets":["0xAB"],"alt_slot":{"slot":1,"allowed_sheets":["0xAB"]}},
    {"id":"0x5C","name":"Spark","kind":"static_sheet","slot":0,
     "allowed_sheets":["0x92"],"specific_tiles":[{"slot":0,"tiles":[40,41,56,57]}]},
    {"id":"0xCD","name":"ThunderGhost","kind":"static_sheet","slot":0,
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

TEST(SpriteFrameOwnershipTest,
     CastleReaderRequiresExactDrawTransferAndKeyOrder) {
  const char* path = std::getenv("YAZE_CASTLE_GUARD_ROM");
  const char* rules_path = std::getenv("YAZE_CASTLE_GUARD_RULES");
  if (!path || !rules_path)
    GTEST_SKIP() << "Set YAZE_CASTLE_GUARD_ROM and YAZE_CASTLE_GUARD_RULES";
  Rom rom;
  auto bytes = util::ReadBinaryFile(path);
  ASSERT_TRUE(bytes.ok()) << bytes.status();
  ASSERT_TRUE(rom.LoadFromData({bytes->begin(), bytes->end()}).ok());
  const auto rules = LoadSpriteRequirementsFromFile(rules_path);
  ASSERT_TRUE(rules.ok()) << rules.status();
  const std::array<uint8_t, 6> west{0x1D, 0x43, 0x43, 0x6F, 0x6F, 0x6D};
  const std::array<uint8_t, 5> key{0x48, 0x43, 0x1D, 0x6F, 0x6E};
  const auto check = [&](int room, std::span<const uint8_t> roster,
                         bool allowed) {
    const auto ctx = BuildDungeonSpriteLocationContext(
        rom, room, room == 0x70 ? 0x01 : 0x21, roster);
    ASSERT_TRUE(ctx.ok()) << ctx.status();
    EXPECT_EQ(ctx->castle_upload, allowed);
    const auto eval = EvaluateSpriteLocationLoad(0x1d, *ctx, &*rules);
    EXPECT_EQ(eval.ok(), allowed);
    if (allowed) {
      const auto conflicts =
          FindDynamicVramSlotConflicts(roster, *ctx, &*rules);
      EXPECT_TRUE(conflicts.empty())
          << "Unexpected shared tiles in room " << room;
    }
  };
  check(0x70, west, true);
  check(0x72, key, true);
  auto reordered = key;
  std::swap(reordered[0], reordered[1]);
  check(0x72, reordered, false);
  const auto draw = rom.ReadLong(SnesToPc(0x30806E + 3 * 0x1D));
  ASSERT_TRUE(draw.ok());
  for (auto address : std::array<uint32_t, 5>{0x698005, 0x008BAA, *draw + 0x18,
                                              0x6CB800, 0x79BD00}) {
    auto& value = rom.mutable_vector().at(SnesToPc(address));
    value ^= 1;
    check(0x70, west, false);
    value ^= 1;
  }
  check(0x70, west, true);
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
  const auto slot2 = rom.ReadLong(SnesToPc(0x00E1DF));
  ASSERT_TRUE(slot2.ok());
  const auto dispatch = rom.ReadLong(SnesToPc(*slot2 + 0x4A));
  ASSERT_TRUE(dispatch.ok());
  if (rom.vector().at(SnesToPc(*dispatch + 3)) == 0x23) {
    ASSERT_EQ(source(0x0AB, 0x19)->effective_sheets[2], 0x8F);
    EXPECT_EQ(source(0x0E9, 0x19)->effective_sheets[2], 0x8F);
    EXPECT_EQ(source(0x1AB, 0x19)->effective_sheets[2], 0x9A);
    EXPECT_EQ(source(0x00B, 0x35)->effective_sheets[2], 0x98);
    // A damaged ship-only branch invalidates the extended Spark proof too.
    auto& op = rom.mutable_vector().at(SnesToPc(*dispatch + 0x41));
    op ^= 1;
    EXPECT_EQ(source(0x0AB, 0x19)->effective_sheets[2], 0x9A);
    EXPECT_FALSE(source(0x00C, 0x3A)->spark_slot2_draw);
    op ^= 1;
  }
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

TEST(SpriteFrameOwnershipTest, FrameAndSelectedWorldMustAgree) {
  SpriteLocationContext context;
  context.context_id = 12;
  FrameOwnershipRequest request{.room = 12, .id = 92};
  auto evidence = Sample();
  const auto inspect = [&] {
    return AnalyzeSpriteFrame(request, context, {}, nullptr, &evidence,
                              std::nullopt, 2);
  };
  const auto unknown = inspect();
  ASSERT_TRUE(unknown.ok()) << unknown.status();
  EXPECT_TRUE(unknown->data["saved_world"].is_null());
  EXPECT_NE(unknown->text.find("Showing base sheets"), std::string::npos);
  evidence["saved_world"] = 64;
  const auto known = inspect();
  ASSERT_TRUE(known.ok()) << known.status();
  EXPECT_EQ(known->data["saved_world"], 64);
  EXPECT_EQ(known->data["fortress_pair_slot"], 2);
  request.saved_world = 0;
  EXPECT_FALSE(inspect().ok());
  evidence["saved_world"] = 0;
  ASSERT_TRUE(inspect().ok());
  EXPECT_EQ(inspect()->data["saved_world"], 0);
  EXPECT_FALSE(inspect()->data.contains("fortress_pair_slot"));
  request.saved_world.reset();
  for (const auto& world :
       Json::array({1, 65, 256, -1, false, "64", nullptr})) {
    SCOPED_TRACE(world.dump());
    evidence["saved_world"] = world;
    EXPECT_FALSE(inspect().ok());
  }
}

TEST(SpriteFrameOwnershipTest, KnightRemapNeverRewritesAnObservedTile) {
  const auto rules = LoadSpriteRequirementsFromJson(kRules);
  ASSERT_TRUE(rules.ok()) << rules.status();
  SpriteLocationContext context;
  context.context_id = 0x07C;
  context.effective_spr_gfx = 0x53;
  std::optional<uint8_t> pair_slot;
  context.raw_sheets = {0x92, 0x91, 0xA1, 0xC5};
  context.effective_sheets = context.raw_sheets;
  FrameOwnershipRequest request{.room = 0x07C, .id = 0x1D, .saved_world = 0x40};
  const auto inspect = [&](const Json* trace = nullptr) {
    return AnalyzeSpriteFrame(request, context, {0x1D, 0x8A}, &*rules, trace,
                              std::nullopt, pair_slot);
  };
  const auto unproved = inspect();
  ASSERT_TRUE(unproved.ok()) << unproved.status();
  EXPECT_EQ(unproved->data["load_status"], "missing_sheet");
  EXPECT_EQ(unproved->data["expected_slot"], 3);
  pair_slot = 2;
  const auto automatic = inspect();
  ASSERT_TRUE(automatic.ok()) << automatic.status();
  EXPECT_EQ(automatic->data["expected_slot"], 2);
  EXPECT_EQ(automatic->data["pose_source"], "compiled_fortress_tiles");
  EXPECT_EQ(automatic->data["pieces"].size(), 5u);
  EXPECT_EQ(automatic->data["pieces"][0]["tile"], 0x186);
  const auto& first = automatic->data["pieces"][0]["cells"][0];
  EXPECT_EQ(first["sheet"], 0x8E);
  EXPECT_EQ(first["donor_address"], 0x709A0E);
  EXPECT_EQ(first["donor_tile"], 32);
  EXPECT_EQ(first["packed_source"], "FortressEnemy_Pair");
  EXPECT_EQ(automatic->data["conflicting_cells"], 0);
  request.pose = {{.tile = 0x1E4, .large = true}};
  const auto manual = inspect();
  ASSERT_TRUE(manual.ok()) << manual.status();
  EXPECT_EQ(manual->data["pieces"][0]["tile"], 0x1E4);
  EXPECT_EQ(manual->data["conflicting_cells"], 4);
  request.pose.clear();
  auto trace = Sample();
  trace["room"] = 0x07C;
  trace["id"] = 0x1D;
  trace["saved_world"] = 64;
  trace["writers"] = Json::array();
  trace["oam"].erase(1);
  trace["oam"][0]["tile"] = 0xE4;
  const auto old_slot = inspect(&trace);
  ASSERT_TRUE(old_slot.ok()) << old_slot.status();
  EXPECT_EQ(old_slot->data["pieces"][0]["tile"], 0x1E4);
  EXPECT_EQ(old_slot->data["conflicting_cells"], 4);
  EXPECT_EQ(old_slot->data["load_status"], "satisfied");
  EXPECT_EQ(old_slot->data["cell_status"], "conflict");
  EXPECT_EQ(old_slot->text.find("Cell conflict."), 0u);
  EXPECT_EQ(old_slot->data["pieces"][0]["cells"][0]["packed_source"],
            "AbyssGbcSpr_Sheet_C5");
  trace["oam"][0]["tile"] = 0x8A;
  const auto correct_slot = inspect(&trace);
  ASSERT_TRUE(correct_slot.ok()) << correct_slot.status();
  EXPECT_EQ(correct_slot->data["pieces"][0]["tile"], 0x18A);
  EXPECT_EQ(correct_slot->data["conflicting_cells"], 0);
  EXPECT_EQ(correct_slot->data["cell_status"], "match");
  trace["writers"] = Json::array(
      {{{"source", "Recorded upload"}, {"tile", 0x18A}, {"sheet", 0xAB}}});
  const auto overwritten = inspect(&trace);
  ASSERT_TRUE(overwritten.ok()) << overwritten.status();
  EXPECT_EQ(overwritten->data["conflicting_cells"], 0);
  EXPECT_EQ(overwritten->data["conflicting_writer_cells"], 1);
  EXPECT_EQ(overwritten->data["cell_status"], "conflict");
  trace["writers"] = Json::array();
  // Moving to the right slot but keeping the old tile within it hits
  // the Goriya body. Slot-only checks miss all four mismatches.
  trace["oam"][0]["tile"] = 0xA4;
  const auto wrong_half = inspect(&trace);
  ASSERT_TRUE(wrong_half.ok());
  EXPECT_EQ(wrong_half->data["conflicting_cells"], 4);
  EXPECT_EQ(wrong_half->data["pieces"][0]["cells"][0]["sheet"], 0xAB);
  request.id = 0x2C;
  const auto goriya = inspect();
  ASSERT_TRUE(goriya.ok());
  EXPECT_EQ(goriya->data["pieces"].size(), 7u);
  EXPECT_EQ(goriya->data["conflicting_cells"], 0);
  request.id = 0xCD;
  const auto ghost = inspect();
  ASSERT_TRUE(ghost.ok());
  EXPECT_EQ(ghost->data["compiled_source"], "AbyssGbcEnm_Sheet_B0");
  EXPECT_EQ(ghost->data["pieces"].size(), 12u);
  EXPECT_EQ(ghost->data["conflicting_cells"], 0);
  request.id = 0x8A;
  const auto neighbor = inspect();
  ASSERT_TRUE(neighbor.ok()) << neighbor.status();
  EXPECT_EQ(neighbor->data["expected_slot"], 3);
  EXPECT_EQ(neighbor->data["pose_source"], "catalog_tiles");
  EXPECT_EQ(neighbor->data["conflicting_cells"], 0);
}

TEST(SpriteFrameOwnershipTest, FortressRequiresBothLoadsRosterAndActualPack) {
  const char* path = std::getenv("YAZE_WORLD_SHEETS_ROM");
  if (!path || !*path)
    GTEST_SKIP() << "Set YAZE_WORLD_SHEETS_ROM for the verified Fortress";
  Rom rom;
  auto bytes = util::ReadBinaryFile(path);
  ASSERT_TRUE(bytes.ok()) << bytes.status();
  ASSERT_TRUE(rom.LoadFromData({bytes->begin(), bytes->end()}).ok());
  const std::vector<uint8_t> roster{0x1E, 0x1D, 0x1D, 0xCD, 0xCD, 0x2C, 0x2C};
  const auto row = BuildDungeonSpriteLocationContext(rom, 0x7C, 0x13, roster);
  ASSERT_TRUE(row.ok());
  const auto probe = [&]() {
    return fortress::VerifiedPairSlot(rom, 0x7C, 0x53, row->raw_sheets, roster);
  };
  ASSERT_EQ(probe(), 2);
  EXPECT_FALSE(
      fortress::VerifiedPairSlot(rom, 0x17C, 0x53, row->raw_sheets, roster));
  EXPECT_FALSE(
      fortress::VerifiedPairSlot(rom, 0x7C, 0x52, row->raw_sheets, roster));
  auto swapped = roster;
  std::swap(swapped[0], swapped[1]);
  EXPECT_FALSE(
      fortress::VerifiedPairSlot(rom, 0x7C, 0x53, row->raw_sheets, swapped));
  auto changed = row->raw_sheets;
  changed[3] = 0x8E;
  EXPECT_FALSE(fortress::VerifiedPairSlot(rom, 0x7C, 0x53, changed, roster));
  const auto prep = rom.ReadLong(SnesToPc(0x30836B + 3 * 0xCD));
  ASSERT_TRUE(prep.ok());
  const auto helper = rom.ReadLong(SnesToPc(*prep + 0x3C));
  ASSERT_TRUE(helper.ok());
  const auto reload = rom.ReadLong(SnesToPc(0x028287));
  ASSERT_TRUE(reload.ok());
  const auto ghost = rom.ReadLong(SnesToPc(0x708098));
  ASSERT_TRUE(ghost.ok());
  for (uint32_t addr : std::initializer_list<uint32_t>{0x028A97,
                                                       0x028D10,
                                                       0x0294E6,
                                                       0x028286,
                                                       0x029BA7,
                                                       0x0AEF48,
                                                       0x3A988A,
                                                       *reload,
                                                       0x00DA6F,
                                                       0x00E772,
                                                       0x23FC00,
                                                       0x6F9700,
                                                       0x6F9800,
                                                       0x698400,
                                                       0x6987EF,
                                                       0x708098,
                                                       *ghost,
                                                       0x3080C5,
                                                       0x6F9AE7,
                                                       0x6F995C,
                                                       0x3080F2,
                                                       *prep,
                                                       (*helper & 0x7FFFFF),
                                                       0x33FB60,
                                                       0x709A0E,
                                                       0x708092}) {
    SCOPED_TRACE(addr);
    auto& byte = rom.mutable_vector().at(SnesToPc(addr));
    byte ^= 1;
    const auto bad = probe();
    byte ^= 1;
    EXPECT_FALSE(bad);
  }
  ASSERT_EQ(probe(), 2);
}

TEST(SpriteFrameOwnershipTest, PackedSheetsPreserveStricterProjectRules) {
  SpriteLocationContext context;
  context.context_id = 0x06D;
  context.effective_spr_gfx = 0x63;
  context.raw_sheets = {0x92, 0x9F, 0x9B, 0xA4};
  context.effective_sheets = context.raw_sheets;
  FrameOwnershipRequest request{.room = 0x6D, .id = 0x1D, .saved_world = 0x40};
  auto doc = Json::parse(kRules);
  doc["sprites"][0]["allowed_sheets"] = Json::array({"0x95"});
  auto rules = LoadSpriteRequirementsFromJson(doc.dump());
  ASSERT_TRUE(rules.ok());
  const auto result =
      AnalyzeSpriteFrame(request, context, {0x1D}, &*rules, nullptr, 0x23, 3);
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->data["load_status"], "missing_sheet");
  EXPECT_FALSE(result->data.contains("compiled_source"));
  EXPECT_EQ(result->data["conflicting_cells"], 4);
  EXPECT_EQ(result->data["page1"][1], 0x9F);
  EXPECT_EQ(result->data["page1"][2], 0x9B);
  EXPECT_EQ(result->data["raw_page1"][3], 0xA4);
  EXPECT_EQ(result->data["pieces"][0]["cells"][0]["sheet"], 0xAB);
}

TEST(SpriteFrameOwnershipTest, SavedWorldMustBeAnExplicitGameValue) {
  SpriteFrameOwnershipCommandHandler command;
  const auto check = [&](std::string world) {
    return command.ValidateArgs(resources::ArgumentParser(
        {"--room=0x07C", "--id=0x1D", std::move(world)}));
  };
  EXPECT_TRUE(check("--saved-world=0x00").ok());
  EXPECT_TRUE(check("--saved-world=0x40").ok());
  EXPECT_FALSE(check("--saved-world").ok());
  EXPECT_FALSE(check("--saved-world=").ok());
  EXPECT_FALSE(check("--saved-world=0x140").ok());
  EXPECT_FALSE(check("--saved-world=0x01").ok());
  EXPECT_FALSE(check("--saved-world=0x40oops").ok());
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

FrameOwnershipReport PackedPose(int tile, int sheet, int donor_tile) {
  FrameOwnershipReport report;
  report.data = {{"room", 0x07C},
                 {"id", sheet == 0xB0   ? 0xCD
                        : sheet == 0xAB ? 0x2C
                                        : 0x1D},
                 {"load_status", "ok"}};
  auto& cells = report.data["pieces"][0]["cells"];
  for (int offset : {0, 1, 16, 17}) {
    Json cell = {{"tile", tile + offset},
                 {"sheet", sheet},
                 {"expected", Json::array({sheet ? sheet : 0x8E})},
                 {"packed_source", sheet == 0xB0 ? "AbyssGbcEnm_Sheet_B0"
                                                 : "FortressEnemy_Pair"}};
    if (donor_tile >= 0) {
      cell["donor_tile"] = donor_tile + offset;
      if (sheet == 0x8E)
        cell["donor_address"] = 0x709A0E;
    }
    cells.push_back(std::move(cell));
  }
  return report;
}

TEST(SpriteFrameOwnershipTest, RejectsUnverifiedPackedSourcesBeforeWriting) {
  auto fixture = test::BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 1;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto path = test::UniqueTempPath("unverified_pack", ".png");
  auto report = PackedPose(0x186, 0x8E, 32);
  const auto reject = [&](const char* message) {
    const auto status = ExportSpriteFrameComparison(rom, path.string(), report);
    EXPECT_FALSE(status.ok());
    EXPECT_NE(status.message().find(message), std::string::npos) << status;
    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_FALSE(report.data.contains("comparison_png"));
  };
  reject("Unverified sprite graphics");
  auto& cell = report.data["pieces"][0]["cells"][0];
  cell["donor_address"] = 0x70A966;
  reject("Invalid packed OBJ donor");
  cell["donor_address"] = 0x709A0E;
  cell["donor_tile"] = 64;
  reject("Invalid packed OBJ donor");
  cell["donor_tile"] = 32;
  cell["packed_source"] = "unknown";
  reject("Unknown packed OBJ source");
}

TEST(SpriteFrameOwnershipTest, StalePackedKnightShowsOnlyTheSwitchItReads) {
  auto fixture = test::BuildGfxSheetTestRom();
  fixture.bytes[0x7FD9] = 1;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  auto report = PackedPose(0x1E4, 0x8E, -1);
  report.data["compiled_source"] = "FortressEnemy_Pair";
  for (auto& cell : report.data["pieces"][0]["cells"]) {
    cell.erase("packed_source");
    cell["sheet"] = 0xC5;
  }
  const auto png = test::UniqueTempPath("stale_knight", ".png");
  const auto status = ExportSpriteFrameComparison(rom, png.string(), report);
  ASSERT_TRUE(status.ok()) << status;
  std::filesystem::remove(png);
  const auto& group = report.data.at("comparison_png").at("groups").at(0);
  EXPECT_EQ(group["loaded"], 0xC5);
  EXPECT_TRUE(group["expected"].empty());
  EXPECT_FALSE(group.contains("packed_source"));
}

TEST(SpriteFrameOwnershipTest, ExportsActualFortressPackAndOffsetDonor) {
  const char* path = std::getenv("YAZE_WORLD_SHEETS_ROM");
  if (!path || !*path)
    GTEST_SKIP() << "Set YAZE_WORLD_SHEETS_ROM for the verified Fortress";
  Rom rom;
  auto bytes = util::ReadBinaryFile(path);
  ASSERT_TRUE(bytes.ok()) << bytes.status();
  ASSERT_TRUE(rom.LoadFromData({bytes->begin(), bytes->end()}).ok());
  const auto png = test::UniqueTempPath("fortress_pack", ".png");
  // Knight poses are shifted into the pair. Goriya stays at its original
  // cells. Ghost graphics are a direct upload with no separate donor column.
  const auto check = [&](int tile, int sheet, int source, int original,
                         int expected_index) {
    SCOPED_TRACE(tile);
    auto report = PackedPose(tile, sheet, original);
    const auto status = ExportSpriteFrameComparison(rom, png.string(), report);
    ASSERT_TRUE(status.ok()) << status;
    auto encoded = util::ReadBinaryFile(png.string());
    std::filesystem::remove(png);
    ASSERT_TRUE(encoded.ok()) << encoded.status();
    auto image = util::DecodePng(*encoded);
    ASSERT_TRUE(image.ok()) << image.status();
    const auto& groups = report.data.at("comparison_png").at("groups");
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_EQ(groups[0]["loaded"], sheet);
    EXPECT_EQ(groups[0]["packed_address"], source);
    ASSERT_EQ(image->height, 276);
    ASSERT_EQ(image->width, original < 0 ? 216 : 432);
    // Index at (2,1) of the 16x16 block, sampled from the editable donors.
    const int sample = ((70 + 12) * image->width + 12 + 24) * 4;
    EXPECT_EQ(image->rgba[sample], expected_index * 255 / 7);
    if (original < 0) {
      EXPECT_TRUE(groups[0]["expected"].empty());
      EXPECT_FALSE(groups[0].contains("donor_tile"));
      return;
    }
    EXPECT_EQ(groups[0]["donor_tile"], original);
    EXPECT_EQ(groups[0]["expected"], Json::array({sheet}));
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 16; ++x) {
        const int p = ((70 + y * 12) * image->width + 12 + x * 12) * 4;
        EXPECT_EQ(image->rgba[p], image->rgba[p + 216 * 4]);
      }
    }
  };
  check(0x186, 0x8E, 0x698400, 32, 7);
  check(0x180, 0xAB, 0x698400, 0, 5);
  const auto ghost = rom.ReadLong(SnesToPc(0x708098));
  ASSERT_TRUE(ghost.ok());
  ASSERT_TRUE(*ghost == 0x70A966 || *ghost == 0x70A959);
  check(0x120, 0xB0, *ghost, -1, 4);
  check(0x1A8, 0, 0x698400, -1, 0);
  for (uint32_t address :
       std::initializer_list<uint32_t>{0x698400, 0x709A0E, *ghost, 0x708098}) {
    auto report = address == *ghost ? PackedPose(0x120, 0xB0, -1)
                                    : PackedPose(0x186, 0x8E, 32);
    auto& byte = rom.mutable_vector().at(SnesToPc(address));
    byte ^= 1;
    EXPECT_FALSE(ExportSpriteFrameComparison(rom, png.string(), report).ok());
    EXPECT_FALSE(std::filesystem::exists(png));
    byte ^= 1;
  }
}

constexpr auto kAbyssRules = R"({
  "schema":"oracle.sprite_requirements.v1",
  "sprites":[
    {"id":"0x47","name":"TorchFreezeSlug","kind":"dynamic_vram",
     "world_gate":"0x40","dynamic_vram":{"reads_slots":[],"vram_slots":[1]}},
    {"id":"0x49","name":"Caromadillo","kind":"dynamic_vram",
     "world_gate":"0x40","dynamic_vram":{"reads_slots":[],"vram_slots":[1]}},
    {"id":"0x4C","name":"Geldman","kind":"static_sheet","slot":2,
     "allowed_sheets":["0x85"]},
    {"id":"0x4F","name":"Popo2","kind":"static_sheet","slot":1,
     "allowed_sheets":["0x93","0x9F"]},
    {"id":"0x8F","name":"Blob","kind":"static_sheet","slot":1,
     "allowed_sheets":["0x80","0x91","0x93","0x9F"]},
    {"id":"0x91","name":"StalfosKnight","kind":"static_sheet","slot":1,
     "allowed_sheets":["0x93"]},
    {"id":"0x99","name":"UngatedActor","kind":"static_sheet","slot":2,
     "allowed_sheets":["0x85"]}
  ]})";

TEST(SpriteFrameOwnershipTest, WorldGateMismatchMatchAndAbsentControls) {
  const auto rules = LoadSpriteRequirementsFromJson(kAbyssRules);
  ASSERT_TRUE(rules.ok()) << rules.status();

  SpriteLocationContext context;
  context.context_id = 0x034;
  context.effective_spr_gfx = 0x41;
  context.effective_sheets = {0x92, 0x93, 0x85, 0xC5};

  // (1) Explicit Light World vs $49 world_gate 0x40 -> finding emitted.
  const auto lw_explicit =
      AnalyzeSpriteFrame({.room = 0x034, .id = 0x49, .saved_world = 0x00},
                         context, {0x49}, &*rules);
  ASSERT_TRUE(lw_explicit.ok()) << lw_explicit.status();
  EXPECT_EQ(lw_explicit->data["load_status"], "dynamic");
  EXPECT_EQ(lw_explicit->data["world_gate"], 0x40);
  EXPECT_EQ(lw_explicit->data["world_gate_mismatch"], true);
  EXPECT_EQ(lw_explicit->data["world_gate_source"], "explicit");
  ASSERT_EQ(lw_explicit->data["findings"].size(), 1u);
  EXPECT_EQ(lw_explicit->data["findings"][0]["id"], "world_gate_mismatch");
  EXPECT_NE(lw_explicit->text.find("never spawns in this world"),
            std::string::npos);

  // Reaching-entrance Light World (entrance $25 on map $1E) with omitted
  // --saved-world still detects mismatch while keeping saved_world null.
  RoomDefaultEntrance lw_entry;
  lw_entry.entrance_id = 0x25;
  lw_entry.source = RoomEntranceSource::kDirect;
  const RoomReachingWorlds lw_reach =
      ResolveRoomReachingWorlds(lw_entry, {{0x25, {0x1E}}});
  ASSERT_EQ(lw_reach.unambiguous_world(), 0x00);
  const auto lw_inferred =
      AnalyzeSpriteFrame({.room = 0x034, .id = 0x49}, context, {0x49}, &*rules,
                         nullptr, std::nullopt, std::nullopt, &lw_reach);
  ASSERT_TRUE(lw_inferred.ok()) << lw_inferred.status();
  EXPECT_TRUE(lw_inferred->data["saved_world"].is_null());
  EXPECT_EQ(lw_inferred->data["world_gate_mismatch"], true);
  EXPECT_EQ(lw_inferred->data["world_gate_source"], "reaching_entrance");
  EXPECT_EQ(lw_inferred->data["reaching_worlds"], Json::array({0x00}));

  // (2a) Dark World / Abyss match control -> no mismatch finding.
  const auto dw_match =
      AnalyzeSpriteFrame({.room = 0x034, .id = 0x49, .saved_world = 0x40},
                         context, {0x49}, &*rules);
  ASSERT_TRUE(dw_match.ok()) << dw_match.status();
  EXPECT_EQ(dw_match->data["world_gate"], 0x40);
  EXPECT_EQ(dw_match->data["world_gate_mismatch"], false);
  EXPECT_TRUE(dw_match->data["findings"].empty());

  // (2b) Absent world_gate control -> null gate, no mismatch finding.
  const auto ungated =
      AnalyzeSpriteFrame({.room = 0x034, .id = 0x99, .saved_world = 0x00},
                         context, {0x99}, &*rules);
  ASSERT_TRUE(ungated.ok()) << ungated.status();
  EXPECT_TRUE(ungated->data["world_gate"].is_null());
  EXPECT_EQ(ungated->data["world_gate_mismatch"], false);
  EXPECT_TRUE(ungated->data["findings"].empty());

  // Ambiguous (both LW + DW) and special-map (>= 0x80) entrances do not
  // fabricate a world gate mismatch.
  const RoomReachingWorlds both =
      ResolveRoomReachingWorlds(lw_entry, {{0x25, {0x1E, 0x46}}});
  EXPECT_FALSE(both.unambiguous_world().has_value());
  const auto both_res =
      AnalyzeSpriteFrame({.room = 0x034, .id = 0x49}, context, {0x49}, &*rules,
                         nullptr, std::nullopt, std::nullopt, &both);
  ASSERT_TRUE(both_res.ok());
  EXPECT_EQ(both_res->data["world_gate_mismatch"], false);
  EXPECT_TRUE(both_res->data["findings"].empty());
}

TEST(SpriteFrameOwnershipTest, DynamicSlot1OverlapsStaticSlot1Peers) {
  const auto rules = LoadSpriteRequirementsFromJson(kAbyssRules);
  ASSERT_TRUE(rules.ok()) << rules.status();

  SpriteLocationContext context;
  context.context_id = 0x014;
  context.effective_spr_gfx = 0x66;
  context.effective_sheets = {0x92, 0x93, 0x85, 0xC5};

  // (3) Unplaced $47 evaluated against room $014 holding $91, $8F, $4F on slot
  // 1 and $4C on slot 2 -> flags all three slot-1 peers, ignores slot-2 peer.
  const auto report =
      AnalyzeSpriteFrame({.room = 0x014, .id = 0x47, .saved_world = 0x40},
                         context, {0x91, 0x8F, 0x4F, 0x4C}, &*rules);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_EQ(report->data["placements"], 0);
  EXPECT_EQ(report->data["world_gate_mismatch"], false);
  ASSERT_EQ(report->data["dynamic_vram_conflicts"].size(), 3u);
  ASSERT_EQ(report->data["findings"].size(), 3u);
  for (const auto& peer : report->data["peers"]) {
    const int pid = peer["id"].get<int>();
    if (pid == 0x4C) {
      EXPECT_TRUE(peer["shared_slots"].empty());
    } else {
      ASSERT_EQ(peer["shared_slots"].size(), 1u);
      EXPECT_EQ(peer["shared_slots"][0]["slot"], 1);
      EXPECT_EQ(peer["shared_slots"][0]["dynamic_vram_conflict"], true);
    }
  }
  EXPECT_NE(report->text.find("Dynamic VRAM slot 1 written by $47"),
            std::string::npos);

  // Reverse direction: inspecting static $91 beside dynamic $47 also flags.
  const auto reverse =
      AnalyzeSpriteFrame({.room = 0x014, .id = 0x91, .saved_world = 0x40},
                         context, {0x91, 0x47}, &*rules);
  ASSERT_TRUE(reverse.ok()) << reverse.status();
  ASSERT_EQ(reverse->data["dynamic_vram_conflicts"].size(), 1u);
  EXPECT_EQ(reverse->data["dynamic_vram_conflicts"][0]["dynamic_sprite_id"],
            0x47);
  EXPECT_EQ(reverse->data["dynamic_vram_conflicts"][0]["static_sprite_id"],
            0x91);

  // (4) Disjoint dynamic slot 1 vs static slot 2 control -> no conflict.
  const auto disjoint =
      AnalyzeSpriteFrame({.room = 0x014, .id = 0x47, .saved_world = 0x40},
                         context, {0x4C}, &*rules);
  ASSERT_TRUE(disjoint.ok()) << disjoint.status();
  EXPECT_TRUE(disjoint->data["dynamic_vram_conflicts"].empty());
  EXPECT_TRUE(disjoint->data["findings"].empty());
}
}  // namespace
}  // namespace yaze::cli::handlers
