#ifndef YAZE_HACKS_ORACLE_ROOM_PREVIEW_RULES_H_
#define YAZE_HACKS_ORACLE_ROOM_PREVIEW_RULES_H_

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/source_artifact_publisher.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"

namespace yaze::zelda3::room_preview_rules {

// WSR3 does not describe the extra dispatch in WallSel_Sub1, the palette
// wrapper or the per-room stream table. Recognize just the verified selector
// revision. New builds with different hooks keep the ordinary profile.
inline bool MatchesProfile(int room, const WallKitRoomProfile& profile) {
  return room == 0x37 && profile.profile_id == 10 &&
         profile.sync_style == 0x85 &&
         profile.expanded_palette_words.size() ==
             DungeonWallKitMetadata::kExpandedPaletteWordCount &&
         profile.sheet_overrides.contains(0x22) &&
         !profile.sheet_window_remaps.contains(0x22);
}

inline constexpr size_t kSheetEntryPc = 0x317DDB;
inline constexpr std::string_view kRoomSheet =
    "zora_dark_v10.room037.slot5.txt";

// The kit declares the room stream but the words and palette are code
// overrides. Both verified wrappers have identical dispatch. Only Glacia's
// unrelated room $DC style row and its comment differ.
inline bool MatchesProjectSelector(std::string_view name, std::string_view kit,
                                   const std::filesystem::path& kit_path,
                                   const std::filesystem::path& code_folder) {
  if (name != "d4_zora_dark" || kit != "zora_dark_v10")
    return false;
  const auto dungeons = code_folder / "Dungeons";
  const auto definition = core::ComputeSourceArtifactFileSha256(kit_path);
  const auto selector = core::ComputeSourceArtifactFileSha256(
      dungeons / "wall_profile_selector.asm");
  const auto wrapper = core::ComputeSourceArtifactFileSha256(
      dungeons / "abyss_gbc_interiors.asm");
  constexpr std::string_view kKit =
      "21e0d652a42f51efc83bbe310f9286c7f3beeac2dba33606b84a80d1035f8ec9";
  constexpr std::string_view kSelector =
      "14cc74690001b57d1abdd48d8e7da7bc47d7ff8ed9e5f7bc284b7e246f90f044";
  constexpr std::string_view kWrapper =
      "8f4d92ec45ea0c1f5563ebb46d3aa0623bdc85c52434481e7f0a1bd508aa6ecc";
  constexpr std::string_view kAlternate =
      "400a2abebf2920b0a8b488d8e1f30f0d50ff71dd127e495b6e2f519ee496e6fc";
  return definition.ok() && *definition == kKit && selector.ok() &&
         *selector == kSelector && wrapper.ok() &&
         (*wrapper == kWrapper || *wrapper == kAlternate);
}

inline bool MatchesCompiledSelector(const std::vector<uint8_t>& rom) {
  // Headerless PC spans, in dispatch order. Include both the entry points
  // and their callees so stale, unreferenced assembled data cannot opt in.
  constexpr std::pair<size_t, size_t> spans[] = {
      {0x8979, 4},        {0x226EDD, 11},
      {0x226FB6, 58},  // Sub1 and carpet
      {0xDEE74, 5},       {0x2D0148, 56},
      {0x2D0209, 98},                      // PalWrap and GetStyle
      {0x226FFF, 24},     {0x22728B, 45},  // SpillwayStyle, LoadExpandedPalD4
      {0x678F, 4},        {0x11FC3D, 38},
      {0x315D80, 79},      // BG fetch, RemapBg
      {kSheetEntryPc, 6},  // RoomSheetTable: $0037, $22, $44FB08
  };
  std::string selector;
  for (const auto& [pc, length] : spans) {
    if (pc > rom.size() || length > rom.size() - pc)
      return false;
    selector.append(reinterpret_cast<const char*>(rom.data() + pc), length);
  }
  return core::ComputeSourceArtifactSha256(selector) ==
         "9f7f3fc047fe1a00e605616455492750a1d7a6f9297d0eede0a8cfa96325a739";
}

// Both paths must supply the identical decoded 128x32 donor. Never apply
// the palette or words alone if the sheet is missing or stale.
inline void AttachVerifiedSheet(std::vector<uint8_t> pixels,
                                WallKitRoomProfile& profile) {
  if (pixels.size() != DungeonWallKitMetadata::kSheet8bppBytes ||
      core::ComputeSourceArtifactSha256(std::string_view(
          reinterpret_cast<const char*>(pixels.data()), pixels.size())) !=
          "95831e6bc9d9b3d66b446de3cbd8b01310ceb6109ad5d94754760851158ec018")
    return;
  WallKitRoomProfile::PrimaryWorldOverride patch;
  patch.room_id = 0x37;
  for (const auto object : {0x33, 0x70})
    patch.class_words[object].assign(16, 0x18C6);
  for (const auto object : {0x34, 0x71})
    patch.class_words[object] = {0x1973};
  // Expanded palettes omit index zero on each row, starting at row 2.
  constexpr size_t row6 = (6 - 2) * 15;
  patch.palette_words = {
      {row6 + 5, 0x1CEE}, {row6 + 6, 0x1089}, {row6 + 12, 0x18CD}};
  patch.sheets.emplace(0x22, std::move(pixels));
  profile.primary_world_override = std::move(patch);
}

}  // namespace yaze::zelda3::room_preview_rules
#endif  // YAZE_HACKS_ORACLE_ROOM_PREVIEW_RULES_H_
