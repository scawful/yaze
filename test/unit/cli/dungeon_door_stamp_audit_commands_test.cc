#include "cli/handlers/game/dungeon_door_stamp_audit_commands.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "cli/service/command_registry.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "rom/snes.h"
#include "unique_temp_path.h"
#include "zelda3/dungeon/door_stamp_audit.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::cli {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr int kRomSize = 0x400000;
constexpr int kObjectPointerTablePc = 0x070000;
constexpr int kObjectDataPc = 0x060000;

void WriteWord(std::vector<uint8_t>& buf, size_t offset, uint16_t value) {
  buf[offset] = static_cast<uint8_t>(value & 0xFF);
  buf[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
}

void WriteLong24(std::vector<uint8_t>& buf, size_t offset, uint32_t value) {
  buf[offset] = static_cast<uint8_t>(value & 0xFF);
  buf[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
  buf[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
}

void WriteText(const fs::path& path, const std::string& content) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << content;
}

std::string FormatWordsRow(const std::vector<uint16_t>& words, int start,
                           int cols) {
  std::ostringstream ss;
  ss << "  dw ";
  for (int c = 0; c < cols; ++c) {
    if (c > 0)
      ss << ", ";
    ss << absl::StrFormat("$%04X", words[start + c]);
  }
  return ss.str();
}

Json ParseAuditJson(const std::string& raw) {
  return Json::parse(raw).at("Dungeon Door Stamp Audit");
}

std::vector<uint16_t> CleanPassageN() {
  return {
      0x2843, 0x2844, 0x6880, 0x2881, 0x6844, 0x6843,  //
      0x0882, 0x4883, 0x0884, 0x0885, 0x0883, 0x4882,  //
      0x0886, 0x4887, 0xFFFF, 0xFFFF, 0x0887, 0x4886,  //
      0x0888, 0x0889, 0xFFFF, 0xFFFF, 0x4889, 0x4888,  //
  };
}

std::vector<uint16_t> MirrorNS(const std::vector<uint16_t>& n) {
  std::vector<uint16_t> s(24, 0xFFFF);
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 6; ++c) {
      const uint16_t w = n[r * 6 + c];
      s[(3 - r) * 6 + c] =
          (w == 0xFFFF) ? 0xFFFF : static_cast<uint16_t>(w ^ 0x8000);
    }
  }
  return s;
}

std::vector<uint16_t> CleanPassageW() {
  return {
      0x2851, 0x088C, 0x088D, 0x0895,  //
      0x284B, 0x088E, 0x088F, 0x0896,  //
      0x2891, 0x0897, 0xFFFF, 0xFFFF,  //
      0xA891, 0x8897, 0xFFFF, 0xFFFF,  //
      0xA84B, 0x888E, 0x888F, 0x8896,  //
      0xA851, 0x888C, 0x888D, 0x8895,  //
  };
}

std::vector<uint16_t> MirrorWE(const std::vector<uint16_t>& w) {
  std::vector<uint16_t> e(24, 0xFFFF);
  for (int r = 0; r < 6; ++r) {
    for (int c = 0; c < 4; ++c) {
      const uint16_t word = w[r * 4 + c];
      e[r * 4 + (3 - c)] =
          (word == 0xFFFF) ? 0xFFFF : static_cast<uint16_t>(word ^ 0x4000);
    }
  }
  return e;
}

std::vector<uint16_t> CleanKeyN() {
  auto k = CleanPassageN();
  k[2 * 6 + 2] = 0x0C9A;
  k[2 * 6 + 3] = 0x4C9A;
  k[3 * 6 + 2] = 0x0C9B;
  k[3 * 6 + 3] = 0x4C9B;
  return k;
}

// Deliberately upright keyhole in S center 2x2 rows (2x6+2..3 and 3x6+2..3 -> S rows 0..1 cols 2..3).
std::vector<uint16_t> CleanKeySWithUprightKeyhole() {
  auto s = MirrorNS(CleanKeyN());
  // Outer surround keeps vflip; center 2x2 keeps upright keyhole motif.
  s[0 * 6 + 2] = 0x0C9A;
  s[0 * 6 + 3] = 0x4C9A;
  s[1 * 6 + 2] = 0x0C9B;
  s[1 * 6 + 3] = 0x4C9B;
  return s;
}

class DungeonDoorStampAuditCommandsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = test::UniqueTempPath("door_stamp_audit_test");
    fs::create_directories(root_ / "Dungeons/Data/kits");
    fs::create_directories(root_ / "Dungeons/Data/mc_kits/test_kit");
    fs::create_directories(root_ / "Dungeons/Data/wall_profiles");
    BuildCleanKitFiles();
  }

  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  void WriteKitManifest(
      const std::string& kit_name = "test_kit",
      const std::string& lookup_name = "Oracle_TestDoor_PatternLookup") {
    Json kit = {
        {"name", kit_name},
        {"profile", "test_profile"},
        {"door_frames",
         {{"json", "Dungeons/Data/mc_kits/test_kit/test_door_frames.json"},
          {"pattern_lookup", lookup_name}}},
    };
    WriteText(root_ / "Dungeons/Data/kits" / (kit_name + ".kit.json"),
              kit.dump(2) + "\n");

    Json wp = {
        {"profiles",
         {{{"id", 1},
           {"name", "test_profile"},
           {"words", "test_profile.words.json"},
           {"kit", kit_name}}}},
        {"groups",
         {{{"name", "g"}, {"profile", "test_profile"}, {"rooms", {"0x001"}}}}},
    };
    WriteText(root_ / "Dungeons/Data/wall_profiles/wall_profiles.json",
              wp.dump(2) + "\n");
    WriteText(root_ / "Dungeons/Data/wall_profiles/test_profile.words.json",
              "{\"classes\":{}}\n");
  }

  Json StampArray(const std::vector<uint16_t>& words, int cols, int rows) {
    Json arr = Json::array();
    for (int r = 0; r < rows; ++r) {
      Json row = Json::array();
      for (int c = 0; c < cols; ++c) {
        row.push_back(absl::StrFormat("$%04X", words[r * cols + c]));
      }
      arr.push_back(std::move(row));
    }
    return arr;
  }

  void WriteFramesAndAsm(
      const std::map<std::string, std::pair<std::vector<uint16_t>, int>>&
          stamps,
      const std::map<uint16_t, std::string>& native_patterns,
      const std::optional<std::map<uint16_t, std::string>>&
          asm_lookup_override = std::nullopt) {
    Json stamps_json = Json::object();
    std::ostringstream asm_ss;
    asm_ss << "pushpc\norg $66AE00\n";
    for (const auto& [name, spec] : stamps) {
      const int cols = spec.second;
      const int rows = static_cast<int>(spec.first.size()) / cols;
      stamps_json[name] = StampArray(spec.first, cols, rows);
      asm_ss << name << ":\n";
      for (int r = 0; r < rows; ++r) {
        asm_ss << FormatWordsRow(spec.first, r * cols, cols) << "\n";
      }
    }
    Json np_json = Json::object();
    for (const auto& [off, target] : native_patterns) {
      np_json[absl::StrFormat("%04X", off)] = target;
    }
    Json doc = {
        {"format_version", 1},   {"material", "test_kit"},
        {"floor_word", "FFFF"},  {"native_patterns", np_json},
        {"stamps", stamps_json},
    };
    WriteText(root_ / "Dungeons/Data/mc_kits/test_kit/test_door_frames.json",
              doc.dump(2) + "\n");

    asm_ss << "TestDoor_PatternLookup:\n";
    const auto& lookup_src =
        asm_lookup_override ? *asm_lookup_override : native_patterns;
    for (const auto& [off, target] : lookup_src) {
      asm_ss << absl::StrFormat("  dw $%04X, %s\n", off, target);
    }
    asm_ss << "  dw $FFFF\npullpc\n";
    WriteText(root_ / "Dungeons/Data/mc_kits/test_kit/test_door_patterns.asm",
              asm_ss.str());
  }

  void BuildCleanKitFiles() {
    WriteKitManifest();
    const auto pass_n = CleanPassageN();
    const auto pass_s = MirrorNS(pass_n);
    const auto pass_w = CleanPassageW();
    const auto pass_e = MirrorWE(pass_w);
    const auto key_n = CleanKeyN();
    const auto key_s = CleanKeySWithUprightKeyhole();
    stamps_ = {
        {"TestArt_Passage_N", {pass_n, 6}}, {"TestArt_Passage_S", {pass_s, 6}},
        {"TestArt_Passage_W", {pass_w, 4}}, {"TestArt_Passage_E", {pass_e, 4}},
        {"TestArt_Key_N", {key_n, 6}},      {"TestArt_Key_S", {key_s, 6}},
    };
    native_patterns_ = {
        {0x2716, "TestArt_Passage_N"}, {0x29F0, "TestArt_Passage_S"},
        {0x2C6A, "TestArt_Passage_W"}, {0x2E6A, "TestArt_Passage_E"},
        {0x278E, "TestArt_Key_N"},     {0x2A50, "TestArt_Key_S"},
    };
    WriteFramesAndAsm(stamps_, native_patterns_);
  }

  Rom BuildSyntheticRomWithMatchingDoors(uint8_t north_door_type = 0x00) {
    std::vector<uint8_t> data(kRomSize, 0x00);

    // Populate room object pointers table -> 0x060000 for room 0x001 (headerless empty + 1 north door).
    WriteLong24(data, zelda3::kRoomObjectPointer,
                PcToSnes(kObjectPointerTablePc));
    WriteLong24(data, kObjectPointerTablePc + 3 * 1, PcToSnes(kObjectDataPc));
    // Floor/layout bytes + Layer 1 ($FF $FF) + Layer 2 ($FF $FF) +
    // Door list marker ($F0 $FF) + Door 0 (pos=0, dir=North, north_door_type) +
    // End of door list ($FF $FF).
    data[kObjectDataPc + 0] = 0x00;
    data[kObjectDataPc + 1] = 0x00;
    data[kObjectDataPc + 2] = 0xFF;
    data[kObjectDataPc + 3] = 0xFF;
    data[kObjectDataPc + 4] = 0xFF;
    data[kObjectDataPc + 5] = 0xFF;
    data[kObjectDataPc + 6] = 0xF0;
    data[kObjectDataPc + 7] = 0xFF;
    data[kObjectDataPc + 8] = 0x00;  // pos=0, dir=North (0)
    data[kObjectDataPc + 9] = north_door_type;
    data[kObjectDataPc + 10] = 0xFF;
    data[kObjectDataPc + 11] = 0xFF;

    // Vanilla door graphics lookup tables -> point to offsets $2716, $29F0, $2C6A, $2E6A, $278E, $2A50.
    WriteWord(data, zelda3::kDoorGfxUp + 0x00, 0x2716);
    WriteWord(data, zelda3::kDoorGfxDown + 0x00, 0x29F0);
    WriteWord(data, zelda3::kDoorGfxLeft + 0x00, 0x2C6A);
    WriteWord(data, zelda3::kDoorGfxRight + 0x00, 0x2E6A);
    WriteWord(data, zelda3::kDoorGfxUp + 0x1C, 0x278E);
    WriteWord(data, zelda3::kDoorGfxDown + 0x1C, 0x2A50);
    // Unused SmallKeyDoor/DoubleSidedShutter etc. can map open replacement back to 0x2716:
    WriteWord(data, zelda3::kDoorGfxUp + 0x18, 0x275E);

    // Helper to stamp our exact priority bits into vanilla ROM Bank $00 0x1B52 + offset (col-major).
    auto write_vanilla = [&](uint16_t off, int ox, int oy, int vw, int vh,
                             const std::vector<uint16_t>& stamp, int sw) {
      const size_t base = zelda3::kRoomObjectTileAddress + off;
      for (int c = 0; c < vw; ++c) {
        for (int r = 0; r < vh; ++r) {
          uint16_t w = stamp[(oy + r) * sw + (ox + c)];
          if (w == 0xFFFF)
            w = 0x09EF;  // priority 0 floor
          WriteWord(data, base + (c * vh + r) * 2, w);
        }
      }
    };
    write_vanilla(0x2716, 1, 0, 4, 3, stamps_.at("TestArt_Passage_N").first, 6);
    write_vanilla(0x29F0, 1, 1, 4, 3, stamps_.at("TestArt_Passage_S").first, 6);
    write_vanilla(0x2C6A, 0, 1, 3, 4, stamps_.at("TestArt_Passage_W").first, 4);
    write_vanilla(0x2E6A, 1, 1, 3, 4, stamps_.at("TestArt_Passage_E").first, 4);
    write_vanilla(0x278E, 1, 0, 4, 3, stamps_.at("TestArt_Key_N").first, 6);
    write_vanilla(0x2A50, 1, 1, 4, 3, stamps_.at("TestArt_Key_S").first, 6);

    Rom rom;
    auto status = rom.LoadFromData(data);
    EXPECT_TRUE(status.ok()) << status;
    return rom;
  }

  fs::path root_;
  std::map<std::string, std::pair<std::vector<uint16_t>, int>> stamps_;
  std::map<uint16_t, std::string> native_patterns_;
};

