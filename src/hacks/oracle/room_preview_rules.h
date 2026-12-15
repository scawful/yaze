#ifndef YAZE_HACKS_ORACLE_ROOM_PREVIEW_RULES_H_
#define YAZE_HACKS_ORACLE_ROOM_PREVIEW_RULES_H_

#include <algorithm>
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
inline constexpr std::string_view kWallSelectorPowerStair =
    "2f653b373a99e076a3be98319928a1ad3784893a6a2c523584ad9c3ce0d88c85";
// Oracle 997398fc7 changed animated BG uploads after the selector tables.
// Its wrapper calls the new force-blank routine in this revision only.
inline constexpr std::string_view kWallSelectorCurrent =
    "465eaee75ec6daf8261ac9418c8a7c22ffbe3980d655e4b39e7ed4b87fad828c";

inline bool MatchesWallSelectorHash(std::string_view sha256) {
  return sha256 == kWallSelector || sha256 == kWallSelectorPowerStair ||
         sha256 == kWallSelectorCurrent;
}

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
  return selector.ok() && MatchesWallSelectorHash(*selector);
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

struct CompiledRoomSheetEntry {
  uint8_t remap_from = 0;
  uint32_t stream_snes = 0;
};

namespace detail {

inline uint16_t ReadLe16(const std::vector<uint8_t>& bytes, size_t offset) {
  return static_cast<uint16_t>(bytes[offset]) |
         (static_cast<uint16_t>(bytes[offset + 1]) << 8);
}

inline uint32_t ReadLe24(const std::vector<uint8_t>& bytes, size_t offset) {
  return static_cast<uint32_t>(bytes[offset]) |
         (static_cast<uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<uint32_t>(bytes[offset + 2]) << 16);
}

inline bool TryLoRomSpan(const std::vector<uint8_t>& bytes, uint32_t snes,
                         size_t count, size_t* out_pc) {
  const uint8_t bank = static_cast<uint8_t>((snes >> 16) & 0xFFu);
  const uint16_t addr = static_cast<uint16_t>(snes & 0xFFFFu);
  if (bank == 0x7Eu || bank == 0x7Fu || addr < 0x8000u)
    return false;
  if (count > 0x10000u - static_cast<size_t>(addr))
    return false;
  const size_t pc = static_cast<size_t>(bank & 0x7Fu) * 0x8000u +
                    static_cast<size_t>(addr - 0x8000u);
  if (pc > bytes.size() || count > bytes.size() - pc)
    return false;
  if (out_pc != nullptr)
    *out_pc = pc;
  return true;
}

}  // namespace detail

