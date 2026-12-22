#include "zelda3/dungeon/project_wall_kit_resolver.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>
#include "nlohmann/json.hpp"

#include "app/gfx/util/compression.h"
#include "core/source_artifact_publisher.h"
#include "hacks/oracle/room_preview_rules.h"
#include "rom/rom.h"
#include "zelda3/dungeon/door_frame_document.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/game_data.h"
#include "zelda3/palette_constants.h"

namespace yaze::zelda3 {
namespace {

class TempCodeFolder {
 public:
  TempCodeFolder()
      : root_(std::filesystem::temp_directory_path() /
              ("yaze-proj-wallkit-" +
               std::to_string(std::chrono::steady_clock::now()
                                  .time_since_epoch()
                                  .count()))) {
    std::filesystem::create_directories(root_ / "Dungeons" / "Data" /
                                        "wall_profiles");
    std::filesystem::create_directories(root_ / "Dungeons" / "Data" / "kits");
    std::filesystem::create_directories(root_ / "Data" / "graphics" / "marble");
  }
  ~TempCodeFolder() {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  const std::filesystem::path& path() const { return root_; }

  void WriteFile(const std::filesystem::path& rel, const std::string& content) {
    const auto full = root_ / rel;
    std::filesystem::create_directories(full.parent_path());
    std::ofstream out(full, std::ios::binary);
    out << content;
    ASSERT_TRUE(out.good());
  }

 private:
  std::filesystem::path root_;
};

std::string MakeUniformTextGrid(char ch) {
  std::string out;
  for (int row = 0; row < 32; ++row) {
    out.append(128, ch);
    out.push_back('\n');
  }
  return out;
}

// The two routines the $AC preview reproduces, with an unrelated branch before
// each and a routine after them.
constexpr std::string_view kSelectorSource = R"(
WallSel_Sub1:
  JSR.w WallSel_Common
  RTL

WallSel_Common:
{
  LDA.b $A0
  CMP.w #!WallSel_RoomCount : BCC .in_range
  JMP .fallback_pop
.in_range
  ; Eon Abyss volcanic room
  CMP.w #$00AC : BNE .not_abyss_ac
  LDA.l $7EF3CA : AND.w #$00FF : CMP.w #$0040 : BNE .not_abyss_ac
  LDA.w #$0004
  BRA .have_profile
.not_abyss_ac
  LDA.b $A0
  CMP.w #$0000 : BEQ .check_abyss_sanctuary
  CMP.w #$0010 : BNE .not_abyss_sanctuary
.check_abyss_sanctuary
  LDA.l $7EF3CA : AND.w #$00FF : CMP.w #$0040 : BEQ .fallback_pop
.not_abyss_sanctuary
  RTS
}

WallSel_HeaderGfx:
{
  REP #$20
  LDA.b $A0
  CMP.w #$00AC : BNE .check_profile
  SEP #$20
  LDA.b #$00 : STA.l $7FF397
  LDA.l $7EF37A : AND.b #$04 : BNE .check_profile16
  LDA.l $7EF159 : BIT.b #$02 : BEQ .check_ac_world
  LDA.b #$40 : STA.l $7EF3CA
.check_ac_world
  LDA.l $7EF3CA : CMP.b #$40 : BNE .check_profile16
  LDA.b #$0D : STA.l $7E0AA1 : STA.l $7E0AA2
  LDA.b #$18 : STA.l $7E0AB6
  BRA .done
.check_profile16
  REP #$20
.done
  RTL
}

WallSel_Other:
  RTL
)";

std::string Replaced(std::string text, std::string_view from,
                     std::string_view to) {
  const size_t at = text.find(from);
  EXPECT_NE(at, std::string::npos) << from;
  if (at != std::string::npos)
    text.replace(at, from.size(), to);
  return text;
}

TEST(ProjectWallKitResolverTest, ReturnsNulloptWhenManifestAbsent) {
  TempCodeFolder folder;
  auto res = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  ASSERT_TRUE(res.ok()) << res.status();
  EXPECT_FALSE(res->has_value());
}

TEST(ProjectWallKitResolverTest, AbyssGroupPrecedesOrdinaryInEitherOrder) {
  TempCodeFolder folder;
  folder.WriteFile("Dungeons/Data/wall_profiles/wall_profiles.json", R"({
    "profiles": [
      {"id": 1, "name": "ordinary", "words": "normal.json", "kit": "light"},
      {"id": 4, "name": "alternate", "words": "other.json"}
    ],
    "groups": [
      {"profile": "ordinary", "rooms": ["107"]},
      {"profile": "alternate", "world": "abyss", "rooms": ["102","107","122"]},
      {"profile": "ordinary", "rooms": ["102","0AC"]}
    ]
  })");
  const auto normal = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  const auto abyss =
      ProjectWallKitResolver::LoadFromCodeFolder(folder.path(), true);
  ASSERT_TRUE(normal.ok() && normal->has_value());
  ASSERT_TRUE(abyss.ok() && abyss->has_value());
  for (int room : {0x102, 0x107}) {
    EXPECT_EQ((*normal)->ProfileNameForRoom(room), "ordinary");
    EXPECT_EQ((*normal)->KitNameForRoom(room), "light");
    EXPECT_EQ((*abyss)->ProfileNameForRoom(room), "alternate");
    EXPECT_TRUE((*abyss)->KitNameForRoom(room).empty());
  }
  EXPECT_FALSE((*normal)->HasRoom(0x122));
  EXPECT_TRUE((*abyss)->HasRoom(0x122));
  // An unrelated project with profile four has no special $AC dispatch.
  EXPECT_EQ((*abyss)->ProfileNameForRoom(0xAC), "ordinary");
}

TEST(ProjectWallKitResolverTest,
     RejectsCraftedSelectorWithSubstringsButWrongHash) {
  TempCodeFolder folder;
  folder.WriteFile("Dungeons/Data/wall_profiles/wall_profiles.json", R"({
    "profiles": [
      {"id": 1, "name": "ordinary", "words": "normal.json", "kit": "light"},
      {"id": 4, "name": "alternate", "words": "other.json"}
    ],
    "groups": [
      {"profile": "ordinary", "rooms": ["0AC"]}
    ]
  })");
  folder.WriteFile("Dungeons/wall_profile_selector.asm", R"(
; Mentions all six row-485 selector strings without an $AC dispatch branch:
; CMP.w #$00AC
; LDA.w #$0004
; CMP.w #$0000
; CMP.w #$0010
; LDA.b #$0D : STA.l $7E0AA1 : STA.l $7E0AA2
; LDA.b #$18 : STA.l $7E0AB6
WallSel_NotOracle:
  RTL
)");
  EXPECT_FALSE(room_preview_rules::MatchesProjectWallSelector(folder.path()));
  EXPECT_FALSE(room_preview_rules::AbyssHeader(0xAC, std::vector<uint8_t>{},
                                               std::nullopt, folder.path())
                   .has_value());
  const auto abyss =
      ProjectWallKitResolver::LoadFromCodeFolder(folder.path(), true);
  ASSERT_TRUE(abyss.ok() && abyss->has_value());
  EXPECT_EQ((*abyss)->ProfileNameForRoom(0xAC), "ordinary");
}

// Editing another part of the selector must not switch the $AC preview off;
// editing the branch it reproduces must.
TEST(ProjectWallKitResolverTest, AbyssSelectorFollowsItsBranchesNotTheFile) {
  TempCodeFolder folder;
  folder.WriteFile("Dungeons/Data/wall_profiles/wall_profiles.json", R"({
    "profiles": [
      {"id": 1, "name": "ordinary", "words": "normal.json", "kit": "light"},
      {"id": 4, "name": "alternate", "words": "other.json"}
    ],
    "groups": [{"profile": "ordinary", "rooms": ["0AC", "010"]}]
  })");
  const std::string source(kSelectorSource);
  auto accepts = [&](const std::string& text) {
    folder.WriteFile("Dungeons/wall_profile_selector.asm", text);
    const bool matched =
        room_preview_rules::MatchesProjectWallSelector(folder.path());
    const auto header = room_preview_rules::AbyssHeader(
        0xAC, std::vector<uint8_t>{}, std::nullopt, folder.path());
    EXPECT_EQ(header.has_value(), matched);
    const auto abyss =
        ProjectWallKitResolver::LoadFromCodeFolder(folder.path(), true);
    EXPECT_TRUE(abyss.ok() && abyss->has_value());
    if (abyss.ok() && abyss->has_value()) {
      EXPECT_EQ((*abyss)->ProfileNameForRoom(0xAC),
                matched ? "alternate" : "ordinary");
      EXPECT_EQ((*abyss)->HasRoom(0x10), !matched);
    }
    return matched;
  };

  EXPECT_TRUE(accepts(source));
  EXPECT_TRUE(accepts(source + "\n; a later note\nWallSel_New:\n  RTL\n"));
  EXPECT_TRUE(accepts(Replaced(source, "WallSel_Other:\n  RTL",
                               "WallSel_Other:\n  LDA.b $1B\n  RTL")));
  EXPECT_TRUE(accepts(Replaced(source, "  LDA.w #$0004\n",
                               "\n    LDA.w  #$0004   ; volcanic\n")));
  std::string crlf;
  for (const char c : source)
    crlf += c == '\n' ? std::string("\r\n") : std::string(1, c);
  EXPECT_TRUE(accepts(crlf));

  // Controls: the same branches, changed, disabled or in another routine.
  EXPECT_FALSE(accepts(Replaced(source, "LDA.w #$0004", "LDA.w #$0005")));
  EXPECT_FALSE(accepts(Replaced(source, "LDA.w #$0004", "; LDA.w #$0004")));
  EXPECT_FALSE(accepts(Replaced(source, "  BRA .have_profile\n",
                                "  INC A\n  BRA .have_profile\n")));
  EXPECT_FALSE(accepts(Replaced(source, "CMP.w #$0010", "CMP.w #$0011")));
  EXPECT_FALSE(accepts(Replaced(source, "LDA.b #$18", "LDA.b #$19")));
  EXPECT_FALSE(
      accepts(Replaced(source, "WallSel_Common:\n{", "WallSel_Unused:\n{")));
  EXPECT_FALSE(
      accepts(Replaced(source, "WallSel_HeaderGfx:\n{", "WallSel_Unused:\n{")));
}

