#include "zelda3/overworld/oosv_overlay_table.h"

#include <cstring>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/gfx/util/compression.h"
#include "zelda3/overworld/oosv_overlay_aliases.h"

namespace yaze::zelda3 {

namespace {

constexpr uint16_t kMaxOosvSlots = 256;

uint16_t ReadLe16(std::span<const uint8_t> bytes, size_t offset) {
  return static_cast<uint16_t>(bytes[offset] |
                               (static_cast<uint16_t>(bytes[offset + 1]) << 8));
}

uint32_t ReadLe24(std::span<const uint8_t> bytes, size_t offset) {
  return static_cast<uint32_t>(bytes[offset]) |
         (static_cast<uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<uint32_t>(bytes[offset + 2]) << 16);
}

absl::StatusOr<uint32_t> LoRomSnesToPcChecked(uint32_t snes, size_t rom_size,
                                              size_t span_bytes,
                                              const char* label) {
  if ((snes & 0x8000u) == 0) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "OOSV %s address $%06X is not a valid LoROM address", label, snes));
  }
  const uint32_t pc = ((snes & 0x7F0000u) >> 1) | (snes & 0x7FFFu);
  if (pc > rom_size || span_bytes > rom_size - pc) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "OOSV %s ($%06X -> PC 0x%06X, %zu bytes) exceeds ROM size 0x%zX", label,
        snes, pc, span_bytes, rom_size));
  }
  return pc;
}

}  // namespace

bool HasOosvMagic(std::span<const uint8_t> rom_bytes) {
  if (rom_bytes.size() < kOosvHeaderPc + kOosvMagic.size()) {
    return false;
  }
  return std::memcmp(rom_bytes.data() + kOosvHeaderPc, kOosvMagic.data(),
                     kOosvMagic.size()) == 0;
}

bool HasOosvMagic(const Rom& rom) {
  return HasOosvMagic(std::span<const uint8_t>(rom.data(), rom.size()));
}

