#include "zelda3/overworld/overworld_tile16_bank.h"

#include <algorithm>
#include <cstring>

#include "absl/strings/str_format.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "util/macro.h"

namespace yaze::zelda3 {
namespace {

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

absl::StatusOr<std::vector<uint8_t>> PlanOostBankCopy(const Rom& source,
                                                      int world) {
  if (world != 1 && world != 2)
    return absl::InvalidArgumentError("Expected world 1 or 2");
  const auto layout = source.InspectLyraLayout();
  if (!rom::IsNativeSpecialOverworldLayout(layout) || layout.has_stale_crcs() ||
      source.has_copier_header())
    return absl::FailedPreconditionError(
        "Requires a clean unheadered native directory");
  const auto entry = std::find_if(
      layout.entries.begin(), layout.entries.end(), [](const auto& e) {
        return e.id == 400 && e.count == 4096 && e.stride == 8;
      });
  if (entry == layout.entries.end())
    return absl::FailedPreconditionError("Missing shared Tile16 table");
  ASSIGN_OR_RETURN(auto existing, InspectOostHeader(source));
  auto header = existing.value_or(OostTile16BankHeader{});
  if (header.tile16_count != 4096 || header.world_count != 3 ||
      (world == 1 ? header.world1_active() : header.world2_active()))
    return absl::FailedPreconditionError(
        "Incompatible or already active OOST bank");
  const auto& bytes = source.vector();
  auto vacant = [&](size_t start, size_t size) {
    return start <= bytes.size() && size <= bytes.size() - start &&
           std::all_of(bytes.begin() + start, bytes.begin() + start + size,
                       [](uint8_t b) { return b == 0 || b == 0xff; });
  };
  if (!existing) {
    if (!vacant(kOostHeaderPc, kOostHeaderSize))
      return absl::FailedPreconditionError("OOST metadata space is occupied");
    header.world0_snes = entry->snes_address;
    header.world2_snes = entry->snes_address;
  }
  if (world == 1) {
    header.flags |= kOostFlagWorld1Active | kOostFlagWorld1Split16K;
    header.world1_snes = kOostDefaultWorld1Snes;
    header.world1_hi_snes = kOostDefaultWorld1HiSnes;
  } else {
    header.flags |= kOostFlagWorld2Active | kOostFlagWorld2Split16K;
    header.world2_snes = kOostDefaultWorld2LoSnes;
    header.world2_hi_snes = kOostDefaultWorld2HiSnes;
  }
  ASSIGN_OR_RETURN(auto encoded, EncodeOostHeaderBytes(header));
  auto image = bytes;
  std::copy(encoded.begin(), encoded.end(), image.begin() + kOostHeaderPc);
  // Validate both banks against each other and the native directory before copying.
  ASSIGN_OR_RETURN(auto parsed, InspectOostTile16Layout(image, &layout));
  if (!parsed || parsed->world0_pc != entry->pc_address)
    return absl::FailedPreconditionError(
        "Shared bank disagrees with native directory");
  const auto spans =
      world == 1 ? parsed->World1PcSpans() : parsed->World2PcSpans();
  size_t offset = entry->pc_address;
  for (const auto& [start, end] : spans) {
    if (!vacant(start, end - start))
      return absl::FailedPreconditionError("Destination half-bank is occupied");
    std::copy_n(bytes.begin() + offset, end - start, image.begin() + start);
    offset += end - start;
  }
  if (offset != entry->pc_address + 32768)
    return absl::DataLossError("Incomplete Tile16 copy");
  return image;
}

absl::StatusOr<std::optional<OostTile16BankHeader>> InspectOostHeader(
    const Rom& rom) {
  return InspectOostTile16Layout(rom.vector());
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
  write_snes24(0x1C, header.world2_split_16k() ? header.world2_hi_snes : 0u);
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

absl::Status WriteOostWorld2TableToBuffer(
    std::vector<uint8_t>* rom_bytes, const OostTile16BankHeader& header,
    const std::vector<gfx::Tile16>& tiles) {
  if (rom_bytes == nullptr) {
    return absl::InvalidArgumentError("ROM buffer is null");
  }
  if (!header.world2_active()) {
    return absl::FailedPreconditionError(
        "OOST World-2 Tile16 bank is not active");
  }
  auto write_slice = [&](uint32_t base_pc, size_t first, size_t count) {
    if (first + count > tiles.size()) {
      return absl::InvalidArgumentError("Tile16 vector smaller than count");
    }
    const uint64_t end_pc =
        static_cast<uint64_t>(base_pc) + static_cast<uint64_t>(count) * 8u;
    if (end_pc > rom_bytes->size()) {
      return absl::OutOfRangeError("World-2 Tile16 slice exceeds ROM buffer");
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
  if (!header.world2_split_16k()) {
    return write_slice(header.world2_pc, 0, header.tile16_count);
  }
  const size_t lo_count =
      std::min<size_t>(header.tile16_count, kOostSplitHalfCount);
  const size_t hi_count = header.tile16_count > kOostSplitHalfCount
                              ? header.tile16_count - kOostSplitHalfCount
                              : 0u;
  RETURN_IF_ERROR(write_slice(header.world2_pc, 0, lo_count));
  if (hi_count > 0) {
    RETURN_IF_ERROR(write_slice(header.world2_hi_pc, lo_count, hi_count));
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

absl::StatusOr<std::vector<gfx::Tile16>> ReadOostWorld2Table(
    const Rom& rom, const OostTile16BankHeader& header) {
  if (!header.world2_active()) {
    return absl::FailedPreconditionError(
        "OOST World-2 Tile16 bank is not active");
  }
  if (!header.world2_split_16k()) {
    return ReadMap16TableAtPc(rom, header.world2_pc,
                              static_cast<int>(header.tile16_count));
  }
  const int lo_count =
      std::min<int>(header.tile16_count, static_cast<int>(kOostSplitHalfCount));
  const int hi_count =
      header.tile16_count > kOostSplitHalfCount
          ? static_cast<int>(header.tile16_count - kOostSplitHalfCount)
          : 0;
  ASSIGN_OR_RETURN(auto tiles,
                   ReadMap16TableAtPc(rom, header.world2_pc, lo_count));
  if (hi_count > 0) {
    ASSIGN_OR_RETURN(auto hi_tiles,
                     ReadMap16TableAtPc(rom, header.world2_hi_pc, hi_count));
    tiles.insert(tiles.end(), hi_tiles.begin(), hi_tiles.end());
  }
  return tiles;
}

absl::Status WriteOostWorld2Table(Rom* rom, const OostTile16BankHeader& header,
                                  const std::vector<gfx::Tile16>& tiles) {
  if (!header.world2_active()) {
    return absl::FailedPreconditionError(
        "OOST World-2 Tile16 bank is not active");
  }
  if (!header.world2_split_16k()) {
    return WriteMap16SliceAtPc(rom, header.world2_pc, tiles, 0,
                               static_cast<int>(header.tile16_count));
  }
  const int lo_count =
      std::min<int>(header.tile16_count, static_cast<int>(kOostSplitHalfCount));
  const int hi_count =
      header.tile16_count > kOostSplitHalfCount
          ? static_cast<int>(header.tile16_count - kOostSplitHalfCount)
          : 0;
  RETURN_IF_ERROR(
      WriteMap16SliceAtPc(rom, header.world2_pc, tiles, 0, lo_count));
  if (hi_count > 0) {
    RETURN_IF_ERROR(WriteMap16SliceAtPc(rom, header.world2_hi_pc, tiles,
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
      if (header->world2_split_16k()) {
        return absl::StrFormat("World 2 OOST ($%02X:%04X/$%02X:%04X)",
                               (header->world2_snes >> 16) & 0xFFu,
                               header->world2_snes & 0xFFFFu,
                               (header->world2_hi_snes >> 16) & 0xFFu,
                               header->world2_hi_snes & 0xFFFFu);
      }
      return absl::StrFormat("World 2 OOST ($%02X:%04X)",
                             (header->world2_snes >> 16) & 0xFFu,
                             header->world2_snes & 0xFFFFu);
    }
    if (world == 2 && !header->world2_active()) {
      return absl::StrFormat("Shared OOST ($%02X:%04X; World-2 inactive)",
                             (header->world0_snes >> 16) & 0xFFu,
                             header->world0_snes & 0xFFFFu);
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
