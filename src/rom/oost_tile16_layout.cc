#include "rom/oost_tile16_layout.h"

#include <cstring>

#include "absl/strings/str_format.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "util/macro.h"

namespace yaze::zelda3 {
namespace {
uint16_t ReadLe16(const uint8_t* ptr) {
  return static_cast<uint16_t>(ptr[0]) | (static_cast<uint16_t>(ptr[1]) << 8);
}

uint32_t ReadLe24(const uint8_t* ptr) {
  return static_cast<uint32_t>(ptr[0]) | (static_cast<uint32_t>(ptr[1]) << 8) |
         (static_cast<uint32_t>(ptr[2]) << 16);
}

bool IsValidLoRomAddress(uint32_t snes) {
  const uint32_t bank = (snes >> 16) & 0xFFu;
  const uint32_t addr = snes & 0xFFFFu;
  if (addr < 0x8000u) {
    return false;
  }
  // LoROM banks 0x00..0x7D or 0x80..0xFF (WRAM banks 0x7E/0x7F invalid).
  if (bank == 0x7Eu || bank == 0x7Fu) {
    return false;
  }
  return true;
}

uint32_t LoRomSnesToPc(uint32_t snes) {
  return ((snes & 0x7F0000u) >> 1) | (snes & 0x7FFFu);
}

absl::Status ValidateBankSpan(size_t image_size, uint32_t snes,
                              uint32_t byte_size, const char* label,
                              uint32_t* out_pc) {
  if (!IsValidLoRomAddress(snes)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Malformed OOST header: invalid LoROM %s pointer $%06X", label, snes));
  }
  const uint32_t pc = LoRomSnesToPc(snes);
  if (static_cast<uint64_t>(pc) + byte_size > image_size) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Malformed OOST header: %s table ($%06X -> PC 0x%06X, %u bytes) "
        "exceeds ROM size (%zu bytes)",
        label, snes, pc, byte_size, image_size));
  }
  if (out_pc != nullptr) {
    *out_pc = pc;
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::optional<OostTile16BankHeader>> InspectOostTile16Layout(
    std::span<const uint8_t> image,
    const rom::LyraLayoutInspection* known_layout) {
  if (image.size() < kOostHeaderPc + kOostHeaderSize) {
    return std::nullopt;
  }
  const uint8_t* hdr = image.data() + kOostHeaderPc;
  if (std::memcmp(hdr, kOostMagic.data(), kOostMagic.size()) != 0) {
    return std::nullopt;
  }

  OostTile16BankHeader parsed;
  parsed.present = true;
  parsed.version = ReadLe16(hdr + 0x04);
  parsed.flags = ReadLe16(hdr + 0x06);
  parsed.tile16_count = ReadLe16(hdr + 0x08);
  parsed.world_count = hdr[0x0A];
  parsed.world0_snes = ReadLe24(hdr + 0x0C);
  parsed.world1_snes = ReadLe24(hdr + 0x10);
  parsed.world2_snes = ReadLe24(hdr + 0x14);
  parsed.world1_hi_snes = ReadLe24(hdr + 0x18);
  parsed.world2_hi_snes = ReadLe24(hdr + 0x1C);

  if (parsed.version != kOostSupportedVersion) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Unsupported OOST header version %u at $0F:FF10 (PC 0x07FF10); "
        "expected %u",
        parsed.version, kOostSupportedVersion));
  }
  if ((parsed.flags & ~kOostSupportedFlagsMask) != 0) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Malformed OOST header at $0F:FF10: unsupported flags 0x%04X",
        parsed.flags));
  }
  if (parsed.tile16_count == 0 ||
      parsed.tile16_count > kOostDefaultTile16Count) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Malformed OOST header at $0F:FF10: invalid tile16_count %u (1..%u)",
        parsed.tile16_count, kOostDefaultTile16Count));
  }
  if (parsed.world_count < 2 || parsed.world_count > 3) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Malformed OOST header at $0F:FF10: invalid "
                        "world_count %u (expected 3)",
                        parsed.world_count));
  }

  const uint32_t table_bytes = parsed.TableByteSize();
  RETURN_IF_ERROR(ValidateBankSpan(image.size(), parsed.world0_snes,
                                   table_bytes, "world0", &parsed.world0_pc));

  if ((parsed.flags & kOostFlagWorld1Active) != 0) {
    if (parsed.world1_snes == 0) {
      return absl::InvalidArgumentError(
          "Malformed OOST header at $0F:FF10: WORLD1_ACTIVE flag set with "
          "zero world1_snes pointer");
    }
    if (parsed.world1_split_16k()) {
      const uint32_t lo_bytes =
          std::min<uint32_t>(parsed.tile16_count, kOostSplitHalfCount) * 8u;
      const uint32_t hi_count =
          parsed.tile16_count > kOostSplitHalfCount
              ? static_cast<uint32_t>(parsed.tile16_count - kOostSplitHalfCount)
              : 0u;
      RETURN_IF_ERROR(ValidateBankSpan(image.size(), parsed.world1_snes,
                                       lo_bytes, "world1_lo",
                                       &parsed.world1_pc));
      if (hi_count > 0) {
        if (parsed.world1_hi_snes == 0) {
          return absl::InvalidArgumentError(
              "Malformed OOST header at $0F:FF10: WORLD1_SPLIT_16K set with "
              "zero world1_hi_snes pointer");
        }
        RETURN_IF_ERROR(ValidateBankSpan(image.size(), parsed.world1_hi_snes,
                                         hi_count * 8u, "world1_hi",
                                         &parsed.world1_hi_pc));
      } else {
        parsed.world1_hi_pc = parsed.world1_pc;
      }
    } else {
      RETURN_IF_ERROR(ValidateBankSpan(image.size(), parsed.world1_snes,
                                       table_bytes, "world1",
                                       &parsed.world1_pc));
      parsed.world1_hi_pc = parsed.world1_pc + kOostSplitHalfCount * 8u;
    }
  } else {
    if (parsed.world1_snes != 0 && IsValidLoRomAddress(parsed.world1_snes)) {
      parsed.world1_pc = LoRomSnesToPc(parsed.world1_snes);
    } else {
      parsed.world1_pc = parsed.world0_pc;
    }
    if (parsed.world1_hi_snes != 0 &&
        IsValidLoRomAddress(parsed.world1_hi_snes)) {
      parsed.world1_hi_pc = LoRomSnesToPc(parsed.world1_hi_snes);
    } else {
      parsed.world1_hi_pc = parsed.world1_pc;
    }
  }

  if ((parsed.flags & kOostFlagWorld2Active) != 0) {
    if (parsed.world2_snes == 0) {
      return absl::InvalidArgumentError(
          "Malformed OOST header at $0F:FF10: WORLD2_ACTIVE flag set with "
          "zero world2_snes pointer");
    }
    if (parsed.world2_split_16k()) {
      const uint32_t lo_bytes =
          std::min<uint32_t>(parsed.tile16_count, kOostSplitHalfCount) * 8u;
      const uint32_t hi_count =
          parsed.tile16_count > kOostSplitHalfCount
              ? static_cast<uint32_t>(parsed.tile16_count - kOostSplitHalfCount)
              : 0u;
      RETURN_IF_ERROR(ValidateBankSpan(image.size(), parsed.world2_snes,
                                       lo_bytes, "world2_lo",
                                       &parsed.world2_pc));
      if (hi_count > 0) {
        if (parsed.world2_hi_snes == 0) {
          return absl::InvalidArgumentError(
              "Malformed OOST header at $0F:FF10: WORLD2_SPLIT_16K set with "
              "zero world2_hi_snes pointer");
        }
        RETURN_IF_ERROR(ValidateBankSpan(image.size(), parsed.world2_hi_snes,
                                         hi_count * 8u, "world2_hi",
                                         &parsed.world2_hi_pc));
      } else {
        parsed.world2_hi_pc = parsed.world2_pc;
      }
    } else {
      RETURN_IF_ERROR(ValidateBankSpan(image.size(), parsed.world2_snes,
                                       table_bytes, "world2",
                                       &parsed.world2_pc));
      parsed.world2_hi_pc = parsed.world2_pc + kOostSplitHalfCount * 8u;
    }
  } else {
    if (parsed.world2_snes == 0) {
      parsed.world2_snes = parsed.world0_snes;
      parsed.world2_pc = parsed.world0_pc;
    } else if (IsValidLoRomAddress(parsed.world2_snes)) {
      parsed.world2_pc = LoRomSnesToPc(parsed.world2_snes);
    } else {
      parsed.world2_pc = parsed.world0_pc;
    }
    if (parsed.world2_hi_snes != 0 &&
        IsValidLoRomAddress(parsed.world2_hi_snes)) {
      parsed.world2_hi_pc = LoRomSnesToPc(parsed.world2_hi_snes);
    } else {
      parsed.world2_hi_pc = parsed.world2_pc;
    }
  }

  using Range = std::pair<uint32_t, uint32_t>;
  std::vector<Range> dedicated;
  if (parsed.flags & kOostFlagWorld1Active) {
    if (!parsed.world1_active())
      return absl::InvalidArgumentError("OOST active World-1 aliases World-0");
    dedicated = parsed.World1PcSpans();
  }
  if (parsed.flags & kOostFlagWorld2Active) {
    if (parsed.world_count < 3 || !parsed.world2_active())
      return absl::InvalidArgumentError(
          "OOST active World-2 is missing or aliases World-0");
    const auto world2_spans = parsed.World2PcSpans();
    dedicated.insert(dedicated.end(), world2_spans.begin(), world2_spans.end());
  }
  if (dedicated.empty())
    return parsed;
  std::vector<Range> occupied{
      {kOostHeaderPc, kOostHeaderPc + kOostHeaderSize},
      {parsed.world0_pc, parsed.world0_pc + table_bytes}};
  std::optional<rom::LyraLayoutInspection> inspected;
  if (!known_layout) {
    inspected = rom::InspectLyraLayout(image.data(), image.size());
    known_layout = &*inspected;
  }
  if (rom::IsNativeSpecialOverworldLayout(*known_layout)) {
    ASSIGN_OR_RETURN(auto native,
                     rom::NativeOverworldOwnedRanges(
                         *known_layout, image.data(), image.size()));
    occupied.insert(occupied.end(), native.begin(), native.end());
  }
  for (const auto& span : dedicated) {
    if (std::any_of(occupied.begin(), occupied.end(), [&](const Range& other) {
          return span.first < other.second && other.first < span.second;
        }))
      return absl::InvalidArgumentError(absl::StrFormat(
          "OOST dedicated Tile16 bank at PC 0x%06X overlaps another ROM table",
          span.first));
    occupied.push_back(span);
  }
  return parsed;
}

}  // namespace yaze::zelda3