absl::StatusOr<std::optional<OosvOverlayHeader>> InspectOosvHeader(
    std::span<const uint8_t> rom_bytes) {
  if (!HasOosvMagic(rom_bytes)) {
    return std::nullopt;
  }
  if (rom_bytes.size() < kOosvHeaderPc + kOosvHeaderSize) {
    return absl::InvalidArgumentError(
        "OOSV header at PC 0x2EE000 is truncated");
  }

  OosvOverlayHeader header;
  header.present = true;
  header.version = ReadLe16(rom_bytes, kOosvHeaderPc + 0x04);
  if (header.version != kOosvSupportedVersion) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unsupported OOSV version %u (expected %u)",
                        header.version, kOosvSupportedVersion));
  }

  header.slot_count = ReadLe16(rom_bytes, kOosvHeaderPc + 0x06);
  if (header.slot_count == 0 || header.slot_count > kMaxOosvSlots) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid OOSV slot_count %u (expected 1..%u)",
                        header.slot_count, kMaxOosvSlots));
  }

  header.base_overlay_id = ReadLe16(rom_bytes, kOosvHeaderPc + 0x08);
  header.profile_stride = ReadLe16(rom_bytes, kOosvHeaderPc + 0x0A);
  if (header.profile_stride != kOosvProfileSize) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unsupported OOSV profile_stride %u (expected %u)",
                        header.profile_stride, kOosvProfileSize));
  }
  header.flags = ReadLe16(rom_bytes, kOosvHeaderPc + 0x0C);

  const uint8_t high_pad = rom_bytes[kOosvHeaderPc + 0x13];
  const uint8_t low_pad = rom_bytes[kOosvHeaderPc + 0x17];
  const uint8_t prof_pad = rom_bytes[kOosvHeaderPc + 0x1B];
  if (high_pad != 0 || low_pad != 0 || prof_pad != 0) {
    return absl::InvalidArgumentError(
        "OOSV pointer fields must have zero high pad byte");
  }

  header.map32_high_ptrs_snes = ReadLe24(rom_bytes, kOosvHeaderPc + 0x10);
  header.map32_low_ptrs_snes = ReadLe24(rom_bytes, kOosvHeaderPc + 0x14);
  header.profiles_ptr_snes = ReadLe24(rom_bytes, kOosvHeaderPc + 0x18);

  const size_t ptr_table_bytes = static_cast<size_t>(header.slot_count) * 3;
  auto high_table_pc =
      LoRomSnesToPcChecked(header.map32_high_ptrs_snes, rom_bytes.size(),
                           ptr_table_bytes, "map32_high_ptrs");
  if (!high_table_pc.ok()) {
    return high_table_pc.status();
  }
  header.map32_high_ptrs_pc = *high_table_pc;

  auto low_table_pc =
      LoRomSnesToPcChecked(header.map32_low_ptrs_snes, rom_bytes.size(),
                           ptr_table_bytes, "map32_low_ptrs");
  if (!low_table_pc.ok()) {
    return low_table_pc.status();
  }
  header.map32_low_ptrs_pc = *low_table_pc;

  if (header.profiles_ptr_snes != 0) {
    const size_t profile_table_bytes =
        static_cast<size_t>(header.slot_count) * header.profile_stride;
    auto prof_pc =
        LoRomSnesToPcChecked(header.profiles_ptr_snes, rom_bytes.size(),
                             profile_table_bytes, "profiles_ptr");
    if (!prof_pc.ok()) {
      return prof_pc.status();
    }
    header.profiles_ptr_pc = *prof_pc;
  }

  header.entries.reserve(header.slot_count);
  for (uint16_t i = 0; i < header.slot_count; ++i) {
    OosvOverlayEntry entry;
    entry.overlay_id = static_cast<uint16_t>(header.base_overlay_id + i);
    entry.high_snes = ReadLe24(rom_bytes, header.map32_high_ptrs_pc + i * 3);
    entry.low_snes = ReadLe24(rom_bytes, header.map32_low_ptrs_pc + i * 3);

    if ((entry.high_snes == 0) != (entry.low_snes == 0)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("OOSV slot 0x%02X has half-populated Map32 pointers "
                          "(high=$%06X, low=$%06X)",
                          entry.overlay_id, entry.high_snes, entry.low_snes));
    }
    if (entry.high_snes != 0) {
      auto high_pc = LoRomSnesToPcChecked(entry.high_snes, rom_bytes.size(), 1,
                                          "overlay high stream");
      if (!high_pc.ok()) {
        return high_pc.status();
      }
      auto low_pc = LoRomSnesToPcChecked(entry.low_snes, rom_bytes.size(), 1,
                                         "overlay low stream");
      if (!low_pc.ok()) {
        return low_pc.status();
      }
      entry.high_pc = *high_pc;
      entry.low_pc = *low_pc;
      entry.populated = true;
    }

    if (header.profiles_ptr_snes != 0) {
      const size_t p_off = header.profiles_ptr_pc +
                           static_cast<size_t>(i) * header.profile_stride;
      entry.profile.cgadsub = rom_bytes[p_off + 0];
      entry.profile.cgwsel = rom_bytes[p_off + 1];
      entry.profile.scroll_mode = rom_bytes[p_off + 2];
      entry.profile.drift_vx = static_cast<int8_t>(rom_bytes[p_off + 3]);
      entry.profile.drift_vy = static_cast<int8_t>(rom_bytes[p_off + 4]);
      entry.profile.hdma_preset = rom_bytes[p_off + 5];
      entry.profile.coldata_preset = rom_bytes[p_off + 6];
      entry.profile.flags = rom_bytes[p_off + 7];
    }

    header.entries.push_back(entry);
  }

  return header;
}

absl::StatusOr<std::optional<OosvOverlayHeader>> InspectOosvHeader(
    const Rom& rom) {
  return InspectOosvHeader(std::span<const uint8_t>(rom.data(), rom.size()));
}

absl::StatusOr<std::array<uint16_t, 256>> DecodeOosvOverlayTile32(
    std::span<const uint8_t> rom_bytes, const OosvOverlayEntry& entry) {
  if (!entry.populated) {
    return absl::NotFoundError(absl::StrFormat(
        "OOSV overlay 0x%02X is not populated", entry.overlay_id));
  }
  if (entry.high_pc >= rom_bytes.size() || entry.low_pc >= rom_bytes.size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "OOSV overlay 0x%02X stream pointers (high=0x%06X, low=0x%06X) "
        "exceed ROM size 0x%zX",
        entry.overlay_id, entry.high_pc, entry.low_pc, rom_bytes.size()));
  }

  int low_size = 0;
  int high_size = 0;
  auto low_bytes =
      gfx::HyruleMagicDecompress(rom_bytes.data() + entry.low_pc, &low_size, 1,
                                 rom_bytes.size() - entry.low_pc);
  auto high_bytes =
      gfx::HyruleMagicDecompress(rom_bytes.data() + entry.high_pc, &high_size,
                                 1, rom_bytes.size() - entry.high_pc);
  if (low_bytes.size() < 256 || high_bytes.size() < 256) {
    return absl::DataLossError(absl::StrFormat(
        "OOSV overlay 0x%02X decompressed to fewer than 256 Map32 entries "
        "(low=%zu, high=%zu)",
        entry.overlay_id, low_bytes.size(), high_bytes.size()));
  }

  std::array<uint16_t, 256> tile32{};
  for (size_t i = 0; i < 256; ++i) {
    tile32[i] =
        static_cast<uint16_t>((static_cast<uint16_t>(high_bytes[i]) << 8) |
                              static_cast<uint16_t>(low_bytes[i]));
  }
  return tile32;
}