TEST_F(DungeonDoorStampAuditCommandsTest, CleanKitPassesWithAndWithoutRom) {
  handlers::DungeonDoorStampAuditCommandHandler handler;
  std::string out_no_rom;
  ASSERT_TRUE(handler
                  .Run({"--kit=test_kit", "--code-folder=" + root_.string(),
                        "--strict", "--format=json"},
                       nullptr, &out_no_rom)
                  .ok())
      << out_no_rom;
  const auto j1 = ParseAuditJson(out_no_rom);
  EXPECT_TRUE(j1.at("passed").get<bool>());
  EXPECT_EQ(j1.at("error_count"), 0);
  EXPECT_FALSE(j1.at("rom_checked").get<bool>());
  // CleanKeySWithUprightKeyhole emits informational notes on the center 2x2 only.
  EXPECT_GE(j1.at("info_count").get<int>(), 1);

  Rom rom = BuildSyntheticRomWithMatchingDoors(/*north_door_type=*/0x00);
  std::string out_with_rom;
  ASSERT_TRUE(handler
                  .Run({"--all", "--code-folder=" + root_.string(), "--strict",
                        "--format=json"},
                       &rom, &out_with_rom)
                  .ok())
      << out_with_rom;
  const auto j2 = ParseAuditJson(out_with_rom);
  EXPECT_TRUE(j2.at("passed").get<bool>());
  EXPECT_EQ(j2.at("error_count"), 0);
  EXPECT_TRUE(j2.at("rom_checked").get<bool>());
  EXPECT_EQ(j2.at("total_rooms"), 1);
  EXPECT_EQ(j2.at("total_doors"), 1);
}

