#include "zelda3/dungeon/dungeon_wall_profile.h"
#include "zelda3/dungeon/dungeon_wall_joint_inspector.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "unit/zelda3/compiled_wall_profile_test_rom.h"

namespace yaze::zelda3 {
namespace {

using Json = nlohmann::json;

Json ValidSource() {
  return {{"schema_version", 1},
          {"profiles",
           {{{"id", "timber"},
             {"patterns",
              {{{"name", "upper_n"},
                {"pc_offset", 0x1E3A},
                {"words", {0x0890, 0x4890}}}}}}}},
          {"bindings", {{{"room", 0x104}, {"profile", "timber"}}}}};
}

TEST(DungeonWallProfileTest, ParsesImmutableSourceAndFullTileWords) {
  auto source = ValidSource();
  source["profiles"][0]["patterns"][0]["words"] = {0, 0xFFFF};
  auto parsed = ParseDungeonWallProfiles(source.dump());
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ((*parsed)->profiles().size(), 1);
  EXPECT_EQ((*parsed)->profiles()[0].patterns[0].words,
            (std::vector<uint16_t>{0, 0xFFFF}));
  EXPECT_EQ((*parsed)->source_text(), source.dump());
  EXPECT_TRUE((*parsed)->source_path().empty());
}

TEST(DungeonWallProfileTest, RejectsDuplicateJsonKeysAtEveryObjectDepth) {
  for (
      const std::string& source :
      {R"({"schema_version":1,"schema_version":1,"profiles":[],"bindings":[]})",
       R"({"schema_version":1,"profiles":[{"id":"a","id":"a","patterns":[]}],"bindings":[]})",
       R"({"schema_version":1,"profiles":[{"id":"a","patterns":[{"name":"n","pc_offset":6994,"words":[0],"words":[1]}]}],"bindings":[]})",
       R"({"schema_version":1,"profiles":[{"id":"a","patterns":[{"name":"n","pc_offset":6994,"words":[0]}]}],"bindings":[{"room":0,"room":0,"profile":"a"}]})"}) {
    EXPECT_FALSE(ParseDungeonWallProfiles(source).ok()) << source;
  }
}

TEST(DungeonWallProfileTest, RejectsUnknownFieldsAndMissingRequiredFields) {
  for (int depth = 0; depth < 4; ++depth) {
    auto source = ValidSource();
    Json* object = depth == 0   ? &source
                   : depth == 1 ? &source["profiles"][0]
                   : depth == 2 ? &source["profiles"][0]["patterns"][0]
                                : &source["bindings"][0];
    (*object)["typo"] = 1;
    EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  }
  for (const auto* field : {"schema_version", "profiles", "bindings"}) {
    auto source = ValidSource();
    source.erase(field);
    EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  }
}

TEST(DungeonWallProfileTest, RequiresUnsignedIntegerFields) {
  for (const Json& bad : {Json(true), Json(1.0), Json(-1), Json("1")}) {
    for (int field = 0; field < 6; ++field) {
      auto source = ValidSource();
      if (field == 0)
        source["schema_version"] = bad;
      if (field == 1)
        source["profiles"][0]["patterns"][0]["pc_offset"] = bad;
      if (field == 2)
        source["profiles"][0]["patterns"][0]["words"][0] = bad;
      if (field == 3)
        source["bindings"][0]["room"] = bad;
      if (field == 4)
        source["bindings"][0]["world"] = bad;
      if (field == 5)
        source["bindings"][0]["entrance"] = bad;
      EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
    }
  }
}

TEST(DungeonWallProfileTest, RejectsBomAndNegativeZeroLexemes) {
  EXPECT_FALSE(ParseDungeonWallProfiles(std::string("\xEF\xBB\xBF") +
                                        ValidSource().dump())
                   .ok());
  EXPECT_FALSE(
      ParseDungeonWallProfiles(
          R"({"schema_version":1,"profiles":[{"id":"a","patterns":[{"name":"upper_n","pc_offset":6994,"words":[-0]}]}],"bindings":[]})")
          .ok());
}

TEST(DungeonWallProfileTest, EnforcesIdentifiersAndUniqueNames) {
  for (const std::string& bad :
       std::vector<std::string>{"", "Upper", "a-b", "1a", "a b", "a/b",
                                "\xC3\xA9", std::string(49, 'a')}) {
    auto source = ValidSource();
    source["profiles"][0]["id"] = bad;
    EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
    source = ValidSource();
    source["profiles"][0]["patterns"][0]["name"] = bad;
    EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  }
  auto source = ValidSource();
  source["profiles"].push_back(source["profiles"][0]);
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  source = ValidSource();
  source["profiles"][0]["patterns"].push_back(
      source["profiles"][0]["patterns"][0]);
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
}

TEST(DungeonWallProfileTest, EnforcesPcAlignmentSpanAndWordBounds) {
  for (int pc : {0x1B50, 0x1B53, 0x8000}) {
    auto source = ValidSource();
    source["profiles"][0]["patterns"][0]["pc_offset"] = pc;
    EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  }
  auto source = ValidSource();
  source["profiles"][0]["patterns"][0]["pc_offset"] = 0x7FFE;
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  source["profiles"][0]["patterns"][0]["words"] = {0};
  EXPECT_TRUE(ParseDungeonWallProfiles(source.dump()).ok());
  source["profiles"][0]["patterns"][0]["words"] = {0x10000};
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  source["profiles"][0]["patterns"][0]["words"] = Json::array();
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
}

TEST(DungeonWallProfileTest, RejectsOverlappingSpansButAllowsAdjacentSpans) {
  auto source = ValidSource();
  source["profiles"][0]["patterns"].push_back(
      {{"name", "upper_s"}, {"pc_offset", 0x1E3C}, {"words", {0}}});
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  source["profiles"][0]["patterns"][1]["pc_offset"] = 0x1E3E;
  EXPECT_TRUE(ParseDungeonWallProfiles(source.dump()).ok());
}

TEST(DungeonWallProfileTest, EnforcesSchemaCountsAndPerProfileWordBudget) {
  auto source = ValidSource();
  source["schema_version"] = 0;
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  source = ValidSource();
  source["profiles"] = Json::array();
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  source = ValidSource();
  source["profiles"][0]["patterns"] = Json::array();
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  source = ValidSource();
  source["profiles"][0]["patterns"][0]["words"] = std::vector<int>(4096, 0);
  ASSERT_TRUE(ParseDungeonWallProfiles(source.dump()).ok());
  source["profiles"][0]["patterns"].push_back(
      {{"name", "extra"}, {"pc_offset", 0x5000}, {"words", {0}}});
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
}

TEST(DungeonWallProfileTest,
     ProfilesMayReuseBankAddressesBeyond32768TotalWords) {
  auto source = ValidSource();
  source["profiles"] = Json::array();
  for (int i = 0; i < 9; ++i) {
    source["profiles"].push_back({{"id", "profile_" + std::to_string(i)},
                                  {"patterns",
                                   {{{"name", "upper_n"},
                                     {"pc_offset", 0x1B52},
                                     {"words", std::vector<int>(4096, 0)}}}}});
  }
  source["bindings"] = Json::array();
  EXPECT_TRUE(ParseDungeonWallProfiles(source.dump()).ok());
}

TEST(DungeonWallProfileTest, EnforcesSourceAndCollectionItemLimits) {
  EXPECT_EQ(
      ParseDungeonWallProfiles(std::string(kWallProfileMaxSourceBytes + 1, ' '))
          .status()
          .code(),
      absl::StatusCode::kResourceExhausted);
  auto source = ValidSource();
  source["profiles"] = Json::array();
  for (int i = 0; i < 129; ++i) {
    auto profile = ValidSource()["profiles"][0];
    profile["id"] = "profile_" + std::to_string(i);
    source["profiles"].push_back(profile);
  }
  source["bindings"] = Json::array();
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  source = ValidSource();
  source["bindings"] = Json::array();
  for (int i = 0; i < 4097; ++i) {
    source["bindings"].push_back({{"room", 0}, {"profile", "timber"}});
  }
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
}

TEST(DungeonWallProfileTest, EnforcesBindingRangesAndExistingProfiles) {
  for (const auto& field : {"room", "world", "entrance"}) {
    auto source = ValidSource();
    source["bindings"][0][field] = std::string(field) == "room"    ? 0x128
                                   : std::string(field) == "world" ? 2
                                                                   : 0x100;
    EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  }
  auto source = ValidSource();
  source["bindings"][0]["profile"] = "missing";
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
}

TEST(DungeonWallProfileTest, RejectsDuplicateAndCrossingBindingsDuringParse) {
  auto source = ValidSource();
  source["bindings"].push_back(source["bindings"][0]);
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  source = ValidSource();
  source["bindings"] = {
      {{"room", 0x104}, {"profile", "timber"}, {"world", 0}},
      {{"room", 0x104}, {"profile", "timber"}, {"entrance", 4}}};
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  source["bindings"].push_back(
      {{"room", 0x104}, {"profile", "timber"}, {"world", 0}, {"entrance", 4}});
  EXPECT_FALSE(ParseDungeonWallProfiles(source.dump()).ok());
  source["bindings"][1] = {
      {"room", 0x104}, {"profile", "timber"}, {"world", 1}};
  EXPECT_TRUE(ParseDungeonWallProfiles(source.dump()).ok());
}

TEST(DungeonWallProfileTest, MissingContextCannotSatisfyConstrainedBinding) {
  auto source = ValidSource();
  source["bindings"][0]["world"] = 0;
  source["bindings"][0]["entrance"] = 4;
  auto parsed = ParseDungeonWallProfiles(source.dump());
  ASSERT_TRUE(parsed.ok());
  for (auto context : {WallProfileContext{0x104}, WallProfileContext{0x104, 0},
                       WallProfileContext{0x104, std::nullopt, 4}}) {
    auto result = ResolveWallProfile(**parsed, context, {});
    ASSERT_TRUE(result.ok());
    EXPECT_FALSE(result->profile_id().has_value());
  }
  auto result = ResolveWallProfile(**parsed, {0x104, 0, 4}, {});
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->profile_id(), "timber");
}

TEST(DungeonWallProfileTest, MostSpecificBindingWinsIndependentOfOrder) {
  auto source = ValidSource();
  auto other = source["profiles"][0];
  other["id"] = "specific";
  source["profiles"].push_back(other);
  source["bindings"].push_back({{"room", 0x104},
                                {"profile", "specific"},
                                {"world", 1},
                                {"entrance", 0x84}});
  auto parsed = ParseDungeonWallProfiles(source.dump());
  ASSERT_TRUE(parsed.ok());
  auto result = ResolveWallProfile(**parsed, {0x104, 1, 0x84}, {});
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->profile_id(), "specific");
  std::reverse(source["bindings"].begin(), source["bindings"].end());
  parsed = ParseDungeonWallProfiles(source.dump());
  ASSERT_TRUE(parsed.ok());
  result = ResolveWallProfile(**parsed, {0x104, 1, 0x84}, {});
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->profile_id(), "specific");
}

