#ifndef YAZE_ZELDA3_OVERWORLD_OOSV_OVERLAY_TABLE_H_
#define YAZE_ZELDA3_OVERWORLD_OOSV_OVERLAY_TABLE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "rom/rom.h"

namespace yaze::zelda3 {

// =============================================================================
// OOSV v1: Relocated Subscreen Overlay Map32 & Profile Table
// =============================================================================
// Located in Bank $5D:
//   SNES $5D:E000..$5D:FBFF  (LoROM PC 0x2EE000..0x2EFBFF)
//
// Header (32 bytes, $5D:E000..$5D:E01F, little-endian):
//   +0x00 (4B): magic "OOSV" ($4F, $4F, $53, $56)
//   +0x04 (2B): version = 1 (u16 LE)
//   +0x06 (2B): slot_count = 16 ($0010, u16 LE)
//   +0x08 (2B): base_overlay_id = $0090 (u16 LE)
//   +0x0A (2B): profile_stride = 8 ($0008, u16 LE)
//   +0x0C (2B): flags (u16 LE; bit 0 = Map32 streams relocated/active,
//                              bit 1 = runtime profile table active)
//   +0x0E (2B): reserved0 = 0
//   +0x10 (4B): map32_high_ptrs (24-bit LoROM SNES ptr + $00 pad, e.g. $5D:E020)
//   +0x14 (4B): map32_low_ptrs  (24-bit LoROM SNES ptr + $00 pad, e.g. $5D:E050)
//   +0x18 (4B): profiles_ptr    (24-bit LoROM SNES ptr + $00 pad, e.g. $5D:E080)
//   +0x1C (4B): reserved1 = 0
//
// Tables:
//   - map32_high_ptrs: slot_count * 3 bytes (24-bit LoROM ptrs; $000000 = spare)
//   - map32_low_ptrs:  slot_count * 3 bytes (24-bit LoROM ptrs; $000000 = spare)
//   - profiles_ptr:    slot_count * 8 bytes:
//       [cgadsub, cgwsel, scroll_mode, drift_vx, drift_vy,
//        hdma_preset, coldata_preset, flags]
//       (profile flags: bit 0 = populated, bit 1 = backdrop-only)

inline constexpr uint32_t kOosvHeaderSnes = 0x5DE000u;
inline constexpr uint32_t kOosvHeaderPc = 0x2EE000u;
inline constexpr size_t kOosvHeaderSize = 32;
inline constexpr std::array<uint8_t, 4> kOosvMagic = {0x4F, 0x4F, 0x53, 0x56};
inline constexpr uint16_t kOosvSupportedVersion = 1;
inline constexpr uint16_t kOosvDefaultSlotCount = 16;
inline constexpr uint16_t kOosvDefaultBaseOverlayId = 0x0090u;
inline constexpr uint16_t kOosvProfileSize = 8;

inline constexpr uint16_t kOosvFlagMap32Relocated = 0x0001u;
inline constexpr uint16_t kOosvFlagProfilesActive = 0x0002u;

inline constexpr uint8_t kOosvProfileFlagPopulated = 0x01u;
inline constexpr uint8_t kOosvProfileFlagBackdropOnly = 0x02u;

struct OosvOverlayProfile {
  uint8_t cgadsub = 0;
  uint8_t cgwsel = 0;
  uint8_t scroll_mode = 0;
  int8_t drift_vx = 0;
  int8_t drift_vy = 0;
  uint8_t hdma_preset = 0;
  uint8_t coldata_preset = 0;
  uint8_t flags = 0;

  bool is_populated() const { return (flags & kOosvProfileFlagPopulated) != 0; }
  bool is_backdrop_only() const {
    return (flags & kOosvProfileFlagBackdropOnly) != 0;
  }
};

struct OosvOverlayEntry {
  uint16_t overlay_id = 0;
  bool populated = false;
  uint32_t high_snes = 0;
  uint32_t low_snes = 0;
  uint32_t high_pc = 0;
  uint32_t low_pc = 0;
  OosvOverlayProfile profile;
};

struct OosvOverlayHeader {
  bool present = false;
  uint16_t version = kOosvSupportedVersion;
  uint16_t slot_count = 0;
  uint16_t base_overlay_id = kOosvDefaultBaseOverlayId;
  uint16_t profile_stride = kOosvProfileSize;
  uint16_t flags = 0;
  uint32_t map32_high_ptrs_snes = 0;
  uint32_t map32_low_ptrs_snes = 0;
  uint32_t profiles_ptr_snes = 0;
  uint32_t map32_high_ptrs_pc = 0;
  uint32_t map32_low_ptrs_pc = 0;
  uint32_t profiles_ptr_pc = 0;
  std::vector<OosvOverlayEntry> entries;