TEST_F(DungeonDoorStampAuditCommandsTest,
       CatchesDoubledRailAndUnmirroredEastFromLwHousesRegression) {
  auto broken_w = CleanPassageW();
  // Reproduce f4f516db5: doubled rail column (col 1 copied onto col 2, shifting
  // opening off) and copy un-hflipped onto E.
  for (int r = 0; r < 6; ++r) {
    broken_w[r * 4 + 2] = broken_w[r * 4 + 1];
  }
  stamps_["TestArt_Passage_W"] = {broken_w, 4};
  stamps_["TestArt_Passage_E"] = {broken_w, 4};
  WriteFramesAndAsm(stamps_, native_patterns_);

  handlers::DungeonDoorStampAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--kit=test_kit", "--code-folder=" + root_.string(),
                        "--format=json"},
                       nullptr, &out)
                  .ok());
  const auto j = ParseAuditJson(out);
  EXPECT_FALSE(j.at("passed").get<bool>());
  EXPECT_GE(j.at("error_count").get<int>(), 2);
  bool saw_col_repeat = false, saw_flip = false;
  for (const auto& f : j.at("findings")) {
    if (f.at("severity") != "error")
      continue;
    if (f.at("check") == "column_repeat_or_shift")
      saw_col_repeat = true;
    if (f.at("check") == "flip_symmetry")
      saw_flip = true;
  }
  EXPECT_TRUE(saw_col_repeat);
  EXPECT_TRUE(saw_flip);
}

