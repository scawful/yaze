#include "rom/expanded_tables_descriptor.h"

#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "util/macro.h"

namespace yaze::rom {
namespace {

constexpr uint32_t kChestLengthPtrPc = 0xEBF6;
constexpr uint32_t kChestDataPtrPc = 0xEBFB;
constexpr uint32_t kChestRecordBytes = 3;

uint16_t ReadLe16(std::span<const uint8_t> data, size_t offset) {
  return static_cast<uint16_t>(data[offset]) |
         (static_cast<uint16_t>(data[offset + 1]) << 8);
}

uint32_t ReadLe24(std::span<const uint8_t> data, size_t offset) {
  return static_cast<uint32_t>(data[offset]) |
         (static_cast<uint32_t>(data[offset + 1]) << 8) |
         (static_cast<uint32_t>(data[offset + 2]) << 16);
}

uint32_t ReadLe32(std::span<const uint8_t> data, size_t offset) {
  return static_cast<uint32_t>(data[offset]) |
         (static_cast<uint32_t>(data[offset + 1]) << 8) |
         (static_cast<uint32_t>(data[offset + 2]) << 16) |
         (static_cast<uint32_t>(data[offset + 3]) << 24);
}

absl::Status ValidateSpanVsReserved(const char* name,
                                    const ExpandedTablesPcSpan& span,
                                    const ExpandedTablesPcSpan& header_span) {
  if (ExpandedTablesSpansOverlap(span, header_span)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Expanded tables %s span [0x%06X, 0x%06X) overlaps descriptor header",
        name, span.pc_begin, span.pc_end));
  }
  const ExpandedTablesPcSpan reserved_high{kExpandedTablesReservedHighPcBegin,
                                           kExpandedTablesReservedHighPcEnd};
  if (ExpandedTablesSpansOverlap(span, reserved_high)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Expanded tables %s span [0x%06X, 0x%06X) overlaps reserved high "
        "storage [0x%06X, 0x%06X)",
        name, span.pc_begin, span.pc_end, reserved_high.pc_begin,
        reserved_high.pc_end));
  }
  const ExpandedTablesPcSpan reserved_meta{kExpandedTablesReservedMetaPcBegin,
                                           kExpandedTablesReservedMetaPcEnd};
  if (ExpandedTablesSpansOverlap(span, reserved_meta)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Expanded tables %s span [0x%06X, 0x%06X) overlaps reserved metadata "
        "block [0x%06X, 0x%06X)",
        name, span.pc_begin, span.pc_end, reserved_meta.pc_begin,
        reserved_meta.pc_end));
  }
  return absl::OkStatus();
}

}  // namespace

bool HasExpandedTablesMagic(std::span<const uint8_t> rom_data) {
  if (rom_data.size() < static_cast<size_t>(kExpandedTablesHeaderPc) +
                            kExpandedTablesMagic.size()) {
    return false;
  }
  for (size_t i = 0; i < kExpandedTablesMagic.size(); ++i) {
    if (rom_data[kExpandedTablesHeaderPc + i] != kExpandedTablesMagic[i]) {
      return false;
    }
  }
  return true;
}

bool ExpandedTablesSpansOverlap(const ExpandedTablesPcSpan& a,
                                const ExpandedTablesPcSpan& b) {
  if (a.empty() || b.empty()) {
    return false;
  }
  return a.pc_begin < b.pc_end && b.pc_begin < a.pc_end;
}