// The same rule for a compiled cartridge: the routine may move and grow, but
// the instructions of the branch have to be the ones the preview reproduces.
TEST(ProjectWallKitResolverTest, CompiledAbyssSelectorIsFoundThroughItsHooks) {
  DungeonWallKitMetadata meta;
  meta.room_count = 0x150;
  meta.profile_count = 8;
  // clang-format off
  const std::vector<uint8_t> dispatch = {
      0xA5, 0xA0, 0xC9, 0x50, 0x01, 0x90, 0x03, 0x4C, 0x34, 0xF2,
      0xC9, 0xAC, 0x00, 0xD0, 0x11, 0xAF, 0xCA, 0xF3, 0x7E, 0x29, 0xFF, 0x00,
      0xC9, 0x40, 0x00, 0xD0, 0x05, 0xA9, 0x04, 0x00, 0x80, 0x6D,
      0xA5, 0xA0, 0xC9, 0x00, 0x00, 0xF0, 0x05, 0xC9, 0x10, 0x00, 0xD0, 0x0E,
      0xAF, 0xCA, 0xF3, 0x7E, 0x29, 0xFF, 0x00, 0xC9, 0x40, 0x00, 0xF0, 0x71,
      0xA5, 0xA0, 0xAF, 0xCA, 0xF3, 0x7E, 0x29, 0xFF, 0x00,
      0xC9, 0x40, 0x00, 0xD0, 0x22, 0xA2, 0x00, 0x00,
      0xBF, 0x00, 0xA0, 0x04, 0xC9, 0xFF, 0xFF, 0xF0, 0x11,
      0xC5, 0xA0, 0xF0, 0x05, 0xE8, 0xE8, 0xE8, 0x80, 0xEF,
      0xBF, 0x02, 0xA0, 0x04, 0x29, 0xFF, 0x00};
  const std::vector<uint8_t> header = {
      0xC9, 0xAC, 0x00, 0xD0, 0x3C, 0xE2, 0x20, 0xA9, 0x00, 0x8F, 0x97, 0xF3,
      0x7F, 0xAF, 0x7A, 0xF3, 0x7E, 0x29, 0x04, 0xD0, 0x28, 0xAF, 0x59, 0xF1,
      0x7E, 0x89, 0x02, 0xF0, 0x06, 0xA9, 0x40, 0x8F, 0xCA, 0xF3, 0x7E, 0xAF,
      0xCA, 0xF3, 0x7E, 0xC9, 0x40, 0xD0, 0x12, 0xA9, 0x0D, 0x8F, 0xA1, 0x0A,
      0x7E, 0x8F, 0xA2, 0x0A, 0x7E, 0xA9, 0x18, 0x8F, 0xB6, 0x0A, 0x7E, 0x80,
      0x20};
  // clang-format on
  // Bank $04 maps $8000 to PC $20000.
  auto build = [&](size_t code, size_t header_code) {
    std::vector<uint8_t> rom(0x28000, 0xEA);
    auto put = [&](size_t pc, const std::vector<uint8_t>& bytes) {
      std::copy(bytes.begin(), bytes.end(), rom.begin() + pc);
    };
    put(0x8979, {0x22, 0x00, 0x90, 0x04});
    put(0x89AE, {0x22, 0x20, 0x90, 0x04});
    put(0xB641, {0x22, 0x00, 0x94, 0x04});
    put(code, dispatch);
    put(header_code, header);
    put(0x22000, {0x14, 0x01, 0x04, 0x32, 0x01, 0x03, 0xFF, 0xFF});
    return rom;
  };
  auto profile = [&](const std::vector<uint8_t>& rom, int room) {
    return room_preview_rules::CompiledAbyssProfile(rom, meta, room);
  };

  for (const size_t shift : {0x40, 0x5B}) {
    const auto rom = build(0x21000 + shift, 0x21400 + shift - 0x30);
    EXPECT_EQ(profile(rom, 0xAC), std::optional<uint8_t>(4));
    EXPECT_EQ(profile(rom, 0x114), std::optional<uint8_t>(4));
    EXPECT_EQ(profile(rom, 0x132), std::optional<uint8_t>(3));
    EXPECT_EQ(profile(rom, 0x10), std::optional<uint8_t>(0));
    EXPECT_EQ(profile(rom, 0x05), std::nullopt);
    EXPECT_TRUE(room_preview_rules::MatchesAbyssHeader(rom));
    EXPECT_TRUE(
        room_preview_rules::AbyssHeader(0xAC, rom, meta, "").has_value());
  }

  // Controls: one changed instruction, a missing hook, a bad table.
  const auto good = build(0x21040, 0x21410);
  auto changed = [&](size_t pc, uint8_t value) {
    auto rom = good;
    rom[pc] = value;
    return rom;
  };
  EXPECT_EQ(profile(changed(0x21040 + 28, 5), 0xAC), std::nullopt);
  EXPECT_EQ(profile(changed(0x21040 + 92, 3), 0xAC), std::nullopt);
  EXPECT_EQ(profile(changed(0x8979, 0x20), 0xAC), std::nullopt);
  EXPECT_EQ(profile(changed(0x89AE, 0x20), 0xAC), std::nullopt);
  EXPECT_EQ(profile(changed(0x22002, 9), 0x132), std::nullopt);
  EXPECT_FALSE(
      room_preview_rules::MatchesAbyssHeader(changed(0x21410 + 44, 0x0E)));
  auto other_count = meta;
  other_count.room_count = 0x140;
  EXPECT_EQ(room_preview_rules::CompiledAbyssProfile(good, other_count, 0xAC),
            std::nullopt);
  EXPECT_EQ(profile({}, 0xAC), std::nullopt);
}

// The project's shared BG sheets replace a sheet's own data. They are not a
// request by the profile, so a room style may still draw over them.
TEST(ProjectWallKitResolverTest, MarksSharedBaseSheetsApartFromProfileSheets) {
  TempCodeFolder folder;
  folder.WriteFile("Dungeons/Data/wall_profiles/wall_profiles.json", R"({
    "profiles": [{"id": 4, "name": "plain", "words": "words.json"}],
    "groups": [{"profile": "plain", "rooms": ["005"]}]
  })");
  folder.WriteFile("Dungeons/Data/wall_profiles/words.json",
                   R"({"profile": "plain", "classes": {"001": [
    "$1450", "$1451", "$1452", "$1453", "$1454", "$1455", "$1456", "$1457"]}})");
  folder.WriteFile("Data/graphics/dungeon_bg_sheets.json",
                   R"({"sheets": [{"global_sheet": "0x0E"}]})");
  const std::vector<uint8_t> raw(0x600, 0x33);
  int packed_size = 0;
  const auto packed = gfx::HyruleMagicCompress(
      raw.data(), static_cast<int>(raw.size()), &packed_size, 0);
  ASSERT_GT(packed_size, 0);
  folder.WriteFile("Core/Generated/dungeon_bg_sheets/sheets/bg0E.bin",
                   std::string(packed.begin(), packed.begin() + packed_size));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  const auto resolver =
      ProjectWallKitResolver::LoadFromCodeFolder(folder.path(), true);
  ASSERT_TRUE(resolver.ok() && resolver->has_value()) << resolver.status();
  const auto profile = (*resolver)->ResolveForRoom(0x05, rom);
  ASSERT_TRUE(profile.ok() && profile->has_value()) << profile.status();
  EXPECT_TRUE((*profile)->sheet_overrides.contains(0x0E));
  EXPECT_TRUE((*profile)->shared_base_sheets.contains(0x0E));
}