TEST(DungeonWallProfileTest,
     UnselectedPreservesLegacyAndSelectedBlocksPublication) {
  auto parsed = ParseDungeonWallProfiles(ValidSource().dump());
  ASSERT_TRUE(parsed.ok());
  DungeonTilePatterns legacy;
  legacy.source_path = "/legacy/house_walls.asm";
  legacy.source_text = "org $009E3A\n dw $0001";
  legacy.tokens[0x1E3A] = {0, 4};
  legacy.words = {{0x1E3A, 1}, {0x1E4A, 2}};
  auto unselected = ResolveWallProfile(**parsed, {0x28}, legacy);
  ASSERT_TRUE(unselected.ok());
  EXPECT_FALSE(unselected->profile_id());
  EXPECT_EQ(unselected->patterns().source_path, legacy.source_path);
  EXPECT_EQ(unselected->patterns().source_text, legacy.source_text);
  EXPECT_EQ(unselected->patterns().tokens.size(), legacy.tokens.size());
  EXPECT_EQ(unselected->patterns().words, legacy.words);
  auto selected = ResolveWallProfile(**parsed, {0x104}, legacy);
  ASSERT_TRUE(selected.ok());
  EXPECT_EQ(selected->patterns().words.at(0x1E3A), 0x0890);
  EXPECT_EQ(selected->patterns().words.at(0x1E4A), 2);
  EXPECT_TRUE(selected->patterns().source_path.empty());
  EXPECT_TRUE(selected->patterns().source_text.empty());
  EXPECT_TRUE(selected->patterns().tokens.empty());
  EXPECT_EQ(legacy.words.at(0x1E3A), 1);
}

