#ifndef YAZE_ROM_OOST_TILE16_LAYOUT_H_
#define YAZE_ROM_OOST_TILE16_LAYOUT_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
namespace yaze::rom {
struct LyraLayoutInspection;
}

namespace yaze::zelda3 {

// =============================================================================
// OOST v1: Per-World Overworld Tile16 Bank Metadata Header
// =============================================================================
// Located in the Bank $0F metadata tail right after OOSR v2
// ExpandedRooms_ExtMessageIds ($0F:FEF0..$0F:FF0F):
//   SNES $0F:FF10..$0F:FF2F  (PC 0x07FF10..0x07FF2F, 32 bytes)
//
// Binary layout (little-endian, matches Overworld/abyss_tile16_bank.asm):
//   +0x00 (4B): "OOST" ASCII magic ($4F, $4F, $53, $54; LE u32 0x54534F4F)
//   +0x04 (2B): version = 0x0001
//   +0x06 (2B): flags
//                 bit 0 (0x0001): WORLD1_ACTIVE (DW / Eon Abyss $40..$7F uses
//                                 World-1 bank; if 0, falls back to world0)
//                 bit 1 (0x0002): WORLD2_ACTIVE (SW $80..$BF dedicated bank)
//                 bit 2 (0x0004): WORLD1_SPLIT_16K (World-1 is split across two
//                                 16 KiB half-banks: entries 0x000..0x7FF at
//                                 world1_snes and 0x800..0xFFF at
//                                 world1_hi_snes; if 0, contiguous 32 KiB)
//                 bit 3 (0x0008): WORLD2_SPLIT_16K (World-2 is split across two
//                                 16 KiB half-banks: entries 0x000..0x7FF at
//                                 world2_snes and 0x800..0xFFF at
//                                 world2_hi_snes; if 0, contiguous 32 KiB)
//                 bits 4..15: reserved (must be 0)
//   +0x08 (2B): tile16_count = 0x1000 (4096 entries = 32 KiB total)
//   +0x0A (1B): world_count = 3 (0=LW, 1=DW, 2=SW)
//   +0x0B (1B): reserved (0)
//   +0x0C (4B): world0_snes (24-bit LoROM addr + $00 pad, e.g. $003D8000)
//   +0x10 (4B): world1_snes (24-bit LoROM addr + $00 pad, default $0064C000 =
//                            low 2048 entries 0x000..0x7FF when split)
//   +0x14 (4B): world2_snes (24-bit LoROM addr + $00 pad, default $0021C000 =
//                            low 2048 entries 0x000..0x7FF when split, or
//                            $003D8000 / 0 when inactive)
//   +0x18 (4B): world1_hi_snes (24-bit LoROM addr + $00 pad, default $0067C000
//                               = high 2048 entries 0x800..0xFFF when
//                               WORLD1_SPLIT_16K is set; 0 when contiguous)
//   +0x1C (4B): world2_hi_snes (24-bit LoROM addr + $00 pad, default $0024C000
//                               = high 2048 entries 0x800..0xFFF when
//                               WORLD2_SPLIT_16K is set; 0 when contiguous)

inline constexpr uint32_t kOostHeaderSnes = 0x0FFF10u;
inline constexpr uint32_t kOostHeaderPc = 0x07FF10u;
inline constexpr size_t kOostHeaderSize = 32;
inline constexpr std::array<uint8_t, 4> kOostMagic = {0x4F, 0x4F, 0x53, 0x54};
inline constexpr uint16_t kOostSupportedVersion = 1;

inline constexpr uint16_t kOostFlagWorld1Active = 0x0001u;
inline constexpr uint16_t kOostFlagWorld2Active = 0x0002u;
inline constexpr uint16_t kOostFlagWorld1Split16K = 0x0004u;
inline constexpr uint16_t kOostFlagWorld2Split16K = 0x0008u;
inline constexpr uint16_t kOostSupportedFlagsMask =
    kOostFlagWorld1Active | kOostFlagWorld2Active | kOostFlagWorld1Split16K |
    kOostFlagWorld2Split16K;

inline constexpr uint16_t kOostDefaultTile16Count = 0x1000u;
inline constexpr uint16_t kOostSplitHalfCount = 0x0800u;
inline constexpr uint8_t kOostDefaultWorldCount = 3u;
inline constexpr uint32_t kOostDefaultWorld0Snes = 0x003D8000u;
inline constexpr uint32_t kOostDefaultWorld1Snes = 0x0064C000u;
inline constexpr uint32_t kOostDefaultWorld1HiSnes = 0x0067C000u;
inline constexpr uint32_t kOostDefaultWorld2Snes = 0x003D8000u;
inline constexpr uint32_t kOostDefaultWorld2LoSnes = 0x0021C000u;
inline constexpr uint32_t kOostDefaultWorld2HiSnes = 0x0024C000u;
inline constexpr uint32_t kOostDefaultWorld0Pc = 0x1E8000u;
inline constexpr uint32_t kOostDefaultWorld1Pc = 0x324000u;
inline constexpr uint32_t kOostDefaultWorld1HiPc = 0x33C000u;
inline constexpr uint32_t kOostDefaultWorld2LoPc = 0x10C000u;
inline constexpr uint32_t kOostDefaultWorld2HiPc = 0x124000u;

struct OostTile16BankHeader {
  bool present = false;
  uint16_t version = kOostSupportedVersion;
  uint16_t flags = kOostFlagWorld1Split16K;
  uint16_t tile16_count = kOostDefaultTile16Count;
  uint8_t world_count = kOostDefaultWorldCount;