TEST(ProjectWallKitResolverTest,
     WallSelectorAndSpillwayAcceptCurrentAndLegacyPins) {
  constexpr std::string_view kExpectedCurrent =
      "465eaee75ec6daf8261ac9418c8a7c22ffbe3980d655e4b39e7ed4b87fad828c";
  constexpr std::string_view kUnknownSelector =
      "2f653b373a99e076a3be98319928a1ad3784893a6a2c523584ad9c3ce0d88c84";

  EXPECT_EQ(room_preview_rules::kWallSelectorCurrent, kExpectedCurrent);
  EXPECT_TRUE(room_preview_rules::MatchesWallSelectorHash(
      room_preview_rules::kWallSelectorCurrent));
  EXPECT_TRUE(room_preview_rules::MatchesWallSelectorHash(
      room_preview_rules::kWallSelector));

  // The new wrapper calls a routine only defined in the new selector.
  EXPECT_TRUE(room_preview_rules::MatchesProjectSelectorHashes(
      "d4_zora_dark", "zora_dark_v10", room_preview_rules::kSpillwayKit,
      kExpectedCurrent, room_preview_rules::kSpillwayWrapperForceBlank));
  for (const std::string_view selector :
       {room_preview_rules::kWallSelectorPowerStair,
        room_preview_rules::kWallSelector}) {
    EXPECT_FALSE(room_preview_rules::MatchesProjectSelectorHashes(
        "d4_zora_dark", "zora_dark_v10", room_preview_rules::kSpillwayKit,
        selector, room_preview_rules::kSpillwayWrapperForceBlank));
    for (const std::string_view wrapper :
         {room_preview_rules::kSpillwayWrapper,
          room_preview_rules::kSpillwayWrapperAlternate}) {
      EXPECT_TRUE(room_preview_rules::MatchesProjectSelectorHashes(
          "d4_zora_dark", "zora_dark_v10", room_preview_rules::kSpillwayKit,
          selector, wrapper));
      EXPECT_FALSE(room_preview_rules::MatchesProjectSelectorHashes(
          "d4_zora_dark", "zora_dark_v10", room_preview_rules::kSpillwayKit,
          kExpectedCurrent, wrapper));
    }
  }

  // Control: unknown or mismatched pins are still refused.
  EXPECT_FALSE(room_preview_rules::MatchesWallSelectorHash(kUnknownSelector));
  EXPECT_FALSE(room_preview_rules::MatchesWallSelectorHash(""));
  for (const std::string_view wrapper :
       {room_preview_rules::kSpillwayWrapper,
        room_preview_rules::kSpillwayWrapperAlternate}) {
    EXPECT_FALSE(room_preview_rules::MatchesProjectSelectorHashes(
        "d4_zora_dark", "zora_dark_v10", room_preview_rules::kSpillwayKit,
        kUnknownSelector, wrapper));
    EXPECT_FALSE(room_preview_rules::MatchesProjectSelectorHashes(
        "d4_zora_dark", "zora_dark_v10", room_preview_rules::kSpillwayKit, "",
        wrapper));
  }
  EXPECT_FALSE(room_preview_rules::MatchesProjectSelectorHashes(
      "d4_zora_dark", "zora_dark_v10", kUnknownSelector,
      room_preview_rules::kWallSelectorCurrent,
      room_preview_rules::kSpillwayWrapperForceBlank));
  EXPECT_FALSE(room_preview_rules::MatchesProjectSelectorHashes(
      "d4_zora_dark", "zora_dark_v10", room_preview_rules::kSpillwayKit,
      room_preview_rules::kWallSelectorCurrent, kUnknownSelector));
  EXPECT_FALSE(room_preview_rules::MatchesProjectSelectorHashes(
      "other_profile", "zora_dark_v10", room_preview_rules::kSpillwayKit,
      room_preview_rules::kWallSelectorCurrent,
      room_preview_rules::kSpillwayWrapperForceBlank));
  EXPECT_FALSE(room_preview_rules::MatchesProjectSelectorHashes(
      "d4_zora_dark", "other_kit", room_preview_rules::kSpillwayKit,
      room_preview_rules::kWallSelectorCurrent,
      room_preview_rules::kSpillwayWrapperForceBlank));

  TempCodeFolder folder;
  folder.WriteFile("Dungeons/Data/kits/zora_dark_v10.kit.json",
                   R"({"kit":"zora_dark_v10"})");
  folder.WriteFile("Dungeons/wall_profile_selector.asm",
                   "; unknown selector\n");
  folder.WriteFile("Dungeons/abyss_gbc_interiors.asm", "; unknown wrapper\n");
  EXPECT_FALSE(room_preview_rules::MatchesProjectWallSelector(folder.path()));
  EXPECT_FALSE(room_preview_rules::MatchesProjectSelector(
      "d4_zora_dark", "zora_dark_v10",
      folder.path() / "Dungeons" / "Data" / "kits" / "zora_dark_v10.kit.json",
      folder.path()));
}

