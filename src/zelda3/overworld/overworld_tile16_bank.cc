#include "zelda3/overworld/overworld_tile16_bank.h"

#include <algorithm>
#include <cstring>

#include "absl/strings/str_format.h"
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

absl::Status ValidateBankSpan(const Rom& rom, uint32_t snes, uint32_t byte_size,
                              const char* label, uint32_t* out_pc) {
  if (!IsValidLoRomAddress(snes)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Malformed OOST header: invalid LoROM %s pointer $%06X", label, snes));
  }
  const uint32_t pc = LoRomSnesToPc(snes);
  if (static_cast<uint64_t>(pc) + byte_size > rom.size()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Malformed OOST header: %s table ($%06X -> PC 0x%06X, %u bytes) "
        "exceeds ROM size (%zu bytes)",
        label, snes, pc, byte_size, rom.size()));
  }
  if (out_pc != nullptr) {
    *out_pc = pc;
  }
  return absl::OkStatus();
}

absl::Status WriteMap16SliceAtPc(Rom* rom, uint32_t table_pc,
                                 const std::vector<gfx::Tile16>& tiles,
                                 int first_index, int count) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM is not loaded");
  }
  if (first_index < 0 || count <= 0 ||
      static_cast<size_t>(first_index + count) > tiles.size()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Cannot write %d Tile16 entries starting at %d from table of size %zu",
        count, first_index, tiles.size()));
  }
  const uint64_t end_pc =
      static_cast<uint64_t>(table_pc) + static_cast<uint64_t>(count) * 8u;
  if (end_pc > rom->size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Tile16 table write at PC 0x%06X (%d entries) exceeds ROM size (%zu "
        "bytes)",
        table_pc, count, rom->size()));
  }

  int pos = static_cast<int>(table_pc);
  for (int i = 0; i < count; ++i) {
    const auto& tile = tiles[static_cast<size_t>(first_index + i)];
    RETURN_IF_ERROR(rom->WriteShort(pos, gfx::TileInfoToShort(tile.tile0_)));
    pos += 2;
    RETURN_IF_ERROR(rom->WriteShort(pos, gfx::TileInfoToShort(tile.tile1_)));
    pos += 2;
    RETURN_IF_ERROR(rom->WriteShort(pos, gfx::TileInfoToShort(tile.tile2_)));
    pos += 2;
    RETURN_IF_ERROR(rom->WriteShort(pos, gfx::TileInfoToShort(tile.tile3_)));
    pos += 2;
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::optional<OostTile16BankHeader>> InspectOostHeader(
    const Rom& rom) {
  if (rom.size() < kOostHeaderPc + kOostHeaderSize) {
    return std::nullopt;
  }
  const uint8_t* hdr = rom.data() + kOostHeaderPc;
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
  RETURN_IF_ERROR(ValidateBankSpan(rom, parsed.world0_snes, table_bytes,
                                   "world0", &parsed.world0_pc));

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
      RETURN_IF_ERROR(ValidateBankSpan(rom, parsed.world1_snes, lo_bytes,
                                       "world1_lo", &parsed.world1_pc));
      if (hi_count > 0) {
        if (parsed.world1_hi_snes == 0) {
          return absl::InvalidArgumentError(
              "Malformed OOST header at $0F:FF10: WORLD1_SPLIT_16K set with "
              "zero world1_hi_snes pointer");
        }
        RETURN_IF_ERROR(ValidateBankSpan(rom, parsed.world1_hi_snes,
                                         hi_count * 8u, "world1_hi",
                                         &parsed.world1_hi_pc));
      } else {
        parsed.world1_hi_pc = parsed.world1_pc;
      }
    } else {
      RETURN_IF_ERROR(ValidateBankSpan(rom, parsed.world1_snes, table_bytes,
                                       "world1", &parsed.world1_pc));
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

  if (parsed.world2_snes == 0) {
    if ((parsed.flags & kOostFlagWorld2Active) != 0) {
      return absl::InvalidArgumentError(
          "Malformed OOST header at $0F:FF10: WORLD2_ACTIVE flag set with "
          "zero world2_snes pointer");
    }
    parsed.world2_snes = parsed.world0_snes;
    parsed.world2_pc = parsed.world0_pc;
  } else if ((parsed.flags & kOostFlagWorld2Active) != 0) {
    RETURN_IF_ERROR(ValidateBankSpan(rom, parsed.world2_snes, table_bytes,
                                     "world2", &parsed.world2_pc));
  } else if (IsValidLoRomAddress(parsed.world2_snes)) {
    parsed.world2_pc = LoRomSnesToPc(parsed.world2_snes);
  } else {
    parsed.world2_pc = parsed.world0_pc;
  }

  return parsed;
}

absl::StatusOr<std::array<uint8_t, kOostHeaderSize>> EncodeOostHeaderBytes(
    const OostTile16BankHeader& header) {
  if (header.version != kOostSupportedVersion) {
    return absl::InvalidArgumentError("Unsupported OOST version");
  }
  if ((header.flags & ~kOostSupportedFlagsMask) != 0) {
    return absl::InvalidArgumentError("Unsupported OOST flags");
  }
  if (header.tile16_count == 0 ||
      header.tile16_count > kOostDefaultTile16Count) {
    return absl::InvalidArgumentError("Invalid OOST tile16_count");
  }

  std::array<uint8_t, kOostHeaderSize> buf{};
  std::memcpy(buf.data(), kOostMagic.data(), kOostMagic.size());
  buf[0x04] = static_cast<uint8_t>(header.version & 0xFFu);
  buf[0x05] = static_cast<uint8_t>((header.version >> 8) & 0xFFu);
  buf[0x06] = static_cast<uint8_t>(header.flags & 0xFFu);
  buf[0x07] = static_cast<uint8_t>((header.flags >> 8) & 0xFFu);
  buf[0x08] = static_cast<uint8_t>(header.tile16_count & 0xFFu);
  buf[0x09] = static_cast<uint8_t>((header.tile16_count >> 8) & 0xFFu);
  buf[0x0A] = header.world_count;
  buf[0x0B] = 0x00;
  auto write_snes24 = [&buf](size_t offset, uint32_t snes) {
    buf[offset + 0] = static_cast<uint8_t>(snes & 0xFFu);
    buf[offset + 1] = static_cast<uint8_t>((snes >> 8) & 0xFFu);
    buf[offset + 2] = static_cast<uint8_t>((snes >> 16) & 0xFFu);
    buf[offset + 3] = 0x00;
  };
  write_snes24(0x0C, header.world0_snes);
  write_snes24(0x10, header.world1_snes);
  write_snes24(0x14, header.world2_snes);
  write_snes24(0x18, header.world1_split_16k() ? header.world1_hi_snes : 0u);
  // +0x1C..+0x1F reserved zeros (already zero-initialized).
  return buf;
}

absl::Status WriteOostHeader(Rom* rom, const OostTile16BankHeader& header) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM is not loaded");
  }
  if (rom->size() < kOostHeaderPc + kOostHeaderSize) {
    return absl::OutOfRangeError(
        "ROM is too small to store OOST header at PC 0x07FF10");
  }
  ASSIGN_OR_RETURN(const auto buf, EncodeOostHeaderBytes(header));
  for (size_t i = 0; i < buf.size(); ++i) {
    RETURN_IF_ERROR(
        rom->WriteByte(kOostHeaderPc + static_cast<int>(i), buf[i]));
  }
  return absl::OkStatus();
}