TEST(DungeonWallProfileTest, RejectsInvalidResolutionContext) {
  auto parsed = ParseDungeonWallProfiles(ValidSource().dump());
  ASSERT_TRUE(parsed.ok());
  for (auto context :
       {WallProfileContext{-1}, WallProfileContext{0x128},
        WallProfileContext{0, 2}, WallProfileContext{0, std::nullopt, 0x100}}) {
    EXPECT_FALSE(ResolveWallProfile(**parsed, context, {}).ok());
  }
}

TEST(DungeonWallProfileTest, LoadsExactSourceWithoutCreatingMissingFiles) {
  const auto unique = std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count());
  const auto directory =
      std::filesystem::temp_directory_path() / ("yaze_wall_profile_" + unique);
  std::filesystem::create_directory(directory);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{directory};
  const auto path = directory / "profiles.json";
  EXPECT_EQ(LoadDungeonWallProfiles(path.string()).status().code(),
            absl::StatusCode::kNotFound);
  EXPECT_FALSE(std::filesystem::exists(path));
  const auto source = ValidSource().dump();
  {
    std::ofstream output(path);
    output << source;
  }
  auto parsed = LoadDungeonWallProfiles(path.string());
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ((*parsed)->source_text(), source);
  EXPECT_EQ((*parsed)->source_path(),
            std::filesystem::canonical(path).string());
}