absl::StatusOr<uint32_t> TryResolveExpandedTablesLoRomSpan(uint32_t snes_addr,
                                                           uint32_t byte_len,
                                                           size_t rom_size) {
  if (snes_addr > 0xFFFFFFu || byte_len == 0u) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Invalid expanded tables LoROM span: snes=$%06X len=%u",
                        snes_addr, byte_len));
  }
  const uint32_t bank = (snes_addr >> 16) & 0xFFu;
  const uint32_t bank_low = bank & 0x7Fu;
  const uint32_t offset = snes_addr & 0xFFFFu;
  if (bank_low >= 0x7Eu || offset < 0x8000u) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Expanded tables SNES address $%06X does not map to LoROM ROM space",
        snes_addr));
  }
  const uint32_t in_bank_offset = offset - 0x8000u;
  if (byte_len > 0x8000u - in_bank_offset) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Expanded tables LoROM span $%06X (%u bytes) crosses a 32KB bank "
        "boundary",
        snes_addr, byte_len));
  }
  const uint32_t pc = SnesToPc(snes_addr);
  if (static_cast<uint64_t>(pc) + byte_len > rom_size) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Expanded tables span [0x%06X, 0x%06X) exceeds ROM size 0x%zX", pc,
        pc + byte_len, rom_size));
  }
  return pc;
}