absl::StatusOr<std::array<uint16_t, 256>> DecodeOosvOverlayTile32(
    const Rom& rom, const OosvOverlayEntry& entry) {
  return DecodeOosvOverlayTile32(
      std::span<const uint8_t>(rom.data(), rom.size()), entry);
}

namespace {

constexpr uint32_t kDefaultMap32HighTablePc = 0x1794Du;
constexpr uint32_t kDefaultMap32LowTablePc = 0x17B2Du;
constexpr int kDefaultMapCount = 0xA0;

bool StreamPcHitsSpan(uint32_t stream_pc, uint32_t base_pc, int span_bytes) {
  if (span_bytes > 0) {
    return stream_pc >= base_pc && static_cast<uint64_t>(stream_pc) <
                                       static_cast<uint64_t>(base_pc) +
                                           static_cast<uint64_t>(span_bytes);
  }
  return stream_pc == base_pc;
}

bool TryLoRomSnesToPc(uint32_t snes, size_t rom_size, uint32_t* out_pc) {
  if ((snes & 0x8000u) == 0) {
    return false;
  }
  const uint32_t pc = ((snes & 0x7F0000u) >> 1) | (snes & 0x7FFFu);
  if (pc >= rom_size) {
    return false;
  }
  *out_pc = pc;
  return true;
}

}  // namespace

std::vector<OosvOverlayAlias> DetectOosvPhysicalMapAliases(
    std::span<const uint8_t> rom_bytes, const OosvOverlayHeader& header,
    std::span<const OosvPhysicalMapStreams> physical_maps) {
  std::vector<OosvOverlayAlias> aliases;
  if (!header.relocated_active()) {
    return aliases;
  }

  std::vector<OosvPhysicalMapStreams> default_maps;
  if (physical_maps.empty()) {
    default_maps.reserve(kDefaultMapCount);
    for (int map_id = 0; map_id < kDefaultMapCount; ++map_id) {
      OosvPhysicalMapStreams entry;
      entry.map_id = map_id;
      const size_t hi_off =
          kDefaultMap32HighTablePc + static_cast<size_t>(map_id) * 3;
      const size_t lo_off =
          kDefaultMap32LowTablePc + static_cast<size_t>(map_id) * 3;
      if (hi_off + 3 <= rom_bytes.size()) {
        entry.high_valid = TryLoRomSnesToPc(ReadLe24(rom_bytes, hi_off),
                                            rom_bytes.size(), &entry.high_pc);
      }
      if (lo_off + 3 <= rom_bytes.size()) {
        entry.low_valid = TryLoRomSnesToPc(ReadLe24(rom_bytes, lo_off),
                                           rom_bytes.size(), &entry.low_pc);
      }
      if (entry.high_valid || entry.low_valid) {
        default_maps.push_back(entry);
      }
    }
    physical_maps = default_maps;
  }

  for (const auto& entry : header.entries) {
    if (!entry.populated) {
      continue;
    }
    for (const auto& map : physical_maps) {
      const bool high_aliased =
          (map.high_valid &&
           StreamPcHitsSpan(entry.high_pc, map.high_pc, map.high_bytes)) ||
          (map.low_valid &&
           StreamPcHitsSpan(entry.high_pc, map.low_pc, map.low_bytes));
      const bool low_aliased =
          (map.high_valid &&
           StreamPcHitsSpan(entry.low_pc, map.high_pc, map.high_bytes)) ||
          (map.low_valid &&
           StreamPcHitsSpan(entry.low_pc, map.low_pc, map.low_bytes));
      if (high_aliased || low_aliased) {
        aliases.push_back({entry.overlay_id, map.map_id, high_aliased,
                           low_aliased, entry.high_pc, entry.low_pc,
                           map.high_pc, map.low_pc});
      }
    }
  }
  return aliases;
}

bool IsOosvOverlayAliased(uint16_t overlay_id,
                          std::span<const OosvOverlayAlias> aliases) {
  for (const auto& alias : aliases) {
    if (alias.overlay_id == overlay_id) {
      return true;
    }
  }
  return false;
}

std::string FormatOosvAliasSummary(std::span<const OosvOverlayAlias> aliases) {
  std::vector<std::string> parts;
  parts.reserve(aliases.size());
  for (const auto& alias : aliases) {
    const char* planes = (alias.high_aliased && alias.low_aliased)
                             ? "high+low"
                             : (alias.high_aliased ? "high" : "low");
    parts.push_back(absl::StrFormat("overlay $%02X -> map $%02X (%s)",
                                    alias.overlay_id, alias.physical_map,
                                    planes));
  }
  return absl::StrJoin(parts, ", ");
}

}  // namespace yaze::zelda3