TEST_F(DungeonDoorStampAuditCommandsTest, KeepTerrainMirrorsWithoutFlipping) {
  auto n = CleanPassageN();
  auto s = MirrorNS(n);
  auto w = CleanPassageW();
  auto e = MirrorWE(w);
  n[0] = s[18] = w[0] = e[3] = 0xFFFE;
  // The outer wing must also agree across passage and locked states.
  auto key_n = CleanKeyN();
  auto key_s = CleanKeySWithUprightKeyhole();
  key_n[0] = key_s[18] = 0xFFFE;
  stamps_["TestArt_Key_N"] = {key_n, 6};
  stamps_["TestArt_Key_S"] = {key_s, 6};
  stamps_["TestArt_Passage_N"] = {n, 6};
  stamps_["TestArt_Passage_S"] = {s, 6};
  stamps_["TestArt_Passage_W"] = {w, 4};
  stamps_["TestArt_Passage_E"] = {e, 4};
  WriteFramesAndAsm(stamps_, native_patterns_);

  handlers::DungeonDoorStampAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--kit=test_kit", "--code-folder=" + root_.string(),
                        "--format=json"},
                       nullptr, &out)
                  .ok());
  EXPECT_TRUE(ParseAuditJson(out).at("passed").get<bool>()) << out;

  // Keeping the existing wall and sampling the floor are different operations.
  s[18] = 0xFFFF;
  stamps_["TestArt_Passage_S"] = {s, 6};
  WriteFramesAndAsm(stamps_, native_patterns_);
  out.clear();
  ASSERT_TRUE(handler
                  .Run({"--kit=test_kit", "--code-folder=" + root_.string(),
                        "--format=json"},
                       nullptr, &out)
                  .ok());
  EXPECT_FALSE(ParseAuditJson(out).at("passed").get<bool>());
}

TEST_F(DungeonDoorStampAuditCommandsTest, CatchesInvertedSouthFrameTile) {
  auto broken_s = MirrorNS(CleanPassageN());
  // Break outer frame symmetry: strip vflip bit on bottom-left corner (row 3, col 0).
  broken_s[3 * 6 + 0] ^= 0x8000;
  stamps_["TestArt_Passage_S"] = {broken_s, 6};
  WriteFramesAndAsm(stamps_, native_patterns_);

  handlers::DungeonDoorStampAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--kit=test_kit", "--code-folder=" + root_.string(),
                        "--format=json"},
                       nullptr, &out)
                  .ok());
  const auto j = ParseAuditJson(out);
  EXPECT_FALSE(j.at("passed").get<bool>());
  bool saw_flip_err = false;
  for (const auto& f : j.at("findings")) {
    if (f.at("severity") == "error" && f.at("check") == "flip_symmetry" &&
        f.at("stamp") == "TestArt_Passage_S") {
      saw_flip_err = true;
    }
  }
  EXPECT_TRUE(saw_flip_err);
}

TEST_F(DungeonDoorStampAuditCommandsTest,
       CatchesWrongPriorityOnCrackedOrPassageBodyTile) {
  // Cracked door stamp where body tile (row 1, col 1) sets priority=1 while
  // vanilla Bank $00 expects priority=0.
  auto cracked_n = CleanPassageN();
  cracked_n[1 * 6 + 1] |= 0x2000;
  cracked_n[2 * 6 + 2] = 0x28A1;
  cracked_n[2 * 6 + 3] = 0x68A1;
  cracked_n[3 * 6 + 2] = 0x28A3;
  cracked_n[3 * 6 + 3] = 0x68A3;
  stamps_["TestArt_Cracked_N"] = {cracked_n, 6};
  native_patterns_[0x27EE] = "TestArt_Cracked_N";
  WriteFramesAndAsm(stamps_, native_patterns_);

  Rom rom = BuildSyntheticRomWithMatchingDoors();
  // Write low-priority vanilla tiles at 0x1B52 + 0x27EE (4x3).
  auto& bytes = rom.mutable_vector();
  const size_t base = zelda3::kRoomObjectTileAddress + 0x27EE;
  for (int i = 0; i < 12; ++i) {
    WriteWord(bytes, base + i * 2, 0x0890);
  }

  handlers::DungeonDoorStampAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--kit=test_kit", "--code-folder=" + root_.string(),
                        "--format=json"},
                       &rom, &out)
                  .ok());
  const auto j = ParseAuditJson(out);
  EXPECT_FALSE(j.at("passed").get<bool>());
  bool saw_prio = false;
  for (const auto& f : j.at("findings")) {
    if (f.at("severity") == "error" && f.at("check") == "priority_parity" &&
        f.at("stamp") == "TestArt_Cracked_N") {
      saw_prio = true;
    }
  }
  EXPECT_TRUE(saw_prio);
}