TEST(CompiledWallProfileTest, ResolvesExistingTablesWithoutChangingRom) {
  Rom rom;
  const auto bytes = test::CompiledWallProfileRom();
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  auto result = ReadCompiledWallProfile(rom, 0xBD);
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_TRUE(result->has_value());
  EXPECT_EQ((*result)->blockset, 0x17);
  EXPECT_EQ((*result)->palette, 0x26);
  EXPECT_EQ((*result)->slot6_high_palette, 3);
  EXPECT_EQ((*result)->class_words.at(1).size(), 8);
  EXPECT_EQ((*result)->class_words.at(1).front(), 0x1580);
  EXPECT_EQ(rom.vector(), bytes);
  EXPECT_FALSE(ReadCompiledWallProfile(rom, 0xBC)->has_value());
}

TEST(CompiledWallProfileTest, HeaderOnlyKitMaskDoesNotInventProfileOverrides) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(test::CompiledWallProfileRom()).ok());
  auto result = ReadCompiledWallProfile(rom, 0xBC, 0x17);
  ASSERT_TRUE(result.ok());
  ASSERT_TRUE(result->has_value());
  EXPECT_EQ((*result)->blockset, 0xFF);
  EXPECT_EQ((*result)->palette, 0xFF);
  EXPECT_EQ((*result)->slot6_high_palette, 3);
  EXPECT_TRUE((*result)->class_words.empty());
  EXPECT_FALSE(ReadCompiledWallProfile(rom, 0xBC, 0x0B)->has_value());
}