// Exercise an actual Oracle source tree when YAZE_ORACLE_ROOT is set:
//   YAZE_ORACLE_ROOT=~/src/hobby/oracle-of-secrets
TEST(ProjectWallKitResolverTest, OracleSourceTreeMatchesAbyssVolcanicRoom) {
  const char* oracle_env = std::getenv("YAZE_ORACLE_ROOT");
  if (!oracle_env || *oracle_env == '\0') {
    GTEST_SKIP() << "Set YAZE_ORACLE_ROOT to run against an Oracle source tree";
  }
  const std::filesystem::path oracle_root(oracle_env);
  EXPECT_TRUE(room_preview_rules::MatchesProjectWallSelector(oracle_root));
  const auto header = room_preview_rules::AbyssHeader(
      0xAC, std::vector<uint8_t>{}, std::nullopt, oracle_root);
  ASSERT_TRUE(header.has_value());
  EXPECT_EQ(header->main_blockset, 0x0D);
  EXPECT_EQ(header->secondary_blockset, 0x0D);
  EXPECT_EQ(header->palette, 0x18);

  const auto abyss =
      ProjectWallKitResolver::LoadFromCodeFolder(oracle_root, true);
  ASSERT_TRUE(abyss.ok() && abyss->has_value()) << abyss.status();
  EXPECT_EQ((*abyss)->ProfileNameForRoom(0xAC), "abyss_gbc_ee_p5");

  // Control: the real selector with another profile in the $AC branch.
  std::ifstream in(oracle_root / "Dungeons" / "wall_profile_selector.asm",
                   std::ios::binary);
  const std::string source((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
  TempCodeFolder mutated;
  mutated.WriteFile("Dungeons/wall_profile_selector.asm",
                    Replaced(source, "LDA.w #$0004", "LDA.w #$0005"));
  EXPECT_FALSE(room_preview_rules::MatchesProjectWallSelector(mutated.path()));
}

TEST(ProjectWallKitResolverTest, OracleSourceTreeMatchesSpillway) {
  const char* oracle_env = std::getenv("YAZE_ORACLE_ROOT");
  if (!oracle_env || *oracle_env == '\0') {
    GTEST_SKIP() << "Set YAZE_ORACLE_ROOT to run against an Oracle source tree";
  }
  const std::filesystem::path oracle_root(oracle_env);
  const auto selector_path =
      oracle_root / "Dungeons" / "wall_profile_selector.asm";
  const auto kit_path =
      oracle_root / "Dungeons" / "Data" / "kits" / "zora_dark_v10.kit.json";
  const auto wrapper_path =
      oracle_root / "Dungeons" / "abyss_gbc_interiors.asm";
  EXPECT_TRUE(room_preview_rules::MatchesProjectSelector(
      "d4_zora_dark", "zora_dark_v10", kit_path, oracle_root));
  const auto light_world =
      ProjectWallKitResolver::LoadFromCodeFolder(oracle_root, false);
  ASSERT_TRUE(light_world.ok() && light_world->has_value())
      << light_world.status();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  const auto spillway = (*light_world)->ResolveForRoom(0x37, rom);
  ASSERT_TRUE(spillway.ok() && spillway->has_value()) << spillway.status();
  ASSERT_TRUE((*spillway)->primary_world_override.has_value());
  EXPECT_EQ((*spillway)->primary_world_override->room_id, 0x37);
  EXPECT_TRUE((*spillway)->primary_world_override->sheets.contains(0x22));

  // Allow comments, refuse a stale binding or a changed palette operation.
  TempCodeFolder mutated;
  std::error_code ec;
  const auto copied_kit =
      mutated.path() / "Dungeons" / "Data" / "kits" / "zora_dark_v10.kit.json";
  ASSERT_TRUE(std::filesystem::copy_file(kit_path, copied_kit, ec))
      << ec.message();
  ASSERT_TRUE(std::filesystem::copy_file(
      wrapper_path, mutated.path() / "Dungeons" / "abyss_gbc_interiors.asm",
      ec))
      << ec.message();
  {
    std::ifstream in(selector_path, std::ios::binary);
    ASSERT_TRUE(in.good());
    std::ofstream out(mutated.path() / "Dungeons" / "wall_profile_selector.asm",
                      std::ios::binary);
    out << in.rdbuf() << "\n; unknown pin control\n";
    ASSERT_TRUE(out.good());
  }
  EXPECT_TRUE(room_preview_rules::MatchesProjectSelector(
      "d4_zora_dark", "zora_dark_v10", copied_kit, mutated.path()));

  std::ifstream input(kit_path);
  auto spec = nlohmann::json::parse(input);
  ASSERT_TRUE(spec["room_sheets"].is_array() && !spec["room_sheets"].empty());
  spec["room_sheets"][0]["source"] = "wrong.txt";
  std::ofstream(copied_kit) << spec.dump();
  EXPECT_FALSE(room_preview_rules::MatchesProjectSelector(
      "d4_zora_dark", "zora_dark_v10", copied_kit, mutated.path()));
  ASSERT_TRUE(std::filesystem::copy_file(
      kit_path, copied_kit, std::filesystem::copy_options::overwrite_existing,
      ec));
  std::ifstream selector(selector_path);
  std::string code((std::istreambuf_iterator<char>(selector)), {});
  auto pos = code.find("LDA.w #$1CEE");
  ASSERT_NE(pos, std::string::npos);
  code.replace(pos, 12, "LDA.w #$1CEF");
  mutated.WriteFile("Dungeons/wall_profile_selector.asm", code);
  EXPECT_FALSE(room_preview_rules::MatchesProjectSelector(
      "d4_zora_dark", "zora_dark_v10", copied_kit, mutated.path()));
}

TEST(ProjectWallKitResolverTest, SpillwayFollowsTheActiveCompiledHooks) {
  const char* fixture = std::getenv("YAZE_TEST_SPILLWAY_ROM");
  if (!fixture || !*fixture)
    GTEST_SKIP() << "Set YAZE_TEST_SPILLWAY_ROM to a compiled Oracle cartridge";
  std::ifstream input(fixture, std::ios::binary);
  ASSERT_TRUE(input.good());
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
  const auto stream = room_preview_rules::CompiledSpillwaySheet(bytes);
  ASSERT_TRUE(stream.has_value());
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  const auto meta = LoadWallKitMetadata(rom);
  ASSERT_TRUE(meta.ok() && meta->has_value()) << meta.status();
  const auto room = (**meta).ResolveRoom(rom, 0x37);
  ASSERT_TRUE(room.ok() && room->has_value()) << room.status();
  ASSERT_TRUE((*room)->primary_world_override.has_value());
  EXPECT_TRUE((*room)->primary_world_override->sheets.contains(0x22));
  // A stale, unreferenced copy must never substitute for any damaged hook.
  for (const auto pc : {0x8979, 0xDEE74, 0x678F}) {
    bytes[pc] ^= 1;
    EXPECT_FALSE(room_preview_rules::MatchesCompiledSelector(bytes));
    bytes[pc] ^= 1;
  }
  size_t sub, carpet;
  const auto target = room_preview_rules::detail::ReadLe24(bytes, 0x897a);
  ASSERT_TRUE(
      room_preview_rules::detail::TryLoRomSpan(bytes, target, 11, &sub));
  ASSERT_TRUE(room_preview_rules::detail::TryLoRomSpan(
      bytes,
      (target & 0xff0000) |
          room_preview_rules::detail::ReadLe16(bytes, sub + 9),
      58, &carpet));
  bytes[carpet + 33] ^= 1;
  EXPECT_FALSE(room_preview_rules::MatchesCompiledSelector(bytes));
  bytes[carpet + 33] ^= 1;
  ASSERT_TRUE(room_preview_rules::MatchesCompiledSelector(bytes));
  bytes.resize(0xDEE78);
  EXPECT_FALSE(room_preview_rules::MatchesCompiledSelector(bytes));
}

TEST(ProjectWallKitResolverTest, BlankColumnCapsPrecedeKitCharacterMapping) {
  TempCodeFolder folder;
  folder.WriteFile("Dungeons/Data/wall_profiles/wall_profiles.json", R"({
    "profiles": [
      {"id":2,"name":"wood","words":"wood.json","kit":"beam","column_caps":"blank"},
      {"id":3,"name":"decor","words":"wood.json"},
      {"id":4,"name":"ordinary","words":"wood.json","column_caps":null}
    ],
    "groups": [{"profile":"wood","rooms":["021"]},
               {"profile":"decor","rooms":["098"]}]
  })");
  folder.WriteFile("Dungeons/Data/wall_profiles/wood.json", R"({
    "profile":"wood","classes":{"001":["$0840","$0841","$0842","$0843",
                                      "$0844","$0845","$0846","$0847"]}
  })");
  folder.WriteFile("Dungeons/Data/kits/beam.kit.json", R"({
    "kit":"beam","profile":"wood","char_map":{"015":"180","160":"181"}
  })");
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  auto resolver = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  ASSERT_TRUE(resolver.ok() && resolver->has_value());
  const auto& r = **resolver;
  for (const auto& result :
       {r.ResolveForRoom(0x21, rom), r.ResolveForProfile("wood", rom),
        r.ResolveForKit("beam", rom)}) {
    ASSERT_TRUE(result.ok() && result->has_value()) << result.status();
    const auto& words = (*result)->class_words;
    ASSERT_EQ(words.size(), 5u);
    EXPECT_EQ(words.at(0x001).front(), 0x0840);
    EXPECT_EQ(words.at(0x005),
              (std::vector<uint16_t>{0x3D80, 0x0981, 0x0940, 0x0970, 0x3D80,
                                     0x4981, 0x4940, 0x4970}));
    EXPECT_EQ(words.at(0x006),
              (std::vector<uint16_t>{0x8970, 0x8940, 0x8981, 0x3D80, 0xC970,
                                     0xC940, 0xC981, 0x3D80}));
    EXPECT_EQ(words.at(0x065),
              (std::vector<uint16_t>{0x3D80, 0x0961, 0x0941, 0x0971, 0x3D80,
                                     0x8961, 0x8941, 0x8971}));
    EXPECT_EQ(words.at(0x066),
              (std::vector<uint16_t>{0x4971, 0x4941, 0x4961, 0x3D80, 0xC971,
                                     0xC941, 0xC961, 0x3D80}));
  }
  for (const auto& result :
       {r.ResolveForRoom(0x98, rom), r.ResolveForProfile("ordinary", rom)}) {
    ASSERT_TRUE(result.ok() && result->has_value()) << result.status();
    EXPECT_EQ((*result)->class_words.size(), 1u);
    EXPECT_EQ((*result)->class_words.at(0x001).front(), 0x0840);
  }
}

TEST(ProjectWallKitResolverTest, RejectsUnrecognizedColumnCaps) {
  TempCodeFolder folder;
  folder.WriteFile("Dungeons/Data/wall_profiles/wall_profiles.json", R"({
    "profiles":[{"id":2,"name":"wood","words":"wood.json","column_caps":"erase"}],
    "groups":[]
  })");
  auto resolver = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  EXPECT_EQ(resolver.status().code(), absl::StatusCode::kDataLoss);
  EXPECT_NE(resolver.status().message().find("column_caps"), std::string::npos);
}

TEST(ProjectWallKitResolverTest, AbyssFacePaletteFollowsFlippedCharacters) {
  TempCodeFolder folder;
  folder.WriteFile("Dungeons/Data/wall_profiles/wall_profiles.json", R"({
    "profiles": [
      {"id":4, "name":"face", "words":"face.json",
       "diag_both":"face", "diag_both_pal":[1,2,3,4,5]}
    ],
    "groups": [{"profile":"face","rooms":["10E"]}]
  })");
  folder.WriteFile("Dungeons/Data/wall_profiles/face.json", R"({
    "profile":"face", "classes":{"001":["$0840","$0841","$0842","$0843",
                                       "$0844","$0845","$0846","$0847"]}
  })");
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  for (bool alternate : {false, true}) {
    auto resolver =
        ProjectWallKitResolver::LoadFromCodeFolder(folder.path(), alternate);
    ASSERT_TRUE(resolver.ok() && resolver->has_value());
    auto result = (*resolver)->ResolveForRoom(0x10E, rom);
    ASSERT_TRUE(result.ok() && result->has_value());
    const auto& words = (*result)->class_words;
    EXPECT_EQ(words.size(), alternate ? 13u : 1u);
    if (alternate) {
      EXPECT_EQ(words.at(0x19), (std::vector<uint16_t>{0x0449, 0x084A, 0x0C4B,
                                                       0x109C, 0x14AB}));
      EXPECT_EQ(words.at(0x1C), (std::vector<uint16_t>{0xD4AB, 0xD09C, 0xCC4B,
                                                       0xC84A, 0xC449}));
      EXPECT_EQ(words.at(0x1B), words.at(0x17));
    }
  }
}