// Decode the unguarded WallSel_RoomSheetTable scan inside WallSel_RemapBg
// (reached via $00:E78F -> GfxSheet_GetPtr_BgCA -> JSL WallSel_RemapBg).
// These entries run before the $7EF3CA == $40 Abyss guard in WallSel_RemapBg
// and are not carried by the WSR3 descriptor.
inline std::vector<CompiledRoomSheetEntry> CompiledRoomSheetTableEntries(
    const std::vector<uint8_t>& bytes, int room) {
  std::vector<CompiledRoomSheetEntry> entries;
  if (room < 0 || room > 0xFFFF || bytes.size() < 0x6793 ||
      bytes[0x678F] != 0x22) {
    return entries;
  }
  size_t bg_pc = 0;
  if (!detail::TryLoRomSpan(bytes, detail::ReadLe24(bytes, 0x6790), 9, &bg_pc))
    return entries;
  const size_t bg_limit = std::min(bytes.size(), bg_pc + 64);
  size_t remap_pc = 0;
  for (size_t p = bg_pc; p + 9 <= bg_limit; ++p) {
    if (bytes[p] == 0x22 && bytes[p + 4] == 0xC2 && bytes[p + 5] == 0x10 &&
        bytes[p + 6] == 0xFA && bytes[p + 7] == 0x28 && bytes[p + 8] == 0x6B) {
      if (detail::TryLoRomSpan(bytes, detail::ReadLe24(bytes, p + 1), 71,
                               &remap_pc)) {
        break;
      }
    }
  }
  if (remap_pc == 0)
    return entries;
  if (bytes[remap_pc] != 0xAF || bytes[remap_pc + 1] != 0x1B ||
      bytes[remap_pc + 2] != 0x00 || bytes[remap_pc + 3] != 0x7E ||
      bytes[remap_pc + 4] != 0xD0 || bytes[remap_pc + 5] != 0x01 ||
      bytes[remap_pc + 6] != 0x6B || bytes[remap_pc + 7] != 0x5A ||
      bytes[remap_pc + 8] != 0xDA || bytes[remap_pc + 9] != 0xE0 ||
      bytes[remap_pc + 10] != 0x00 || bytes[remap_pc + 11] != 0x01 ||
      bytes[remap_pc + 12] != 0xB0 || bytes[remap_pc + 14] != 0xA2 ||
      bytes[remap_pc + 15] != 0x00 || bytes[remap_pc + 16] != 0x00 ||
      bytes[remap_pc + 17] != 0xE0 || bytes[remap_pc + 20] != 0xB0 ||
      bytes[remap_pc + 22] != 0xAF || bytes[remap_pc + 23] != 0xA0 ||
      bytes[remap_pc + 24] != 0x00 || bytes[remap_pc + 25] != 0x7E ||
      bytes[remap_pc + 26] != 0xDF || bytes[remap_pc + 30] != 0xD0 ||
      bytes[remap_pc + 32] != 0xAF || bytes[remap_pc + 33] != 0xA1 ||
      bytes[remap_pc + 34] != 0x00 || bytes[remap_pc + 35] != 0x7E ||
      bytes[remap_pc + 36] != 0xDF || bytes[remap_pc + 40] != 0xD0 ||
      bytes[remap_pc + 42] != 0xA3 || bytes[remap_pc + 43] != 0x01 ||
      bytes[remap_pc + 44] != 0xDF || bytes[remap_pc + 48] != 0xD0 ||
      bytes[remap_pc + 50] != 0xBF || bytes[remap_pc + 54] != 0x85 ||
      bytes[remap_pc + 55] != 0xC8 || bytes[remap_pc + 56] != 0xBF ||
      bytes[remap_pc + 60] != 0x85 || bytes[remap_pc + 61] != 0xC9 ||
      bytes[remap_pc + 62] != 0xBF || bytes[remap_pc + 66] != 0x85 ||
      bytes[remap_pc + 67] != 0xCA || bytes[remap_pc + 68] != 0xFA ||
      bytes[remap_pc + 69] != 0x7A || bytes[remap_pc + 70] != 0x6B) {
    return entries;
  }
  const uint16_t table_bytes = detail::ReadLe16(bytes, remap_pc + 18);
  const uint32_t table_snes = detail::ReadLe24(bytes, remap_pc + 27);
  if (table_bytes == 0 || (table_bytes % 6) != 0 ||
      detail::ReadLe24(bytes, remap_pc + 37) != table_snes + 1 ||
      detail::ReadLe24(bytes, remap_pc + 45) != table_snes + 2 ||
      detail::ReadLe24(bytes, remap_pc + 51) != table_snes + 3 ||
      detail::ReadLe24(bytes, remap_pc + 57) != table_snes + 4 ||
      detail::ReadLe24(bytes, remap_pc + 63) != table_snes + 5) {
    return entries;
  }
  size_t table_pc = 0;
  if (!detail::TryLoRomSpan(bytes, table_snes, table_bytes, &table_pc))
    return entries;
  for (size_t off = 0; off < table_bytes; off += 6) {
    if (detail::ReadLe16(bytes, table_pc + off) ==
        static_cast<uint16_t>(room)) {
      entries.push_back(
          CompiledRoomSheetEntry{bytes[table_pc + off + 2],
                                 detail::ReadLe24(bytes, table_pc + off + 3)});
    }
  }
  return entries;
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

inline constexpr std::string_view kSpillwayKit =
    "21e0d652a42f51efc83bbe310f9286c7f3beeac2dba33606b84a80d1035f8ec9";
inline constexpr std::string_view kSpillwayWrapper =
    "8f4d92ec45ea0c1f5563ebb46d3aa0623bdc85c52434481e7f0a1bd508aa6ecc";
inline constexpr std::string_view kSpillwayWrapperAlternate =
    "400a2abebf2920b0a8b488d8e1f30f0d50ff71dd127e495b6e2f519ee496e6fc";
inline constexpr std::string_view kSpillwayWrapperForceBlank =
    "f2cd53cc8f5cc5f88163d63708c8e48e1e104d973fe3f71e031bdca36fd793a5";

inline bool MatchesProjectSelectorHashes(std::string_view name,
                                         std::string_view kit,
                                         std::string_view kit_sha256,
                                         std::string_view selector_sha256,
                                         std::string_view wrapper_sha256) {
  if (name != "d4_zora_dark" || kit != "zora_dark_v10" ||
      kit_sha256 != kSpillwayKit || !MatchesWallSelectorHash(selector_sha256)) {
    return false;
  }
  if (selector_sha256 == kWallSelectorCurrent) {
    return wrapper_sha256 == kSpillwayWrapperForceBlank;
  }
  return wrapper_sha256 == kSpillwayWrapper ||
         wrapper_sha256 == kSpillwayWrapperAlternate;
}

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
  return definition.ok() && selector.ok() && wrapper.ok() &&
         MatchesProjectSelectorHashes(name, kit, *definition, *selector,
                                      *wrapper);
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