  uint32_t world0_snes = kOostDefaultWorld0Snes;
  uint32_t world1_snes = kOostDefaultWorld1Snes;
  uint32_t world2_snes = kOostDefaultWorld2Snes;
  uint32_t world1_hi_snes = kOostDefaultWorld1HiSnes;
  uint32_t world2_hi_snes = 0u;

  uint32_t world0_pc = kOostDefaultWorld0Pc;
  uint32_t world1_pc = kOostDefaultWorld1Pc;
  uint32_t world2_pc = kOostDefaultWorld0Pc;
  uint32_t world1_hi_pc = kOostDefaultWorld1HiPc;
  uint32_t world2_hi_pc = kOostDefaultWorld0Pc;

  bool world1_split_16k() const {
    return (flags & kOostFlagWorld1Split16K) != 0;
  }

  bool world2_split_16k() const {
    return (flags & kOostFlagWorld2Split16K) != 0;
  }

  bool world1_active() const {
    if (!present || (flags & kOostFlagWorld1Active) == 0 || world1_snes == 0) {
      return false;
    }
    if (world1_split_16k()) {
      return (tile16_count <= kOostSplitHalfCount || world1_hi_snes != 0) &&
             world1_pc != world0_pc;
    }
    return world1_pc != world0_pc;
  }

  bool world2_active() const {
    if (!present || (flags & kOostFlagWorld2Active) == 0 || world2_snes == 0) {
      return false;
    }
    if (world2_split_16k()) {
      return (tile16_count <= kOostSplitHalfCount ||
              (world2_hi_snes != 0 && world2_hi_pc != world0_pc)) &&
             world2_pc != world0_pc;
    }
    return world2_pc != world0_pc;
  }

  bool HasDedicatedBankForWorld(int world) const {
    if (world == 1) {
      return world1_active();
    }
    if (world == 2) {
      return world2_active();
    }
    return false;
  }

  uint32_t TablePcForWorld(int world, uint32_t fallback_pc) const {
    if (!present) {
      return fallback_pc;
    }
    if (world == 1 && world1_active()) {
      return world1_pc;
    }
    if (world == 2 && world2_active()) {
      return world2_pc;
    }
    return world0_snes != 0 ? world0_pc : fallback_pc;
  }

  uint32_t TableSnesForWorld(int world, uint32_t fallback_snes) const {
    if (!present) {
      return fallback_snes;
    }
    if (world == 1 && world1_active()) {
      return world1_snes;
    }
    if (world == 2 && world2_active()) {
      return world2_snes;
    }
    return world0_snes != 0 ? world0_snes : fallback_snes;
  }

  uint32_t TableByteSize() const {
    return static_cast<uint32_t>(tile16_count) * 8u;
  }

  // Returns the 1 (contiguous) or 2 (split 2x16 KiB) PC byte spans [begin, end)
  // owned by the World-1 Tile16 table.
  std::vector<std::pair<uint32_t, uint32_t>> World1PcSpans() const {
    if (!world1_active()) {
      return {};
    }
    if (world1_split_16k()) {
      const uint32_t lo_count =
          std::min<uint32_t>(tile16_count, kOostSplitHalfCount);
      const uint32_t hi_count =
          tile16_count > kOostSplitHalfCount
              ? static_cast<uint32_t>(tile16_count - kOostSplitHalfCount)
              : 0u;
      std::vector<std::pair<uint32_t, uint32_t>> spans;
      spans.emplace_back(world1_pc, world1_pc + lo_count * 8u);
      if (hi_count > 0) {
        spans.emplace_back(world1_hi_pc, world1_hi_pc + hi_count * 8u);
      }
      return spans;
    }
    return {{world1_pc, world1_pc + TableByteSize()}};
  }

  // Returns the 1 (contiguous) or 2 (split 2x16 KiB) PC byte spans [begin, end)
  // owned by the World-2 Tile16 table.
  std::vector<std::pair<uint32_t, uint32_t>> World2PcSpans() const {
    if (!world2_active()) {
      return {};
    }
    if (world2_split_16k()) {
      const uint32_t lo_count =
          std::min<uint32_t>(tile16_count, kOostSplitHalfCount);
      const uint32_t hi_count =
          tile16_count > kOostSplitHalfCount
              ? static_cast<uint32_t>(tile16_count - kOostSplitHalfCount)
              : 0u;
      std::vector<std::pair<uint32_t, uint32_t>> spans;
      spans.emplace_back(world2_pc, world2_pc + lo_count * 8u);
      if (hi_count > 0) {
        spans.emplace_back(world2_hi_pc, world2_hi_pc + hi_count * 8u);
      }
      return spans;
    }
    return {{world2_pc, world2_pc + TableByteSize()}};
  }
};

// Decodes and validates all active banks as a single layout. A native directory
// is inspected only when the image carries OOST magic; callers that already
// validated a native directory can supply it to avoid a second inspection.
absl::StatusOr<std::optional<OostTile16BankHeader>> InspectOostTile16Layout(
    std::span<const uint8_t> image,
    const rom::LyraLayoutInspection* known_layout = nullptr);

}  // namespace yaze::zelda3

#endif  // YAZE_ROM_OOST_TILE16_LAYOUT_H_