TEST(ProjectWallKitResolverTest,
     ResolvesSheetsWindowRemapsCharMapAndPalettesWithoutAbyssGroups) {
  TempCodeFolder folder;

  folder.WriteFile("Dungeons/Data/wall_profiles/wall_profiles.json", R"({
    "profiles": [
      {"id": 1, "name": "sample_timber", "words": "sample_timber.words.json", "kit": "sample_timber"},
      {"id": 2, "name": "sample_marble", "words": "sample_marble.words.json", "kit": "sample_marble"},
      {"id": 3, "name": "sample_high", "words": "sample_high.words.json", "kit": "sample_high"},
      {"id": 4, "name": "sample_abyss_only", "words": "sample_abyss.words.json"}
    ],
    "groups": [
      {"name": "zone_timber", "profile": "sample_timber", "rooms": ["078", "088"]},
      {"name": "zone_marble", "profile": "sample_marble", "rooms": ["093"]},
      {"name": "zone_high", "profile": "sample_high", "rooms": ["09E"]},
      {"name": "zone_abyss", "profile": "sample_abyss_only", "world": "abyss", "rooms": ["102"]}
    ]
  })");

  folder.WriteFile("Dungeons/Data/wall_profiles/sample_timber.words.json", R"({
    "profile": "sample_timber",
    "classes": {
      "001": ["$1450", "$1451", "$1452", "$1453", "$1454", "$1455", "$1456", "$1457"]
    }
  })");
  folder.WriteFile("Dungeons/Data/wall_profiles/sample_marble.words.json", R"({
    "profile": "sample_marble",
    "classes": {
      "001": ["$0840", "$0841", "$0842", "$0843", "$0844", "$0845", "$0846", "$0847"]
    }
  })");
  folder.WriteFile("Dungeons/Data/wall_profiles/sample_high.words.json", R"({
    "profile": "sample_high",
    "classes": {
      "001": ["$1442", "$1442", "$1442", "$1442", "$1442", "$1442", "$1442", "$1442"]
    }
  })");
  folder.WriteFile("Dungeons/Data/wall_profiles/sample_abyss.words.json", R"({
    "profile": "sample_abyss_only",
    "classes": {}
  })");

  std::string timber_grid = MakeUniformTextGrid('3');
  timber_grid[0] = '.';
  timber_grid[1] = '7';
  folder.WriteFile("Dungeons/Data/kits/sample_timber.slot0.txt", timber_grid);
  folder.WriteFile("Dungeons/Data/kits/sample_timber.kit.json", R"({
    "kit": "sample_timber",
    "sync_style": "0x83",
    "sheets": [
      {"slot": 0, "sheet": null, "remap_from": "0x02", "copy_of": "0x02", "source": "sample_timber.slot0.txt"}
    ],
    "palette": {
      "id": "0x24",
      "copy_of": "0x0E",
      "copy_offset": "0x02D0",
      "splices": [
        {"first": 15, "words": ["$1234", "$5678"]}
      ]
    }
  })");

  folder.WriteFile("Data/graphics/marble/slot1.txt", MakeUniformTextGrid('5'));
  folder.WriteFile("Dungeons/Data/kits/sample_marble.kit.json", R"({
    "kit": "sample_marble",
    "sync_style": "0x88",
    "sheets": [],
    "oosg_remaps": [
      {"slot": 1, "remap_from": "0x01", "oosg_sheet": "0xEF", "world": 3, "source": "Data/graphics/marble/slot1.txt"}
    ],
    "palette": null,
    "expanded_palette": {
      "copy_of": "0x04",
      "copy_offset": "0x0168",
      "splices": [
        {"first": 4, "words": ["$25B0"]}
      ]
    }
  })");

  folder.WriteFile("Dungeons/Data/kits/sample_high.slot6.txt",
                   MakeUniformTextGrid('6'));
  folder.WriteFile("Dungeons/Data/kits/sample_high.kit.json", R"({
    "kit": "sample_high",
    "sheets": [
      {
        "slot": 6,
        "sheet": "0xF4",
        "copy_of": "0x1D",
        "source": "sample_high.slot6.txt",
        "high_palette_chars": ["184", "1AF"]
      }
    ],
    "char_map": {"042": "184"},
    "palette": null
  })");

  std::vector<uint8_t> rom_bytes(0x200000, 0);
  auto write_word = [&](size_t pc, uint16_t val) {
    rom_bytes[pc] = static_cast<uint8_t>(val & 0xFF);
    rom_bytes[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFF);
  };
  for (size_t i = 0; i < DungeonWallKitMetadata::kExpandedPaletteWordCount;
       ++i) {
    write_word(PaletteAddress::kDungeonMain + 0x02D0 + i * 2,
               static_cast<uint16_t>(0x1000 + i));
    write_word(PaletteAddress::kDungeonMain + 0x0168 + i * 2,
               static_cast<uint16_t>(0x2000 + i));
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  auto resolver_or = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  ASSERT_TRUE(resolver_or.ok()) << resolver_or.status();
  ASSERT_TRUE(resolver_or->has_value());
  const ProjectWallKitResolver& resolver = **resolver_or;

  EXPECT_TRUE(resolver.HasRoom(0x78));
  EXPECT_TRUE(resolver.HasRoom(0x88));
  EXPECT_TRUE(resolver.HasRoom(0x93));
  EXPECT_TRUE(resolver.HasRoom(0x9E));
  EXPECT_FALSE(resolver.HasRoom(0x102));
  EXPECT_EQ(resolver.ProfileNameForRoom(0x78), "sample_timber");
  EXPECT_EQ(resolver.KitNameForRoom(0x78), "sample_timber");

  auto timber = resolver.ResolveForRoom(0x78, rom);
  ASSERT_TRUE(timber.ok()) << timber.status();
  ASSERT_TRUE(timber->has_value());
  EXPECT_EQ((*timber)->profile_id, 1);
  EXPECT_EQ((*timber)->blockset, DungeonWallKitMetadata::kNoOverride);
  EXPECT_EQ((*timber)->palette, DungeonWallKitMetadata::kNoOverride);
  EXPECT_EQ((*timber)->sync_style, 0x83);
  ASSERT_EQ((*timber)->sheet_overrides.count(0x02), 1u);
  EXPECT_EQ((*timber)->sheet_overrides.at(0x02).size(), 4096u);
  EXPECT_EQ((*timber)->sheet_overrides.at(0x02)[0], 0);
  EXPECT_EQ((*timber)->sheet_overrides.at(0x02)[1], 7);
  EXPECT_EQ((*timber)->sheet_overrides.at(0x02)[2], 3);
  ASSERT_EQ((*timber)->expanded_palette_words.size(), 90u);
  EXPECT_EQ((*timber)->expanded_palette_words[0], 0x1000);
  EXPECT_EQ((*timber)->expanded_palette_words[15], 0x1234);
  EXPECT_EQ((*timber)->expanded_palette_words[16], 0x5678);

  auto marble = resolver.ResolveForRoom(0x93, rom);
  ASSERT_TRUE(marble.ok()) << marble.status();
  ASSERT_TRUE(marble->has_value());
  EXPECT_EQ((*marble)->sync_style, 0x88);
  ASSERT_EQ((*marble)->sheet_overrides.count(0x01), 1u);
  EXPECT_EQ((*marble)->sheet_overrides.at(0x01)[0], 5);
  ASSERT_EQ((*marble)->expanded_palette_words.size(), 90u);
  EXPECT_EQ((*marble)->expanded_palette_words[4], 0x25B0);
  EXPECT_EQ((*marble)->expanded_palette_words[5], 0x2005);

  auto high = resolver.ResolveForRoom(0x9E, rom);
  ASSERT_TRUE(high.ok()) << high.status();
  ASSERT_TRUE(high->has_value());
  ASSERT_EQ((*high)->class_words.at(0x001)[0], 0x1584);
  EXPECT_EQ((*high)->sheet_overrides.count(0xF4), 1u);
  EXPECT_EQ((*high)->sheet_overrides.count(0x1D), 1u);
  EXPECT_EQ((*high)->slot6_high_palette, (uint64_t{1} << (0x184 - 0x180)) |
                                             (uint64_t{1} << (0x1AF - 0x180)));

  auto abyss_room = resolver.ResolveForRoom(0x102, rom);
  ASSERT_TRUE(abyss_room.ok()) << abyss_room.status();
  EXPECT_FALSE(abyss_room->has_value());

  EXPECT_TRUE(resolver.HasProfile("sample_timber"));
  EXPECT_TRUE(resolver.HasProfile("sample_abyss_only"));
  EXPECT_FALSE(resolver.HasProfile("missing_profile"));
  EXPECT_TRUE(resolver.HasKit("sample_timber"));
  EXPECT_TRUE(resolver.HasKit("sample_marble"));
  EXPECT_TRUE(resolver.HasKit("sample_high"));
  EXPECT_FALSE(resolver.HasKit("missing_kit"));

  EXPECT_EQ(resolver.KitNameForProfile("sample_timber"), "sample_timber");
  EXPECT_EQ(resolver.ProfileNameForKit("sample_high"), "sample_high");

  const auto profiles = resolver.ListProfiles();
  EXPECT_GE(profiles.size(), 4u);
  const auto kits = resolver.ListKits();
  EXPECT_GE(kits.size(), 3u);

  auto by_profile = resolver.ResolveForProfile("sample_marble", rom);
  ASSERT_TRUE(by_profile.ok()) << by_profile.status();
  ASSERT_TRUE(by_profile->has_value());
  EXPECT_EQ((*by_profile)->sync_style, 0x88);
  ASSERT_EQ((*by_profile)->sheet_overrides.count(0x01), 1u);

  auto by_kit = resolver.ResolveForKit("sample_high", rom);
  ASSERT_TRUE(by_kit.ok()) << by_kit.status();
  ASSERT_TRUE(by_kit->has_value());
  EXPECT_EQ((*by_kit)->sheet_overrides.count(0xF4), 1u);
  EXPECT_EQ(
      (*by_kit)->slot6_high_palette,
      (uint64_t{1} << (0x184 - 0x180)) | (uint64_t{1} << (0x1AF - 0x180)));

  auto missing_kit = resolver.ResolveForKit("missing_kit", rom);
  ASSERT_TRUE(missing_kit.ok()) << missing_kit.status();
  EXPECT_FALSE(missing_kit->has_value());
}