TEST(CompiledWallProfileTest, RefusesUnknownVersionPointersAndAnimatedMask) {
  for (int mode = 0; mode < 4; ++mode) {
    auto bytes = test::CompiledWallProfileRom();
    if (mode == 0)
      bytes[0x226706] = 2;
    if (mode == 1)
      bytes[0x22660C] = 0x7E;
    if (mode == 2)
      bytes[0x226530] = 1;
    if (mode == 3)
      bytes[0x226350] = 0;
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(bytes).ok());
    EXPECT_FALSE(ReadCompiledWallProfile(rom, 0xBD).ok()) << mode;
  }
}

TEST(CompiledWallProfileTest, VanillaDispatchHasNoMask) {
  auto bytes = test::CompiledWallProfileRom();
  const std::array<uint8_t, 6> vanilla{0xA6, 0x0F, 0xE0, 0x04, 0xB0, 0xF7};
  std::copy(vanilla.begin(), vanilla.end(), bytes.begin() + 0x6636);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  auto result = ReadCompiledWallProfile(rom, 0xBD);
  ASSERT_TRUE(result.ok());
  EXPECT_FALSE(result->has_value());
}

TEST(DungeonWallJointInspectorTest,
     TracesSameLayerOverwriteBgCompositionAndWordDecode) {
  auto bytes = test::CompiledWallProfileRom();
  // Also assign room 0xBE to compiled profile 1 so kit_assigned_rooms shows
  // another room assignment independently from measured character usage.
  const size_t pc_be = (0x44u * 0x8000u) + (0xE0BEu & 0x7FFFu);
  bytes[pc_be] = 1;
  // Point object 0x002's subtype-1 tile table cleanly away from object 0x001
  // so inherited vanilla object 0x002 draws non-zero word 0x0412 on BG2.
  const size_t ptr_002 = kRoomObjectSubtype1 + (2 * 2);
  bytes[ptr_002] = 0x20;
  bytes[ptr_002 + 1] = 0x00;
  for (size_t i = 0; i < 16; ++i) {
    const size_t tile_pc = kRoomObjectTileAddress + 0x20 + (i * 2);
    bytes[tile_pc] = 0x12;
    bytes[tile_pc + 1] = 0x04;
  }

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  Room room = LoadRoomHeaderFromRom(&rom, 0xBD);
  room.SetLoaded(true);
  room.mutable_blocks()[6] = 0x33;

  // Two overlapping BG1 writers (list 0 then list 2) + one inherited BG2 writer
  // (list 1) at (10,10).
  RoomObject bg1_first(0x001, 10, 10, 0, 0);
  bg1_first.SetRom(&rom);
  RoomObject bg1_second(0x001, 10, 10, 0, 2);
  bg1_second.SetRom(&rom);
  RoomObject bg2_writer(0x002, 10, 10, 0, 1);
  bg2_writer.SetRom(&rom);

  room.GetTileObjects() = {bg1_first, bg2_writer, bg1_second};
  room.RenderObjectsToBackground();

  WallJointInspectRequest req;
  req.rom = &rom;
  req.loaded_room = &room;
  req.room_id = 0xBD;
  req.tile_x = 10;
  req.tile_y = 10;
  req.layer = WallJointLayerFilter::kAuto;
  req.neighborhood_radius = 1;
  req.scan_character_usage = false;

  auto inspected = InspectWallJoint(req);
  ASSERT_TRUE(inspected.ok()) << inspected.status();

  EXPECT_EQ(inspected->kit_source_kind, "compiled_wkpm");
  EXPECT_EQ(inspected->profile_id, 1);
  ASSERT_EQ(inspected->writers.size(), 3u);
  EXPECT_EQ(inspected->writers[0].list_index, 0);
  EXPECT_TRUE(inspected->writers[0].overwritten_same_layer);
  EXPECT_FALSE(inspected->writers[0].is_final_bg_writer);
  EXPECT_EQ(inspected->writers[1].list_index, 1);
  EXPECT_EQ(inspected->writers[1].target_layer, "bg2");
  EXPECT_FALSE(inspected->writers[1].overwritten_same_layer);
  EXPECT_TRUE(inspected->writers[1].is_final_bg_writer);
  EXPECT_EQ(inspected->writers[2].list_index, 2);
  EXPECT_EQ(inspected->writers[2].target_layer, "bg1");
  EXPECT_FALSE(inspected->writers[2].overwritten_same_layer);
  EXPECT_TRUE(inspected->writers[2].is_final_bg_writer);

  EXPECT_EQ(inspected->same_layer_overwritten_count, 1);
  EXPECT_TRUE(inspected->bg_composited);
  EXPECT_EQ(inspected->composition_mode,
            "same_layer_overwrite_and_bg_composition");
  EXPECT_EQ(inspected->effective_layer, "bg1");
  EXPECT_EQ(inspected->effective_tile.word, 0x1580);
  EXPECT_EQ(inspected->effective_tile.tile_id, 0x180);
  EXPECT_EQ(inspected->effective_tile.palette, 5);
  EXPECT_FALSE(inspected->effective_tile.priority);
  EXPECT_FALSE(inspected->effective_tile.h_flip);
  EXPECT_FALSE(inspected->effective_tile.v_flip);
  EXPECT_EQ(inspected->effective_tile.vram_slot, 6);
  EXPECT_EQ(inspected->effective_tile.tile_in_sheet, 0);
  EXPECT_EQ(inspected->source_sheet_id, 0x33);

  EXPECT_EQ(inspected->provenance,
            WallJointProvenance::kWallProfileClassOverride);
  EXPECT_FALSE(inspected->inherited);
  ASSERT_TRUE(inspected->final_bg2_writer.has_value());
  EXPECT_EQ(inspected->final_bg2_writer->provenance,
            WallJointProvenance::kInheritedVanillaRom);
  EXPECT_TRUE(inspected->final_bg2_writer->inherited);

  // Kit assignments remain separate from measured character usage.
  ASSERT_EQ(inspected->kit_assigned_rooms.size(), 1u);
  EXPECT_EQ(inspected->kit_assigned_rooms[0], 0xBE);
  EXPECT_FALSE(inspected->usage_scan_performed);
  EXPECT_TRUE(inspected->measured_character_uses.empty());
  EXPECT_EQ(inspected->neighbors.size(), 9u);
}