  bool relocated_active() const {
    return present && (flags & kOosvFlagMap32Relocated) != 0;
  }

  bool profiles_active() const {
    return present && (flags & kOosvFlagProfilesActive) != 0;
  }

  const OosvOverlayEntry* FindEntry(uint16_t overlay_id) const {
    if (!relocated_active()) {
      return nullptr;
    }
    if (overlay_id < base_overlay_id) {
      return nullptr;
    }
    const size_t idx = static_cast<size_t>(overlay_id - base_overlay_id);
    if (idx >= entries.size()) {
      return nullptr;
    }
    const auto& entry = entries[idx];
    return entry.populated ? &entry : nullptr;
  }

  bool HasRelocatedOverlay(uint16_t overlay_id) const {
    return FindEntry(overlay_id) != nullptr;
  }
};

// Fast check for the "OOSV" magic bytes at PC 0x2EE000 ($5D:E000).
bool HasOosvMagic(std::span<const uint8_t> rom_bytes);
bool HasOosvMagic(const Rom& rom);

// Inspects the 32-byte OOSV v1 header at PC 0x2EE000 ($5D:E000) and its
// pointer/profile tables.
// Returns std::nullopt when no "OOSV" magic is present (vanilla/legacy ROMs).
// Returns InvalidArgumentError when "OOSV" magic is present but malformed or
// out of ROM bounds (fail-closed, matching OOST/OOSG/OOSO).
absl::StatusOr<std::optional<OosvOverlayHeader>> InspectOosvHeader(
    std::span<const uint8_t> rom_bytes);
absl::StatusOr<std::optional<OosvOverlayHeader>> InspectOosvHeader(
    const Rom& rom);

// Decompresses the LC-LZ2 High and Low Map32 streams for a populated OOSV
// entry into a 16x16 (256-entry) row-major Tile32 grid.
absl::StatusOr<std::array<uint16_t, 256>> DecodeOosvOverlayTile32(
    std::span<const uint8_t> rom_bytes, const OosvOverlayEntry& entry);
absl::StatusOr<std::array<uint16_t, 256>> DecodeOosvOverlayTile32(
    const Rom& rom, const OosvOverlayEntry& entry);

// Physical overworld map stream locations used to detect OOSV entries that
// still alias ordinary map storage instead of owning independent streams.
struct OosvPhysicalMapStreams {
  int map_id = 0;
  uint32_t high_pc = 0;
  uint32_t low_pc = 0;
  int high_bytes = 0;  // 0 means check exact pointer match only.
  int low_bytes = 0;   // 0 means check exact pointer match only.
  bool high_valid = false;
  bool low_valid = false;
};

struct OosvOverlayAlias {
  uint16_t overlay_id = 0;
  int physical_map = 0;
  bool high_aliased = false;
  bool low_aliased = false;
  uint32_t high_pc = 0;
  uint32_t low_pc = 0;
  uint32_t map_high_pc = 0;
  uint32_t map_low_pc = 0;
};

// Detects populated OOSV entries whose high or low stream PC matches or falls
// inside any physical overworld map stream (same-plane or cross-plane). When
// `physical_maps` is empty, reads the vanilla/ZS Map32 pointer tables at
// PC 0x1794D / 0x17B2D for maps $00-$9F.
std::vector<OosvOverlayAlias> DetectOosvPhysicalMapAliases(
    std::span<const uint8_t> rom_bytes, const OosvOverlayHeader& header,
    std::span<const OosvPhysicalMapStreams> physical_maps = {});

bool IsOosvOverlayAliased(uint16_t overlay_id,
                          std::span<const OosvOverlayAlias> aliases);

std::string FormatOosvAliasSummary(std::span<const OosvOverlayAlias> aliases);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_OVERWORLD_OOSV_OVERLAY_TABLE_H_