absl::StatusOr<std::optional<ExpandedTablesDescriptor>> InspectExpandedTables(
    std::span<const uint8_t> rom_data) {
  if (!HasExpandedTablesMagic(rom_data)) {
    return std::optional<ExpandedTablesDescriptor>(std::nullopt);
  }
  if (rom_data.size() < static_cast<size_t>(kExpandedTablesHeaderPc) +
                            kExpandedTablesHeaderBytes) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Expanded tables descriptor header is truncated at PC 0x%06X",
        kExpandedTablesHeaderPc));
  }

  const size_t base = kExpandedTablesHeaderPc;
  ExpandedTablesDescriptor desc;
  desc.version = ReadLe16(rom_data, base + 0x04);
  if (desc.version != kExpandedTablesSupportedVersion) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Unsupported expanded tables descriptor version %u (expected %u)",
        desc.version, kExpandedTablesSupportedVersion));
  }

  desc.flags = ReadLe16(rom_data, base + 0x06);
  if ((desc.flags & ~kExpandedTablesSupportedFlagsMask) != 0) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Unsupported expanded tables descriptor flags 0x%04X (supported mask "
        "0x%04X)",
        desc.flags, kExpandedTablesSupportedFlagsMask));
  }

  desc.exit_capacity = ReadLe16(rom_data, base + 0x08);
  desc.ow_ent_capacity = ReadLe16(rom_data, base + 0x0A);
  desc.hole_capacity = ReadLe16(rom_data, base + 0x0C);
  desc.chest_capacity = ReadLe16(rom_data, base + 0x0E);
  desc.dungeon_id_capacity = rom_data[base + 0x10];
  desc.ow_ent_base_count = rom_data[base + 0x11];
  desc.ow_ent_ext_plane_bytes = ReadLe16(rom_data, base + 0x12);

  desc.exits_base_snes = ReadLe32(rom_data, base + 0x14);
  desc.ow_ent_base_snes = ReadLe32(rom_data, base + 0x18);
  desc.ow_ent_ext_snes = ReadLe32(rom_data, base + 0x1C);
  desc.holes_base_snes = ReadLe32(rom_data, base + 0x20);
  desc.chests_snes = ReadLe32(rom_data, base + 0x24);

  desc.stage_b_room_header_snes = ReadLe32(rom_data, base + 0x28);
  desc.stage_b_room_tables_snes = ReadLe32(rom_data, base + 0x2C);
  desc.stage_b_room_count = ReadLe16(rom_data, base + 0x30);
  desc.stage_b_sram_kb = ReadLe16(rom_data, base + 0x32);
  desc.stage_b_ext_save_sram_snes = ReadLe32(rom_data, base + 0x34);

  for (size_t off = 0x38; off < kExpandedTablesHeaderBytes; ++off) {
    if (rom_data[base + off] != 0) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Expanded tables descriptor reserved byte +0x%02zX must be 0", off));
    }
  }
  if (desc.stage_b_room_header_snes != 0 ||
      desc.stage_b_room_tables_snes != 0 ||
      desc.stage_b_ext_save_sram_snes != 0) {
    return absl::FailedPreconditionError(
        "Expanded tables descriptor contains non-zero Stage B reserved "
        "pointers "
        "without Stage B flags");
  }

  desc.header_span = {kExpandedTablesHeaderPc,
                      static_cast<uint32_t>(kExpandedTablesHeaderPc +
                                            kExpandedTablesHeaderBytes)};

  std::vector<std::pair<const char*, ExpandedTablesPcSpan>> active_spans;

  if (desc.has_exits_256()) {
    if (desc.exit_capacity != kExpandedExitCapacity) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Expanded exits capacity %u does not match expected %u",
          desc.exit_capacity, kExpandedExitCapacity));
    }
    const uint32_t total_bytes = 23u * desc.exit_capacity;
    ASSIGN_OR_RETURN(const uint32_t pc,
                     TryResolveExpandedTablesLoRomSpan(
                         desc.exits_base_snes, total_bytes, rom_data.size()));
    desc.exits_span = {pc, pc + total_bytes};
    RETURN_IF_ERROR(
        ValidateSpanVsReserved("exits", desc.exits_span, desc.header_span));
    active_spans.emplace_back("exits", desc.exits_span);
  }

  if (desc.has_ow_entrances_256()) {
    if (desc.ow_ent_capacity != kExpandedOwEntranceCapacity ||
        desc.ow_ent_base_count != kExpandedOwEntranceBaseCount ||
        desc.ow_ent_ext_plane_bytes < kExpandedOwEntranceMinExtPlaneBytes ||
        static_cast<uint32_t>(desc.ow_ent_capacity - desc.ow_ent_base_count) *
                2u >
            desc.ow_ent_ext_plane_bytes) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Invalid expanded overworld entrance geometry: cap=%u base=%u "
          "ext_plane=%u",
          desc.ow_ent_capacity, desc.ow_ent_base_count,
          desc.ow_ent_ext_plane_bytes));
    }
    const uint32_t base_bytes = 5u * desc.ow_ent_base_count;
    ASSIGN_OR_RETURN(const uint32_t base_pc,
                     TryResolveExpandedTablesLoRomSpan(
                         desc.ow_ent_base_snes, base_bytes, rom_data.size()));
    desc.ow_ent_base_span = {base_pc, base_pc + base_bytes};
    RETURN_IF_ERROR(ValidateSpanVsReserved("ow_ent_base", desc.ow_ent_base_span,
                                           desc.header_span));
    active_spans.emplace_back("ow_ent_base", desc.ow_ent_base_span);

    const uint32_t ext_bytes = 3u * desc.ow_ent_ext_plane_bytes;
    ASSIGN_OR_RETURN(const uint32_t ext_pc,
                     TryResolveExpandedTablesLoRomSpan(
                         desc.ow_ent_ext_snes, ext_bytes, rom_data.size()));
    desc.ow_ent_ext_span = {ext_pc, ext_pc + ext_bytes};
    RETURN_IF_ERROR(ValidateSpanVsReserved("ow_ent_ext", desc.ow_ent_ext_span,
                                           desc.header_span));
    active_spans.emplace_back("ow_ent_ext", desc.ow_ent_ext_span);
  }

  if (desc.has_holes_64()) {
    if (desc.hole_capacity != kExpandedHoleCapacity) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Expanded holes capacity %u does not match expected %u",
          desc.hole_capacity, kExpandedHoleCapacity));
    }
    const uint32_t holes_bytes = 5u * desc.hole_capacity;
    ASSIGN_OR_RETURN(const uint32_t holes_pc,
                     TryResolveExpandedTablesLoRomSpan(
                         desc.holes_base_snes, holes_bytes, rom_data.size()));
    desc.holes_span = {holes_pc, holes_pc + holes_bytes};
    RETURN_IF_ERROR(
        ValidateSpanVsReserved("holes", desc.holes_span, desc.header_span));
    active_spans.emplace_back("holes", desc.holes_span);
  }

  if (desc.has_chests_512()) {
    if (desc.chest_capacity != kExpandedChestCapacity) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Expanded chests capacity %u does not match expected %u",
          desc.chest_capacity, kExpandedChestCapacity));
    }
    const uint32_t chest_bytes = kChestRecordBytes * desc.chest_capacity;
    ASSIGN_OR_RETURN(const uint32_t chest_pc,
                     TryResolveExpandedTablesLoRomSpan(
                         desc.chests_snes, chest_bytes, rom_data.size()));
    desc.chests_span = {chest_pc, chest_pc + chest_bytes};
    RETURN_IF_ERROR(
        ValidateSpanVsReserved("chests", desc.chests_span, desc.header_span));
    active_spans.emplace_back("chests", desc.chests_span);

    if (kChestDataPtrPc + 2 >= rom_data.size() ||
        kChestLengthPtrPc + 1 >= rom_data.size()) {
      return absl::FailedPreconditionError(
          "ROM chest table pointer operands are out of range");
    }
    const uint32_t ptr_snes = ReadLe24(rom_data, kChestDataPtrPc);
    ASSIGN_OR_RETURN(const uint32_t ptr_pc,
                     TryResolveExpandedTablesLoRomSpan(ptr_snes, chest_bytes,
                                                       rom_data.size()));
    if (ptr_pc != desc.chests_span.pc_begin) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "ROM chest pointer at 0x%04X ($%06X -> PC 0x%06X) disagrees with "
          "expanded tables descriptor ($%06X -> PC 0x%06X)",
          kChestDataPtrPc, ptr_snes, ptr_pc, desc.chests_snes,
          desc.chests_span.pc_begin));
    }
    const uint16_t chest_len_bytes = ReadLe16(rom_data, kChestLengthPtrPc);
    if (chest_len_bytes > chest_bytes ||
        (chest_len_bytes % kChestRecordBytes) != 0) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "ROM chest length %u bytes is invalid for expanded capacity %u "
          "records (%u bytes)",
          chest_len_bytes, desc.chest_capacity, chest_bytes));
    }
  }

  if (desc.has_dungeon_ids_16() &&
      desc.dungeon_id_capacity != kExpandedDungeonIdCapacity) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Expanded dungeon ID capacity %u does not match expected %u",
        desc.dungeon_id_capacity, kExpandedDungeonIdCapacity));
  }

  for (size_t i = 0; i < active_spans.size(); ++i) {
    for (size_t j = i + 1; j < active_spans.size(); ++j) {
      if (ExpandedTablesSpansOverlap(active_spans[i].second,
                                     active_spans[j].second)) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Expanded tables spans %s [0x%06X, 0x%06X) and %s [0x%06X, "
            "0x%06X) overlap",
            active_spans[i].first, active_spans[i].second.pc_begin,
            active_spans[i].second.pc_end, active_spans[j].first,
            active_spans[j].second.pc_begin, active_spans[j].second.pc_end));
      }
    }
  }

  return desc;
}