TEST(ProjectWallKitResolverTest, ResolvesNamedDoorAndStairStampsInRoomOrder) {
  TempCodeFolder folder;
  folder.WriteFile("Dungeons/Data/kits/stone.kit.json", R"({
    "kit":"stone", "sync_style":"85", "door_frames":{
      "json":"stone_door_frames.json", "stair_up_n":"Game_Stone_Up",
      "stair_down_n":"Game_Stone_Down"
    }
  })");
  std::vector<uint16_t> up(24, 0x2963), down(24, 0xA94F);
  up[3] = 0xFFFF;
  const nlohmann::json rows(
      6, nlohmann::json::array({"8001", "2423", "FFFF", "C804"}));
  nlohmann::json doc = {
      {"native_patterns", {{"2C6A", "west"}, {"2E02", "west"}}},
      {"stamps",
       {{"west", rows},
        {"Stone_Up", {{"width", 6}, {"height", 4}, {"words", up}}},
        {"Stone_Down", {{"width", 6}, {"height", 4}, {"words", down}}}}}};
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto resolve = [&]() {
    folder.WriteFile("Dungeons/Data/kits/stone_door_frames.json", doc.dump());
    auto resolver = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
    return resolver.value().value().ResolveForKit("stone", rom);
  };
  auto profile = resolve();
  ASSERT_TRUE(profile.ok()) << profile.status();
  ASSERT_TRUE(profile->has_value() && (*profile)->door_frames);
  const auto& frames = *(*profile)->door_frames;
  ASSERT_EQ(frames.door_patterns.size(), 2u);
  const auto& west = frames.door_patterns.at(0x2C6A);
  EXPECT_EQ(west, frames.door_patterns.at(0x2E02));
  ASSERT_EQ(west.size(), 24u);
  EXPECT_EQ(west[2], 0xFFFF);
  EXPECT_EQ(west[3], 0xC804);
  EXPECT_EQ(west[4], 0x8001);
  EXPECT_EQ(frames.stair_up_n, up);
  EXPECT_EQ(frames.stair_down_n, down);

  doc["stamps"]["west"][1].erase(3);
  EXPECT_FALSE(resolve().ok());
  doc["stamps"]["west"] = rows;
  doc["stamps"]["Stone_Up"]["width"] = 4;
  EXPECT_FALSE(resolve().ok());

  // Legacy manifests reference a staircase stored only as literal assembler
  // data in the sibling pattern file.
  doc["stamps"].erase("Stone_Up");
  doc["stair_up_n"] = {
      {"stamp", "Stone_Up"}, {"size", {6, 4}}, {"origin", {-1, 0}}};
  const std::string row =
      "  dw $FFFF, $8123, $4123, $2123, $0123, $0123 ; row\n";
  folder.WriteFile("Dungeons/Data/kits/stone_door_patterns.asm",
                   "Stone_Up:\n" + row + row + row + row + "Another_Label:\n");
  profile = resolve();
  ASSERT_TRUE(profile.ok()) << profile.status();
  EXPECT_EQ((*profile)->door_frames->stair_up_n[0], 0xFFFF);
  EXPECT_EQ((*profile)->door_frames->stair_up_n[1], 0x8123);
  EXPECT_EQ((*profile)->door_frames->stair_up_n[23], 0x0123);
  folder.WriteFile("Dungeons/Data/kits/stone_door_patterns.asm",
                   "Stone_Up:\n" + row);
  EXPECT_FALSE(resolve().ok());
}

TEST(ProjectWallKitResolverTest, EditsAnAssemblerOwnedStairThroughItsKit) {
  TempCodeFolder folder;
  const std::filesystem::path dir = "Dungeons/Data/kits";
  const std::string fields = R"({"stamps":{},"stair_up_n":{
     "stamp":"Stone_Up","size":[6,4],"origin":[-1,0]}})";
  folder.WriteFile(dir / "stone.kit.json", R"({"door_frames":{
      "json":"frames.json","stair_up_n":"Game_Stone_Up"}})");
  folder.WriteFile(dir / "frames.json", fields);
  const std::string row = "dw $FFFF, $8123, $4003, $2123, $1123, $0123\n";
  const auto input =
      "Stone_Up:\n" + row + row + row + row + "Next:\n  dw $0001\n";
  folder.WriteFile(dir / "stairs.asm", input);
  auto edit = DoorFrameDocument::Open(folder.path(), "stone", "stair_up_n",
                                      std::nullopt);
  ASSERT_TRUE(edit.ok()) << edit.status();
  edit->grid.cells[0].word = 0x3210;
  EXPECT_FALSE(edit->Changes().ok());
  edit->grid.cells[0].word = 0xFFFF;
  edit->grid.cells[1].word = 0xE005;
  auto updates = edit->Changes();
  ASSERT_TRUE(updates.ok()) << updates.status();
  EXPECT_EQ((*updates)[0].after, fields);
  auto expected = input;
  expected.replace(expected.find("8123"), 4, "E005");
  EXPECT_EQ((*updates)[1].after, expected);
  ASSERT_TRUE(PublishFrameChanges(*updates).ok());
  auto fresh = DoorFrameDocument::Open(folder.path(), "stone", "stair_up_n",
                                       std::nullopt);
  ASSERT_TRUE(fresh.ok()) << fresh.status();
  EXPECT_EQ(fresh->original[1], 0xE005);
  EXPECT_FALSE(PublishFrameChanges(*updates).ok());
}

TEST(ProjectWallKitResolverTest, ReadsSparseTileTypesAndRejectsInvalidBytes) {
  TempCodeFolder folder;
  folder.WriteFile("Dungeons/Data/wall_profiles/wall_profiles.json", R"({
    "profiles":[{"id":1,"name":"ice","words":"ice.json","kit":"ice"}],
    "groups":[{"profile":"ice","rooms":["021"]}]
  })");
  const auto kit = "Dungeons/Data/kits/ice.kit.json";
  folder.WriteFile(kit, R"({
    "private_row":"18","base_blockset":"0x0B",
    "tile_types":{"0D4":"0x01","0D5":1,"1FF":0}
  })");
  auto resolver = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  ASSERT_TRUE(resolver.ok() && resolver->has_value());
  const auto& r = **resolver;
  auto types = r.TileTypesForRoom(0x21);
  ASSERT_TRUE(types.ok()) << types.status();
  EXPECT_EQ(types->base_blockset, 0x0B);
  EXPECT_EQ(types->overrides.at(0xD4), 1);
  EXPECT_EQ(types->overrides.at(0xD5), 1);
  EXPECT_EQ(types->overrides.at(0x1FF), 0);
  EXPECT_EQ(types->overrides.count(0x15), 0u);
  auto other = r.TileTypesForRoom(0x22);
  ASSERT_TRUE(other.ok());
  EXPECT_TRUE(other->overrides.empty());
  folder.WriteFile(kit, R"({"tile_types":{"200":"01"}})");
  EXPECT_FALSE(r.TileTypesForRoom(0x21).ok());
  folder.WriteFile(kit, R"({"tile_types":{"0D4":"100"}})");
  EXPECT_FALSE(r.TileTypesForRoom(0x21).ok());
}

TEST(ProjectWallKitResolverTest, BorrowsOnlyTheRequestedRowOrPalette) {
  TempCodeFolder folder;
  const std::filesystem::path dir = "Dungeons/Data/kits";
  const std::filesystem::path profiles = "Dungeons/Data/wall_profiles";
  folder.WriteFile(profiles / "wall_profiles.json", R"({"profiles":[
    {"id":1,"name":"local","words":"local.words.json","kit":"local"}],
    "groups":[{"name":"local","profile":"local","rooms":["054"]}]})");
  folder.WriteFile(profiles / "local.words.json",
                   R"({"profile":"local","classes":{"001":["$1242"]}})");
  folder.WriteFile(dir / "owner.kit.json", R"({
    "kit":"owner","sync_style":"81","private_row":"18",
    "base_blockset":"0B","tile_types":{"180":"0x10"},
    "char_map":{"242":"180"},
    "sheets":[{"slot":6,"sheet":"F4","copy_of":"1D","source":"high.txt",
               "high_palette_chars":["180"]}],
    "palette":{"copy_offset":"0","splices":[{"first":0,"words":["1234"]}]}
  })");
  folder.WriteFile(dir / "high.txt", MakeUniformTextGrid('6'));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  for (bool row : {false, true}) {
    folder.WriteFile(
        dir / "local.kit.json",
        row ? R"({
      "share_row_kit":"owner","sync_style":"89",
      "expanded_palette":{"copy_offset":"0","splices":[{"first":0,"words":["4567"]}]}
    })"
            : R"({"share_palette_kit":"owner","sync_style":"89"})");
    auto resolver = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
    ASSERT_TRUE(resolver.ok() && resolver->has_value());
    auto profile = (**resolver).ResolveForRoom(0x54, rom);
    ASSERT_TRUE(profile.ok()) << profile.status();
    ASSERT_TRUE(profile->has_value());
    const auto& p = **profile;
    EXPECT_EQ(p.profile_id, 1);
    EXPECT_EQ(p.sync_style, 0x89);
    EXPECT_EQ(p.class_words.at(1).front(), row ? 0x1180 : 0x1242);
    auto types = (**resolver).TileTypesForRoom(0x54);
    ASSERT_TRUE(types.ok()) << types.status();
    EXPECT_EQ(types->base_blockset.has_value(), row);
    EXPECT_EQ(types->overrides.count(0x180), row ? 1u : 0u);
    ASSERT_EQ(p.expanded_palette_words.size(), 90);
    EXPECT_EQ(p.expanded_palette_words.front(), row ? 0x4567 : 0x1234);
    EXPECT_EQ(p.slot6_high_palette, row ? 1 : 0);
    auto routes = (**resolver).GraphicsRoutes("local");
    ASSERT_TRUE(routes.ok()) << routes.status();
    ASSERT_EQ(routes->size(), row ? 1 : 0);
    if (row) {
      EXPECT_EQ(routes->front().expected_sheet, 0xF4);
      EXPECT_EQ(routes->front().source_sheet, 0x1D);
      EXPECT_EQ(p.sheet_overrides.at(0x1D)[0], 6);
      EXPECT_EQ(p.sheet_overrides.at(0xF4)[0], 6);
    } else {
      EXPECT_TRUE(p.sheet_overrides.empty());
    }
  }
}