absl::Status WriteOostWorld1TableToBuffer(
    std::vector<uint8_t>* rom_bytes, const OostTile16BankHeader& header,
    const std::vector<gfx::Tile16>& tiles) {
  if (rom_bytes == nullptr) {
    return absl::InvalidArgumentError("ROM buffer is null");
  }
  if (!header.world1_active()) {
    return absl::FailedPreconditionError(
        "OOST World-1 Tile16 bank is not active");
  }
  auto write_slice = [&](uint32_t base_pc, size_t first, size_t count) {
    if (first + count > tiles.size()) {
      return absl::InvalidArgumentError("Tile16 vector smaller than count");
    }
    const uint64_t end_pc =
        static_cast<uint64_t>(base_pc) + static_cast<uint64_t>(count) * 8u;
    if (end_pc > rom_bytes->size()) {
      return absl::OutOfRangeError("World-1 Tile16 slice exceeds ROM buffer");
    }
    for (size_t i = 0; i < count; ++i) {
      const auto& t = tiles[first + i];
      const std::array<uint16_t, 4> words = {
          gfx::TileInfoToShort(t.tile0_), gfx::TileInfoToShort(t.tile1_),
          gfx::TileInfoToShort(t.tile2_), gfx::TileInfoToShort(t.tile3_)};
      for (size_t q = 0; q < 4; ++q) {
        const size_t at = base_pc + i * 8 + q * 2;
        (*rom_bytes)[at] = static_cast<uint8_t>(words[q] & 0xFFu);
        (*rom_bytes)[at + 1] = static_cast<uint8_t>((words[q] >> 8) & 0xFFu);
      }
    }
    return absl::OkStatus();
  };
  if (!header.world1_split_16k()) {
    return write_slice(header.world1_pc, 0, header.tile16_count);
  }
  const size_t lo_count =
      std::min<size_t>(header.tile16_count, kOostSplitHalfCount);
  const size_t hi_count = header.tile16_count > kOostSplitHalfCount
                              ? header.tile16_count - kOostSplitHalfCount
                              : 0u;
  RETURN_IF_ERROR(write_slice(header.world1_pc, 0, lo_count));
  if (hi_count > 0) {
    RETURN_IF_ERROR(write_slice(header.world1_hi_pc, lo_count, hi_count));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<gfx::Tile16>> ReadMap16TableAtPc(const Rom& rom,
                                                            uint32_t table_pc,
                                                            int count) {
  if (count <= 0 || count > kOostDefaultTile16Count) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid Tile16 count %d", count));
  }
  const uint64_t end_pc =
      static_cast<uint64_t>(table_pc) + static_cast<uint64_t>(count) * 8u;
  if (end_pc > rom.size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Tile16 table at PC 0x%06X (%d entries) exceeds ROM size (%zu bytes)",
        table_pc, count, rom.size()));
  }

  std::vector<gfx::Tile16> tiles;
  tiles.reserve(static_cast<size_t>(count));
  int pos = static_cast<int>(table_pc);
  for (int i = 0; i < count; ++i) {
    ASSIGN_OR_RETURN(const auto t0, rom.ReadWord(pos));
    pos += 2;
    ASSIGN_OR_RETURN(const auto t1, rom.ReadWord(pos));
    pos += 2;
    ASSIGN_OR_RETURN(const auto t2, rom.ReadWord(pos));
    pos += 2;
    ASSIGN_OR_RETURN(const auto t3, rom.ReadWord(pos));
    pos += 2;
    tiles.emplace_back(gfx::GetTilesInfo(t0), gfx::GetTilesInfo(t1),
                       gfx::GetTilesInfo(t2), gfx::GetTilesInfo(t3));
  }
  return tiles;
}