absl::StatusOr<std::optional<ExpandedTablesDescriptor>> InspectExpandedTables(
    const Rom& rom) {
  if (!rom.is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  return InspectExpandedTables(rom.vector());
}

absl::StatusOr<std::optional<SplitOverworldEntrancesLayout>>
InspectSplitOverworldEntrances(std::span<const uint8_t> rom_data) {
  ASSIGN_OR_RETURN(const auto expanded, InspectExpandedTables(rom_data));
  if (expanded.has_value()) {
    if (!expanded->has_ow_entrances_256()) {
      return std::optional<SplitOverworldEntrancesLayout>(std::nullopt);
    }
    SplitOverworldEntrancesLayout split;
    split.source = SplitOverworldEntrancesSource::kOosxHeader;
    split.capacity = expanded->ow_ent_capacity;
    split.base_count = expanded->ow_ent_base_count;
    split.ext_plane_bytes = expanded->ow_ent_ext_plane_bytes;
    split.base_snes = expanded->ow_ent_base_snes;
    split.ext_snes = expanded->ow_ent_ext_snes;
    split.base_span = expanded->ow_ent_base_span;
    split.ext_span = expanded->ow_ent_ext_span;
    return split;
  }

  // Pre-OOSX editable Oracle ROM: Bank $5E overflow table ($5E:8000-$5E:82FF)
  // alongside the 129 legacy base rows ($1B:B96F), with legacy flag byte 0xB8
  // untouched (not ZScream merged expanded entrances).
  const uint32_t base_bytes = 5u * kExpandedOwEntranceBaseCount;
  const uint32_t ext_bytes = 3u * kExpandedOwEntranceMinExtPlaneBytes;
  if (rom_data.size() <= kPreOosxOwEntranceExpandedFlagPc ||
      static_cast<uint64_t>(kPreOosxOwEntranceBasePc) + base_bytes >
          rom_data.size() ||
      static_cast<uint64_t>(kPreOosxOwEntranceExtPc) + ext_bytes >
          rom_data.size()) {
    return std::optional<SplitOverworldEntrancesLayout>(std::nullopt);
  }
  if (rom_data[kPreOosxOwEntranceExpandedFlagPc] !=
      kPreOosxOwEntranceVanillaFlagByte) {
    return std::optional<SplitOverworldEntrancesLayout>(std::nullopt);
  }

  // Overworld/entrances.asm checks read2($5E8000) != $0000 && != $FFFF to
  // detect an already-populated pre-OOSX overflow table.
  const uint16_t slot0_screen = ReadLe16(rom_data, kPreOosxOwEntranceExtPc);
  if (slot0_screen == 0x0000u || slot0_screen == 0xFFFFu) {
    return std::optional<SplitOverworldEntrancesLayout>(std::nullopt);
  }

  const uint16_t logical_ext_slots =
      kExpandedOwEntranceCapacity - kExpandedOwEntranceBaseCount;
  for (uint16_t slot = 0; slot < kPreOosxOwEntranceHardwareExtSlots; ++slot) {
    const uint16_t screen =
        ReadLe16(rom_data, kPreOosxOwEntranceExtPc + slot * 2u);
    const uint16_t tile_pos =
        ReadLe16(rom_data, kPreOosxOwEntranceExtPc +
                               kExpandedOwEntranceMinExtPlaneBytes + slot * 2u);
    const uint8_t ent_id =
        rom_data[kPreOosxOwEntranceExtPc +
                 2u * kExpandedOwEntranceMinExtPlaneBytes + slot];
    if (screen == 0xFFFFu && tile_pos == 0xFFFFu && ent_id == 0xFFu) {
      continue;
    }
    if (slot >= logical_ext_slots) {
      return std::optional<SplitOverworldEntrancesLayout>(std::nullopt);
    }
    if (screen >= kPreOosxOwEntranceMaxAreaId || (tile_pos & 1u) != 0u ||
        tile_pos >= kPreOosxOwEntranceMaxTilePos) {
      return std::optional<SplitOverworldEntrancesLayout>(std::nullopt);
    }
  }

  SplitOverworldEntrancesLayout split;
  split.source = SplitOverworldEntrancesSource::kPreOosxOverflowTable;
  split.capacity = kExpandedOwEntranceCapacity;
  split.base_count = kExpandedOwEntranceBaseCount;
  split.ext_plane_bytes = kExpandedOwEntranceMinExtPlaneBytes;
  split.base_snes = kPreOosxOwEntranceBaseSnes;
  split.ext_snes = kPreOosxOwEntranceExtSnes;
  split.base_span = {kPreOosxOwEntranceBasePc,
                     kPreOosxOwEntranceBasePc + base_bytes};
  split.ext_span = {kPreOosxOwEntranceExtPc,
                    kPreOosxOwEntranceExtPc + ext_bytes};
  return split;
}

absl::StatusOr<std::optional<SplitOverworldEntrancesLayout>>
InspectSplitOverworldEntrances(const Rom& rom) {
  if (!rom.is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  return InspectSplitOverworldEntrances(rom.vector());
}

}  // namespace yaze::rom