TEST(ProjectWallKitResolverTest, RefusesInvalidSharedOwners) {
  TempCodeFolder folder;
  const std::filesystem::path dir = "Dungeons/Data/kits";
  folder.WriteFile("Dungeons/Data/wall_profiles/wall_profiles.json", R"({
    "profiles":[{"id":1,"name":"local","kit":"local","words":"local.words.json"}],
    "groups":[{"name":"local","profile":"local","rooms":["054"]}]})");
  folder.WriteFile("Dungeons/Data/wall_profiles/local.words.json",
                   R"({"profile":"local","classes":{"001":["$1242"]}})");
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  for (const char* field : {"share_palette_kit", "share_row_kit"}) {
    folder.WriteFile(dir / "owner.kit.json",
                     nlohmann::json{{field, "local"}}.dump());
    for (const char* target : {"owner", "local", "missing", "../outside"}) {
      SCOPED_TRACE(std::string(field) + " " + target);
      folder.WriteFile(dir / "local.kit.json",
                       nlohmann::json{{field, target}}.dump());
      auto resolver = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
      ASSERT_TRUE(resolver.ok() && resolver->has_value());
      EXPECT_FALSE((**resolver).ResolveForRoom(0x54, rom).ok());
      EXPECT_FALSE((**resolver).GraphicsRoutes("local").ok());
    }
  }
}

TEST(ProjectWallKitResolverTest, LocalProfileKeepsItsWordsAndInheritsGraphics) {
  TempCodeFolder folder;
  const std::filesystem::path dir = "Dungeons/Data/kits";
  const std::filesystem::path profiles = "Dungeons/Data/wall_profiles";
  folder.WriteFile(profiles / "wall_profiles.json", R"({"profiles":[
    {"id":1,"name":"local","words":"local.words.json","kit":"local"}],
    "groups":[{"name":"local","profile":"local","rooms":["054"]}]})");
  folder.WriteFile(profiles / "local.words.json",
                   R"({"profile":"local","classes":{"001":["$1242"]}})");
  folder.WriteFile(dir / "local.kit.json",
                   R"({"sync_style":"85","graphics_source_kit":"shared"})");
  folder.WriteFile(dir / "shared.kit.json",
                   R"({"sync_style":"85","char_map":{"242":"180"},
    "sheets":[{"slot":0,"remap_from":"02","source":"shared.txt"}]})");
  folder.WriteFile(dir / "shared.txt", MakeUniformTextGrid('6'));
  auto resolver = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  ASSERT_TRUE(resolver.ok() && resolver->has_value());
  EXPECT_EQ((**resolver).GraphicsSourceKitName("local").value(), "shared");
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  const auto profile = (**resolver).ResolveForRoom(0x54, rom);
  ASSERT_TRUE(profile.ok()) << profile.status();
  ASSERT_TRUE(profile->has_value());
  EXPECT_EQ((**profile).class_words.at(1).front(), 0x1242);
  EXPECT_EQ((**profile).profile_id, 1);
  EXPECT_EQ((**profile).sync_style, 0x85);
  EXPECT_EQ((**profile).sheet_overrides.at(2)[0], 6);
  folder.WriteFile(dir / "shared.kit.json", R"({"sync_style":"83"})");
  EXPECT_FALSE((**resolver).GraphicsSourceKitName("local").ok());
  folder.WriteFile(dir / "shared.kit.json",
                   R"({"sync_style":"85","graphics_source_kit":"local"})");
  EXPECT_FALSE((**resolver).GraphicsSourceKitName("local").ok());
}

TEST(ProjectWallKitResolverTest, ReadsSouthExitStampAtItsDeclaredOrigin) {
  TempCodeFolder folder;
  folder.WriteFile(
      "Dungeons/Data/kits/tall.kit.json",
      R"({"kit":"tall","sync_style":"0x8B","door_frames":{"json":"fancy.json"}})");
  nlohmann::json descriptor = {
      {"south_fancy_exit",
       {{"stamp", "T"}, {"size", {10, 8}}, {"origin", {-3, -4}}}},
      {"stamps",
       {{"T",
         {{"width", 10},
          {"height", 8},
          {"words", std::vector<uint16_t>(80, 0x2921)}}}}}};
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto resolve = [&]() {
    folder.WriteFile("Dungeons/Data/kits/fancy.json", descriptor.dump());
    auto resolver = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
    return resolver.value().value().ResolveForKit("tall", rom);
  };
  auto tall = resolve();
  ASSERT_TRUE(tall.ok()) << tall.status();
  ASSERT_TRUE(tall->has_value() && (*tall)->door_frames);
  EXPECT_EQ((*tall)->door_frames->grand_exit_s.size(), 80u);
  descriptor["south_fancy_exit"]["origin"] = {-3, -2};
  EXPECT_FALSE(resolve().ok());
  descriptor["south_fancy_exit"]["size"] = {10, 6};
  descriptor["stamps"]["T"]["height"] = 6;
  descriptor["stamps"]["T"]["words"] = std::vector<uint16_t>(60, 0x2922);
  auto prior = resolve();
  ASSERT_TRUE(prior.ok()) << prior.status();
  EXPECT_EQ((*prior)->door_frames->grand_exit_s.size(), 60u);
}

TEST(ProjectWallKitResolverTest, NativeGrandExitIsRoomLocalAndPreservesKit) {
  TempCodeFolder folder;
  folder.WriteFile("Dungeons/Data/wall_profiles/wall_profiles.json", R"({
    "profiles":[{"id":1,"name":"stone","words":"stone.words.json","kit":"stone"}],
    "groups":[{"name":"hall","profile":"stone","rooms":["030","056"]}]
  })");
  folder.WriteFile("Dungeons/Data/wall_profiles/stone.words.json",
                   R"({"profile":"stone","classes":{}})");
  nlohmann::json kit = {
      {"sync_style", "85"},
      {"door_frames",
       {{"json", "frames.json"}, {"native_grand_exit_rooms", {"056"}}}}};
  const nlohmann::json frames = {
      {"south_fancy_exit",
       {{"stamp", "G"}, {"size", {10, 6}}, {"origin", {-3, -2}}}},
      {"stamps",
       {{"G",
         {{"width", 10},
          {"height", 6},
          {"words", std::vector<uint16_t>(60, 0x2922)}}}}}};
  folder.WriteFile("Dungeons/Data/kits/frames.json", frames.dump());
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto load = [&]() {
    folder.WriteFile("Dungeons/Data/kits/stone.kit.json", kit.dump());
    return ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  };
  auto resolver = load();
  ASSERT_TRUE(resolver.ok() && resolver->has_value());
  auto native = (**resolver).ResolveForRoom(0x56, rom);
  ASSERT_TRUE(native.ok() && native->has_value() && (*native)->door_frames);
  EXPECT_TRUE((*native)->door_frames->grand_exit_s.empty());
  auto neighbor = (**resolver).ResolveForRoom(0x30, rom);
  ASSERT_TRUE(neighbor.ok() && neighbor->has_value() &&
              (*neighbor)->door_frames);
  EXPECT_EQ((*neighbor)->door_frames->grand_exit_s.size(), 60u);
  auto profile = (**resolver).ResolveForProfile("stone", rom);
  ASSERT_TRUE(profile.ok() && profile->has_value() && (*profile)->door_frames);
  EXPECT_EQ((*profile)->door_frames->grand_exit_s.size(), 60u);
  EXPECT_TRUE((**resolver)
                  .ResolveForRoom(0x56, rom)
                  .value()
                  ->door_frames->grand_exit_s.empty());

  for (const auto& bad : {nlohmann::json("056"), nlohmann::json({"056", "056"}),
                          nlohmann::json({"057"})}) {
    kit["door_frames"]["native_grand_exit_rooms"] = bad;
    auto invalid = load();
    ASSERT_TRUE(invalid.ok() && invalid->has_value());
    EXPECT_FALSE((**invalid).ResolveForRoom(0x56, rom).ok());
  }
}