TEST_F(DungeonDoorStampAuditCommandsTest,
       CatchesRoomDoorOffsetMissingFromPatternLookup) {
  // Room 0x001 uses a DoubleSidedShutter (0x18), whose offset $275E is NOT in
  // native_patterns / TestDoor_PatternLookup.
  Rom rom = BuildSyntheticRomWithMatchingDoors(/*north_door_type=*/0x18);

  handlers::DungeonDoorStampAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--kit=test_kit", "--code-folder=" + root_.string(),
                        "--format=json"},
                       &rom, &out)
                  .ok());
  const auto j = ParseAuditJson(out);
  EXPECT_FALSE(j.at("passed").get<bool>());
  bool saw_miss = false;
  for (const auto& f : j.at("findings")) {
    if (f.at("severity") == "error" && f.at("check") == "pattern_lookup_miss" &&
        f.at("room_id") == 1 && f.at("native_offset") == "0x275E") {
      saw_miss = true;
    }
  }
  EXPECT_TRUE(saw_miss);
}

TEST_F(DungeonDoorStampAuditCommandsTest, CatchesJsonVsAsmDrift) {
  auto drifted = native_patterns_;
  drifted.erase(0x2A50);
  WriteFramesAndAsm(stamps_, native_patterns_, drifted);

  handlers::DungeonDoorStampAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--kit=test_kit", "--code-folder=" + root_.string(),
                        "--format=json"},
                       nullptr, &out)
                  .ok());
  const auto j = ParseAuditJson(out);
  EXPECT_FALSE(j.at("passed").get<bool>());
  bool saw_sync = false;
  for (const auto& f : j.at("findings")) {
    if (f.at("severity") == "error" && f.at("check") == "asm_sync") {
      saw_sync = true;
    }
  }
  EXPECT_TRUE(saw_sync);
}

TEST_F(DungeonDoorStampAuditCommandsTest,
       AllowsSymmetricPassageBevelCornersAndNeutralEdgeThreshold) {
  // Real Oracle pattern (D3Castle/D1Grotto): Passage_N/S keep symmetric $FFFF
  // outer corners, and W/E outer center threshold keeps un-hflipped neutral fill.
  auto n = CleanPassageN();
  n[0 * 6 + 0] = 0xFFFF;
  n[0 * 6 + 5] = 0xFFFF;
  auto w = CleanPassageW();
  w[0 * 4 + 0] = 0xFFFF;
  w[5 * 4 + 0] = 0xFFFF;
  w[2 * 4 + 0] = 0x0892;
  w[3 * 4 + 0] = 0x0892;
  auto e = MirrorWE(w);
  e[2 * 4 + 3] = 0x0892;
  e[3 * 4 + 3] = 0x0892;

  auto key_n = CleanKeyN();
  key_n[0 * 6 + 0] = 0xFFFF;
  key_n[0 * 6 + 5] = 0xFFFF;
  auto key_s = CleanKeySWithUprightKeyhole();
  key_s[3 * 6 + 0] = 0xFFFF;
  key_s[3 * 6 + 5] = 0xFFFF;

  stamps_["TestArt_Passage_N"] = {n, 6};
  stamps_["TestArt_Passage_S"] = {MirrorNS(n), 6};
  stamps_["TestArt_Passage_W"] = {w, 4};
  stamps_["TestArt_Passage_E"] = {e, 4};
  stamps_["TestArt_Key_N"] = {key_n, 6};
  stamps_["TestArt_Key_S"] = {key_s, 6};
  WriteFramesAndAsm(stamps_, native_patterns_);

  handlers::DungeonDoorStampAuditCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--kit=test_kit", "--code-folder=" + root_.string(),
                        "--strict", "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  const auto j = ParseAuditJson(out);
  EXPECT_TRUE(j.at("passed").get<bool>());
  EXPECT_EQ(j.at("error_count"), 0);
}

TEST(DungeonDoorStampAuditRegistryTest, RegistryExportsCommandAndSchema) {
  auto& registry = CommandRegistry::Instance();
  ASSERT_TRUE(registry.HasCommand("dungeon-door-stamp-audit"));
  const auto* metadata = registry.GetMetadata("dungeon-door-stamp-audit");
  ASSERT_NE(metadata, nullptr);
  EXPECT_NE(metadata->usage.find("--kit"), std::string::npos);
  EXPECT_NE(metadata->usage.find("--all"), std::string::npos);
  EXPECT_NE(registry.ExportFunctionSchemas().find("dungeon-door-stamp-audit"),
            std::string::npos);
}

}  // namespace
}  // namespace yaze::cli