TEST(DungeonWallJointInspectorTest,
     LabelsUnmodeledLayoutBackgroundAndCustomCollision) {
  auto bytes = test::CompiledWallProfileRom();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  Room room = LoadRoomHeaderFromRom(&rom, 0xBD);
  room.SetLoaded(true);
  room.bg1_buffer().SetTileAt(14, 12, 0x2099);
  room.SetCollisionTile(14, 12, 0x08);

  WallJointInspectRequest req;
  req.rom = &rom;
  req.loaded_room = &room;
  req.room_id = 0xBD;
  req.tile_x = 14;
  req.tile_y = 12;
  req.scan_character_usage = false;

  auto inspected = InspectWallJoint(req);
  ASSERT_TRUE(inspected.ok()) << inspected.status();
  EXPECT_EQ(inspected->provenance, WallJointProvenance::kUnmodeledSource);
  EXPECT_TRUE(inspected->unmodeled);
  EXPECT_FALSE(inspected->unmodeled_reason.empty());
  ASSERT_TRUE(inspected->final_bg1_writer.has_value());
  EXPECT_EQ(inspected->final_bg1_writer->source_kind, "layout_background");
  EXPECT_EQ(inspected->effective_tile.word, 0x2099);
  EXPECT_TRUE(inspected->effective_tile.priority);
  EXPECT_TRUE(inspected->has_custom_collision_override);
  EXPECT_EQ(inspected->custom_collision_tile, 0x08);
}

}  // namespace
}  // namespace yaze::zelda3