absl::Status WriteMap16TableAtPc(Rom* rom, uint32_t table_pc,
                                 const std::vector<gfx::Tile16>& tiles,
                                 int count) {
  return WriteMap16SliceAtPc(rom, table_pc, tiles, 0, count);
}

absl::StatusOr<std::vector<gfx::Tile16>> ReadOostWorld1Table(
    const Rom& rom, const OostTile16BankHeader& header) {
  if (!header.world1_active()) {
    return absl::FailedPreconditionError(
        "OOST World-1 Tile16 bank is not active");
  }
  if (!header.world1_split_16k()) {
    return ReadMap16TableAtPc(rom, header.world1_pc,
                              static_cast<int>(header.tile16_count));
  }
  const int lo_count =
      std::min<int>(header.tile16_count, static_cast<int>(kOostSplitHalfCount));
  const int hi_count =
      header.tile16_count > kOostSplitHalfCount
          ? static_cast<int>(header.tile16_count - kOostSplitHalfCount)
          : 0;
  ASSIGN_OR_RETURN(auto tiles,
                   ReadMap16TableAtPc(rom, header.world1_pc, lo_count));
  if (hi_count > 0) {
    ASSIGN_OR_RETURN(auto hi_tiles,
                     ReadMap16TableAtPc(rom, header.world1_hi_pc, hi_count));
    tiles.insert(tiles.end(), hi_tiles.begin(), hi_tiles.end());
  }
  return tiles;
}

absl::Status WriteOostWorld1Table(Rom* rom, const OostTile16BankHeader& header,
                                  const std::vector<gfx::Tile16>& tiles) {
  if (!header.world1_active()) {
    return absl::FailedPreconditionError(
        "OOST World-1 Tile16 bank is not active");
  }
  if (!header.world1_split_16k()) {
    return WriteMap16SliceAtPc(rom, header.world1_pc, tiles, 0,
                               static_cast<int>(header.tile16_count));
  }
  const int lo_count =
      std::min<int>(header.tile16_count, static_cast<int>(kOostSplitHalfCount));
  const int hi_count =
      header.tile16_count > kOostSplitHalfCount
          ? static_cast<int>(header.tile16_count - kOostSplitHalfCount)
          : 0;
  RETURN_IF_ERROR(
      WriteMap16SliceAtPc(rom, header.world1_pc, tiles, 0, lo_count));
  if (hi_count > 0) {
    RETURN_IF_ERROR(WriteMap16SliceAtPc(rom, header.world1_hi_pc, tiles,
                                        lo_count, hi_count));
  }
  return absl::OkStatus();
}

std::string FormatTile16BankLabel(
    const std::optional<OostTile16BankHeader>& header, int world,
    bool expanded_tile16) {
  if (header.has_value() && header->present) {
    if (world == 1 && header->world1_active()) {
      if (header->world1_split_16k()) {
        return absl::StrFormat("World 1 OOST ($%02X:%04X/$%02X:%04X)",
                               (header->world1_snes >> 16) & 0xFFu,
                               header->world1_snes & 0xFFFFu,
                               (header->world1_hi_snes >> 16) & 0xFFu,
                               header->world1_hi_snes & 0xFFFFu);
      }
      return absl::StrFormat("World 1 OOST ($%02X:%04X)",
                             (header->world1_snes >> 16) & 0xFFu,
                             header->world1_snes & 0xFFFFu);
    }
    if (world == 2 && header->world2_active()) {
      return absl::StrFormat("World 2 OOST ($%02X:%04X)",
                             (header->world2_snes >> 16) & 0xFFu,
                             header->world2_snes & 0xFFFFu);
    }
    return absl::StrFormat("Shared OOST ($%02X:%04X)",
                           (header->world0_snes >> 16) & 0xFFu,
                           header->world0_snes & 0xFFFFu);
  }
  if (expanded_tile16) {
    return "Shared ($3D:8000)";
  }
  return "Vanilla ($0F:8000)";
}

}  // namespace yaze::zelda3
