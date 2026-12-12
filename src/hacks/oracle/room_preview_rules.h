#ifndef YAZE_HACKS_ORACLE_ROOM_PREVIEW_RULES_H_
#define YAZE_HACKS_ORACLE_ROOM_PREVIEW_RULES_H_

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/source_artifact_publisher.h"
#include "hacks/oracle/abyss_gbc_style.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"

namespace yaze::zelda3::room_preview_rules {

inline constexpr std::string_view kWallSelector =
    "14cc74690001b57d1abdd48d8e7da7bc47d7ff8ed9e5f7bc284b7e246f90f044";

// WKPM describes the ordinary room table, but not WallSel_Common's
// world-specific branches. Only interpret the extra table when both hooks,
// the dispatcher and its WKPM table addresses match the verified revision.
// Read the bindings from the image, not a second list of shared rooms.
inline std::optional<uint8_t> CompiledAbyssProfile(
    const std::vector<uint8_t>& bytes, const DungeonWallKitMetadata& meta,
    int room) {
  constexpr size_t kSub1 = 0x226EDD;
  constexpr size_t kDispatchEnd = 0x226FB6;
  constexpr size_t kTable = 0x226288;
  constexpr size_t kEnd = 0x22629F;
  if (bytes.size() < kDispatchEnd || room < 0 || room >= meta.room_count ||
      meta.room_profile.pc != 0x226138 || meta.room_count != 0x150 ||
      meta.profile_base.pc != kEnd || meta.sub1_class.pc != 0x226000 ||
      meta.sub2_class.pc != 0x2260F8 || meta.slot_src.pc != 0x344000 ||
      meta.slot_len.pc != 0x3457B8 || meta.data.pc != 0x31B000 ||
      meta.profile_count != 46) {
    return std::nullopt;
  }
  const auto* data = reinterpret_cast<const char*>(bytes.data());
  std::string dispatch(data + 0x8979, 4);
  dispatch.append(data + 0x89AE, 4);
  dispatch.append(data + kSub1, kDispatchEnd - kSub1);
  if (core::ComputeSourceArtifactSha256(dispatch) !=
      "ca6553a8d37dca10e193a875d175a957a0654fb63ccec6bd47cd98eeb69e98af")
    return std::nullopt;

  // The verified code branches before the scan for the finale and $AC.
  if (room == 0 || room == 0x10)
    return 0;
  if (room == 0xAC)
    return 4;
  std::optional<uint8_t> selected;
  for (size_t pos = kTable; pos + 1 < kEnd; pos += 3) {
    const int id = bytes[pos] | (bytes[pos + 1] << 8);
    if (id == 0xFFFF)
      return selected;
    if (pos + 2 >= kEnd || id >= meta.room_count || bytes[pos + 2] == 0 ||
        bytes[pos + 2] > meta.profile_count)
      return std::nullopt;
    if (id == room && !selected)
      selected = bytes[pos + 2];
  }
  return std::nullopt;
}

// Verify HeaderGfx independently. The raw entrance rows alone cannot
// describe the volcanic reload in the alternate world.
inline bool MatchesAbyssHeader(const std::vector<uint8_t>& bytes) {
  if (bytes.size() < 0x2271FA)
    return false;
  const auto* data = reinterpret_cast<const char*>(bytes.data());
  std::string header(data + 0xB641, 4);
  header.append(data + 0x227139, 0x2271FA - 0x227139);
  return core::ComputeSourceArtifactSha256(header) ==
         "97215558dc7c954d4bb12c8ef708620d2b74c4d428eed95f6202d86f81f75976";
}

inline bool MatchesProjectWallSelector(const std::filesystem::path& code) {
  const auto selector = core::ComputeSourceArtifactFileSha256(
      code / "Dungeons" / "wall_profile_selector.asm");
  return selector.ok() && *selector == kWallSelector;
}

// The caller selects the alternate world. Require the matching pre-crystal
// graphics branch independently of any user-selected style or palette.
inline std::optional<abyss_gbc::StyleView::Header> AbyssHeader(
    int room, const std::vector<uint8_t>& bytes,
    const std::optional<DungeonWallKitMetadata>& metadata,
    const std::filesystem::path& code) {
  if (room != 0xAC)
    return std::nullopt;
  const bool verified =
      metadata ? CompiledAbyssProfile(bytes, *metadata, room) == 4 &&
                     MatchesAbyssHeader(bytes)
               : !code.empty() && MatchesProjectWallSelector(code);
  if (!verified)
    return std::nullopt;
  return abyss_gbc::StyleView::Header{0x0D, 0x0D, 0x18};
}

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
  constexpr std::string_view kWrapper =
      "8f4d92ec45ea0c1f5563ebb46d3aa0623bdc85c52434481e7f0a1bd508aa6ecc";
  constexpr std::string_view kAlternate =
      "400a2abebf2920b0a8b488d8e1f30f0d50ff71dd127e495b6e2f519ee496e6fc";
  return definition.ok() && *definition == kKit && selector.ok() &&
         *selector == kWallSelector && wrapper.ok() &&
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