TEST(ProjectWallKitResolverTest,
     DecodesSyncStreams3bppAndJsonDoorFramesSafely) {
  TempCodeFolder folder;
  std::string raw_3bpp(DungeonWallKitMetadata::kSheet3bppBytes, '\0');
  // Plane 0..2 byte 0 set to 0x80 -> top-left pixel in row 0 becomes palette color 7.
  raw_3bpp[0] = '\x80';
  raw_3bpp[1] = '\x80';
  raw_3bpp[16] = '\x80';
  folder.WriteFile("Data/graphics/editable/lava_anim.3bpp", raw_3bpp);
  folder.WriteFile("Dungeons/Data/kits/lava_kit.kit.json", R"({
    "kit": "lava_kit",
    "sync_style": "0x8B",
    "sync_streams": [
      {"remap_from": "0x5D", "stream_file": "Data/graphics/editable/lava_anim.3bpp"}
    ],
    "door_frames": {
      "pattern_lookup": "Oracle_CompiledSymbolOnly",
      "stair_up_n": [
        "0x2800", "0x2801", "0x2802", "0x2803", "0x2804", "0x2805",
        "0x2806", "0x2807", "0x2808", "0x2809", "0x280A", "0x280B",
        "0x280C", "0x280D", "0x280E", "0x280F", "0x2810", "0x2811",
        "0x2812", "0x2813", "0xFFFF", "0xFFFF", "0x2816", "0x2817"
      ]
    }
  })");

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());

  auto resolver_or = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  ASSERT_TRUE(resolver_or.ok()) << resolver_or.status();
  ASSERT_TRUE(resolver_or->has_value());
  auto resolved = (*resolver_or)->ResolveForKit("lava_kit", rom);
  ASSERT_TRUE(resolved.ok()) << resolved.status();
  ASSERT_TRUE(resolved->has_value());
  EXPECT_EQ((*resolved)->sync_style, 0x8B);
  ASSERT_EQ((*resolved)->sheet_overrides.count(0x5D), 1u);
  EXPECT_EQ((*resolved)->sheet_overrides.at(0x5D).size(), 0x1000u);
  EXPECT_EQ((*resolved)->sheet_overrides.at(0x5D)[0], 7);
  ASSERT_TRUE((*resolved)->door_frames.has_value());
  ASSERT_EQ((*resolved)->door_frames->stair_up_n.size(), 24u);
  EXPECT_EQ((*resolved)->door_frames->stair_up_n[20], 0xFFFFu);
}

TEST(ProjectWallKitResolverTest, ImportedStreamUsesThePhysicalDonorPage) {
  TempCodeFolder folder;
  folder.WriteFile("Dungeons/Data/kits/source.slot2.txt",
                   MakeUniformTextGrid('6'));
  folder.WriteFile("Dungeons/Data/kits/source.kit.json", R"({
    "kit":"source","sheets":[{"slot":2,"remap_from":"0x10","copy_of":"0x10","source":"source.slot2.txt"}]
  })");
  folder.WriteFile("Dungeons/Data/kits/consumer.kit.json", R"({
    "kit":"consumer","sync_style":"0x8A","sync_streams":[
      {"remap_from":"0x13","symbol":"WallSel_KitRemap_source_slot2"}]
  })");
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto resolver = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  ASSERT_TRUE(resolver.ok() && resolver->has_value());
  auto profile = (*resolver)->ResolveForKit("consumer", rom);
  ASSERT_TRUE(profile.ok() && profile->has_value()) << profile.status();
  ASSERT_EQ((*profile)->sheet_overrides.count(0x13), 1u);
  EXPECT_EQ((*profile)->sheet_overrides.at(0x13).at(0), 6);
  auto routes = (*resolver)->GraphicsRoutes("consumer");
  ASSERT_TRUE(routes.ok());
  ASSERT_EQ(routes->size(), 1u);
  EXPECT_EQ(routes->front().source_sheet, 0x10);
  EXPECT_EQ(routes->front().expected_sheet, 0x13);
  EXPECT_EQ(routes->front().asset, "source.slot2.txt");
}

TEST(ProjectWallKitResolverTest, ScansStandaloneKitJsonWithoutManifest) {
  TempCodeFolder folder;
  folder.WriteFile("Dungeons/Data/kits/standalone.slot3.txt",
                   MakeUniformTextGrid('4'));
  folder.WriteFile("Dungeons/Data/kits/standalone.kit.json", R"({
    "kit": "standalone",
    "sync_style": "0x85",
    "sheets": [
      {"slot": 3, "sheet": "0xE1", "source": "standalone.slot3.txt"}
    ]
  })");

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());

  auto resolver_or = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  ASSERT_TRUE(resolver_or.ok()) << resolver_or.status();
  ASSERT_TRUE(resolver_or->has_value());
  EXPECT_TRUE((*resolver_or)->HasKit("standalone"));
  const auto kits = (*resolver_or)->ListKits();
  EXPECT_NE(std::find(kits.begin(), kits.end(), "standalone"), kits.end());

  auto resolved = (*resolver_or)->ResolveForKit("standalone", rom);
  ASSERT_TRUE(resolved.ok()) << resolved.status();
  ASSERT_TRUE(resolved->has_value());
  EXPECT_EQ((*resolved)->sync_style, 0x85);
  ASSERT_EQ((*resolved)->sheet_overrides.count(0xE1), 1u);
  EXPECT_EQ((*resolved)->sheet_overrides.at(0xE1)[0], 4);
}

TEST(ProjectWallKitResolverTest,
     LoadsBuildsMinimalSplicesAndSavesKitPaletteRoundTrip) {
  TempCodeFolder folder;
  const std::string original_kit = R"({
 "kit": "throne_test",
 "inventory_id": "THT",
 "verdict": "routed",
 "sync_style": "0x8A",
 "rooms": ["059"],
 "in_place": ["0C1", "0D2"],
 "tile_types": {"0C1": "0x00"},
 "palette": null,
 "expanded_palette": {
  "copy_of": "0x00",
  "copy_offset": "0x0000",
  "splices": [
   {"first": 5, "words": ["$5EAF", "$4DE8"]},
   {"first": 24, "words": ["$4E32"]}
  ]
 }
}
)";
  const auto kit_path =
      folder.path() / "Dungeons/Data/kits/throne_test.kit.json";
  folder.WriteFile("Dungeons/Data/kits/throne_test.kit.json", original_kit);

  std::vector<uint8_t> rom_bytes(0x200000, 0);
  for (size_t i = 0; i < DungeonWallKitMetadata::kExpandedPaletteWordCount;
       ++i) {
    const uint16_t val = static_cast<uint16_t>(0x1000 + i);
    const size_t pc = PaletteAddress::kDungeonMain + i * 2;
    rom_bytes[pc] = static_cast<uint8_t>(val & 0xFF);
    rom_bytes[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFF);
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  auto doc_or = LoadKitPaletteDocument(kit_path, rom);
  ASSERT_TRUE(doc_or.ok()) << doc_or.status();
  KitPaletteDocument doc = std::move(*doc_or);
  EXPECT_EQ(doc.kit_id, "throne_test");
  EXPECT_EQ(doc.target_field, "expanded_palette");
  EXPECT_EQ(doc.copy_of, 0x00);
  EXPECT_EQ(doc.copy_offset, 0x0000);
  EXPECT_EQ(doc.base_words[0], 0x1000);
  EXPECT_EQ(doc.words[5], 0x5EAF);
  EXPECT_EQ(doc.words[6], 0x4DE8);
  EXPECT_EQ(doc.words[24], 0x4E32);
  EXPECT_EQ(doc.words[25], 0x1019);

  // Edit index 6, clear index 24 back to base, add contiguous pair 40..41.
  doc.words[6] = 0x2222;
  doc.words[24] = doc.base_words[24];
  doc.words[40] = 0x3333;
  doc.words[41] = 0x4444;

  const auto splices = BuildMinimalPaletteSplices(doc.base_words, doc.words);
  ASSERT_EQ(splices.size(), 2u);
  EXPECT_EQ(splices[0].first, 5u);
  EXPECT_EQ(splices[0].words, (std::vector<uint16_t>{0x5EAF, 0x2222}));
  EXPECT_EQ(splices[1].first, 40u);
  EXPECT_EQ(splices[1].words, (std::vector<uint16_t>{0x3333, 0x4444}));

  ASSERT_TRUE(SaveKitPaletteDocument(doc).ok());

  auto reloaded_or = LoadKitPaletteDocument(kit_path, rom);
  ASSERT_TRUE(reloaded_or.ok()) << reloaded_or.status();
  EXPECT_EQ(reloaded_or->words, doc.words);

  auto resolver_or = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  ASSERT_TRUE(resolver_or.ok()) << resolver_or.status();
  ASSERT_TRUE(resolver_or->has_value());
  EXPECT_EQ((*resolver_or)->KitJsonPath("throne_test"), kit_path);
  auto profile_or = (*resolver_or)->ResolveForKit("throne_test", rom);
  ASSERT_TRUE(profile_or.ok()) << profile_or.status();
  ASSERT_TRUE(profile_or->has_value());
  ASSERT_EQ((*profile_or)->expanded_palette_words.size(), 90u);
  EXPECT_EQ((*profile_or)->expanded_palette_words[6], 0x2222);
  EXPECT_EQ((*profile_or)->expanded_palette_words[24], 0x1018);
  EXPECT_EQ((*profile_or)->expanded_palette_words[41], 0x4444);

  // Unrelated metadata keys must survive save verbatim.
  std::ifstream in(kit_path);
  std::string saved_text((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
  EXPECT_NE(saved_text.find("\"inventory_id\""), std::string::npos);
  EXPECT_NE(saved_text.find("\"in_place\""), std::string::npos);
  EXPECT_NE(saved_text.find("\"tile_types\""), std::string::npos);
}

}  // namespace
}  // namespace yaze::zelda3
