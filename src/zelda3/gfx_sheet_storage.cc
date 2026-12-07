#include "zelda3/gfx_sheet_storage.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/gfx/util/compression.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/snes.h"
#include "util/log.h"
#include "util/macro.h"
#include "util/rom_hash.h"
#include "zelda3/game_data.h"

namespace yaze::zelda3 {

bool UsesJapaneseGfxSheetTables(const Rom& rom) {
  constexpr size_t kRegionByte = 0x7FD9;
  return rom.size() > kRegionByte && rom.data()[kRegionByte] == 0;
}
namespace {

// Measuring an existing stream must not fail just because an older tool
// wrote an oversized sheet; the doctor reports that separately.
constexpr size_t kMeasureDecodeLimit = 0x8000;

size_t ExpectedDecodedSize(GfxSheetStorageKind kind) {
  return kind == GfxSheetStorageKind::kCompressed2bpp ? kGfxSheet2bppBytes
                                                      : kGfxSheet3bppBytes;
}

size_t TableUsableRows(const GfxSheetPointerTables& tables) {
  return tables.usable_rows > 0 ? tables.usable_rows : kGfxSheetCount;
}

size_t TablePhysicalRows(const GfxSheetPointerTables& tables) {
  const size_t usable = TableUsableRows(tables);
  return std::max(
      usable, tables.physical_rows > 0 ? tables.physical_rows : kGfxSheetCount);
}

bool IsUnclaimedPointerRow(const Rom& rom, uint16_t sheet_id,
                           const GfxSheetPointerTables& tables) {
  if (sheet_id < kGfxSheetCount) {
    return false;
  }
  const size_t physical = TablePhysicalRows(tables);
  for (uint32_t table : {tables.bank, tables.high, tables.low}) {
    if (static_cast<size_t>(table) + physical > rom.size()) {
      return false;
    }
  }
  const uint32_t snes =
      (static_cast<uint32_t>(rom.data()[tables.bank + sheet_id]) << 16) |
      (static_cast<uint32_t>(rom.data()[tables.high + sheet_id]) << 8) |
      rom.data()[tables.low + sheet_id];
  return snes == 0x000000 || snes == 0xFFFFFF;
}

// Callers validate their own table dimensions and sheet bounds first. Keep
// pointer decoding shared without changing the legacy reader's admission.
absl::StatusOr<uint32_t> ReadSheetPcAt(const Rom& rom, uint16_t sheet_id,
                                       const GfxSheetPointerTables& tables,
                                       bool reject_wram) {
  const uint32_t snes = (rom.data()[tables.bank + sheet_id] << 16) |
                        (rom.data()[tables.high + sheet_id] << 8) |
                        rom.data()[tables.low + sheet_id];
  if ((snes & 0xFFFF) < 0x8000) {
    return absl::DataLossError(
        absl::StrFormat("Sheet 0x%02X pointer $%06X is not a LoROM ROM address",
                        sheet_id, snes));
  }
  const uint8_t bank = static_cast<uint8_t>(snes >> 16);
  if (reject_wram && (bank == 0x7E || bank == 0x7F)) {
    return absl::DataLossError(absl::StrFormat(
        "Sheet 0x%02X pointer $%06X names WRAM, not ROM", sheet_id, snes));
  }
  const uint32_t pc = SnesToPc(snes);
  if (pc >= rom.size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Sheet 0x%02X pointer $%06X (PC 0x%06X) is past the ROM end", sheet_id,
        snes, pc));
  }
  return pc;
}

absl::StatusOr<GfxSheetExtent> ReadSheetExtentAt(const Rom& rom,
                                                 uint16_t sheet_id, uint32_t pc,
                                                 bool require_3bpp_size) {
  GfxSheetExtent extent;
  extent.sheet_id = sheet_id;
  extent.kind = GetGfxSheetStorageKind(sheet_id);
  extent.pc = pc;
  if (extent.kind == GfxSheetStorageKind::kRaw3bpp) {
    if (static_cast<size_t>(pc) + kGfxSheet3bppBytes > rom.size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Raw sheet 0x%02X at 0x%06X runs past the ROM end", sheet_id, pc));
    }
    extent.stored_size = kGfxSheet3bppBytes;
    extent.decoded_size = kGfxSheet3bppBytes;
    return extent;
  }
  ASSIGN_OR_RETURN(auto decoded,
                   gfx::lc_lz2::DecompressExact(rom.data(), rom.size(), pc,
                                                kMeasureDecodeLimit,
                                                /*big_endian_copy=*/false));
  extent.stored_size = decoded.compressed_size;
  extent.decoded_size = decoded.data.size();
  if (require_3bpp_size &&
      extent.kind == GfxSheetStorageKind::kCompressed3bpp &&
      extent.decoded_size != kGfxSheet3bppBytes) {
    return absl::DataLossError(absl::StrFormat(
        "Sheet 0x%02X decodes to 0x%zX bytes; a 3bpp sheet needs 0x%zX",
        sheet_id, extent.decoded_size, kGfxSheet3bppBytes));
  }
  return extent;
}

absl::StatusOr<std::vector<uint8_t>> ReadSheetDataAt(
    const Rom& rom, const GfxSheetExtent& extent) {
  if (extent.kind == GfxSheetStorageKind::kRaw3bpp) {
    return std::vector<uint8_t>(
        rom.vector().begin() + extent.pc,
        rom.vector().begin() + extent.pc + kGfxSheet3bppBytes);
  }
  ASSIGN_OR_RETURN(auto decoded,
                   gfx::lc_lz2::DecompressExact(rom.data(), rom.size(),
                                                extent.pc, kMeasureDecodeLimit,
                                                /*big_endian_copy=*/false));
  return std::move(decoded.data);
}

bool Overlaps(uint32_t a_begin, uint32_t a_end, uint32_t b_begin,
              uint32_t b_end) {
  return a_begin < b_end && b_begin < a_end;
}

uint16_t ReadLe16(const uint8_t* data) {
  return static_cast<uint16_t>(data[0]) | (static_cast<uint16_t>(data[1]) << 8);
}

uint32_t ReadLe32(const uint8_t* data) {
  return static_cast<uint32_t>(data[0]) |
         (static_cast<uint32_t>(data[1]) << 8) |
         (static_cast<uint32_t>(data[2]) << 16) |
         (static_cast<uint32_t>(data[3]) << 24);
}

absl::StatusOr<uint32_t> ValidateWindowLoRomSpan(uint32_t snes,
                                                 uint32_t span_bytes,
                                                 size_t rom_size,
                                                 const char* label) {
  if (snes > 0xFFFFFFu) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Graphics sheet window header %s pointer $%08X is not 24-bit SNES",
        label, snes));
  }
  const uint8_t bank = static_cast<uint8_t>((snes >> 16) & 0xFFu);
  const uint32_t offset = snes & 0xFFFFu;
  if (offset < 0x8000u || bank == 0x7Eu || bank == 0x7Fu) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Graphics sheet window header %s pointer $%06X is not a mapped LoROM "
        "address",
        label, snes));
  }
  if (span_bytes == 0 || offset + span_bytes > 0x10000u) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Graphics sheet window header %s pointer $%06X (%u bytes) crosses a "
        "LoROM bank boundary",
        label, snes, span_bytes));
  }
  const uint32_t pc = SnesToPc(snes);
  if (static_cast<uint64_t>(pc) + span_bytes > rom_size) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Graphics sheet window header %s pointer $%06X (PC 0x%06X, %u bytes) "
        "exceeds ROM size 0x%zX",
        label, snes, pc, span_bytes, rom_size));
  }
  return pc;
}

absl::StatusOr<std::optional<GfxSheetWindowLayout>> InspectGfxSheetWindowHeader(
    const Rom& rom) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (rom.size() < kGfxSheetWindowHeaderPc + kGfxSheetWindowHeaderSize) {
    return std::optional<GfxSheetWindowLayout>{std::nullopt};
  }
  const uint8_t* h = rom.data() + kGfxSheetWindowHeaderPc;
  static constexpr std::array<uint8_t, 4> kWindowSignature = {0x4F, 0x4F, 0x53,
                                                              0x47};
  if (!std::equal(kWindowSignature.begin(), kWindowSignature.end(), h)) {
    return std::optional<GfxSheetWindowLayout>{std::nullopt};
  }

  GfxSheetWindowLayout layout;
  layout.version = ReadLe16(h + 0x04);
  if (layout.version != kGfxSheetWindowVersion) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Unsupported graphics sheet window version %u (expected %u)",
        layout.version, kGfxSheetWindowVersion));
  }
  layout.window_base = h[0x06];
  layout.window_count = h[0x07];
  layout.world_count = h[0x08];
  layout.flags = h[0x09];
  layout.plane_stride = ReadLe16(h + 0x0A);

  if (layout.window_base != kGfxSheetWindowDefaultBase ||
      layout.window_count != kGfxSheetWindowDefaultCount ||
      layout.world_count != kGfxSheetWindowDefaultWorldCount) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Unsupported graphics sheet window geometry base=0x%02X count=%u "
        "worlds=%u (expected 0x%02X/%u/%u)",
        layout.window_base, layout.window_count, layout.world_count,
        kGfxSheetWindowDefaultBase, kGfxSheetWindowDefaultCount,
        kGfxSheetWindowDefaultWorldCount));
  }
  const uint16_t expected_stride =
      static_cast<uint16_t>(layout.window_count) * layout.world_count;
  if (layout.plane_stride != expected_stride) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Graphics sheet window plane_stride %u does not match "
                        "window_count * world_count (%u)",
                        layout.plane_stride, expected_stride));
  }

  layout.window_tables_snes = ReadLe32(h + 0x0C);
  layout.global_bank_snes = ReadLe32(h + 0x10);
  layout.global_high_snes = ReadLe32(h + 0x14);
  layout.global_low_snes = ReadLe32(h + 0x18);
  layout.reserved = ReadLe32(h + 0x1C);

  layout.window_tables_size = static_cast<uint32_t>(layout.plane_stride) * 3u;
  ASSIGN_OR_RETURN(layout.window_tables_pc,
                   ValidateWindowLoRomSpan(layout.window_tables_snes,
                                           layout.window_tables_size,
                                           rom.size(), "window_tables_snes"));
  ASSIGN_OR_RETURN(const uint32_t global_bank_pc,
                   ValidateWindowLoRomSpan(layout.global_bank_snes, 256u,
                                           rom.size(), "global_bank_snes"));
  ASSIGN_OR_RETURN(const uint32_t global_high_pc,
                   ValidateWindowLoRomSpan(layout.global_high_snes, 256u,
                                           rom.size(), "global_high_snes"));
  ASSIGN_OR_RETURN(const uint32_t global_low_pc,
                   ValidateWindowLoRomSpan(layout.global_low_snes, 256u,
                                           rom.size(), "global_low_snes"));

  layout.global_tables = {global_bank_pc, global_high_pc, global_low_pc,
                          /*usable_rows=*/255, /*physical_rows=*/256};

  struct Span {
    uint32_t begin;
    uint32_t end;
    const char* name;
  };
  const std::array<Span, 5> spans = {{
      {kGfxSheetWindowHeaderPc,
       static_cast<uint32_t>(kGfxSheetWindowHeaderPc +
                             kGfxSheetWindowHeaderSize),
       "header"},
      {layout.window_tables_pc,
       layout.window_tables_pc + layout.window_tables_size, "window_tables"},
      {global_bank_pc, global_bank_pc + 256u, "global_bank"},
      {global_high_pc, global_high_pc + 256u, "global_high"},
      {global_low_pc, global_low_pc + 256u, "global_low"},
  }};
  for (size_t i = 0; i < spans.size(); ++i) {
    for (size_t j = i + 1; j < spans.size(); ++j) {
      if (Overlaps(spans[i].begin, spans[i].end, spans[j].begin,
                   spans[j].end)) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Graphics sheet window header %s span [0x%06X, 0x%06X) overlaps "
            "%s span [0x%06X, 0x%06X)",
            spans[i].name, spans[i].begin, spans[i].end, spans[j].name,
            spans[j].begin, spans[j].end));
      }
    }
  }
  return std::optional<GfxSheetWindowLayout>{layout};
}

// Records the original bytes of every range it writes and restores them on
// destruction unless Commit() is called, so a failed write-back leaves the
// ROM buffer exactly as it was.
class RomWriteJournal {
 public:
  explicit RomWriteJournal(Rom& rom)
      : rom_(rom),
        native_layout_(
            rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout())) {}
  RomWriteJournal(const RomWriteJournal&) = delete;
  RomWriteJournal& operator=(const RomWriteJournal&) = delete;

  ~RomWriteJournal() {
    if (committed_) {
      return;
    }
    if (native_layout_) {
      if (!baseline_.empty()) {
        rom_.mutable_vector() = std::move(baseline_);
      }
      return;
    }
    auto& bytes = rom_.mutable_vector();
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
      std::copy(it->second.begin(), it->second.end(),
                bytes.begin() + it->first);
    }
  }

  absl::Status Write(uint32_t pc, const std::vector<uint8_t>& data) {
    if (static_cast<size_t>(pc) + data.size() > rom_.size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Write of %zu bytes at 0x%06X is past the ROM end", data.size(), pc));
    }
    if (native_layout_) {
      if (baseline_.empty()) {
        baseline_ = rom_.vector();
      }
      auto& bytes = rom_.mutable_vector();
      std::copy(data.begin(), data.end(), bytes.begin() + pc);
      ranges_.emplace_back(pc, pc + static_cast<uint32_t>(data.size()));
      return absl::OkStatus();
    }
    std::vector<uint8_t> original(rom_.vector().begin() + pc,
                                  rom_.vector().begin() + pc + data.size());
    RETURN_IF_ERROR(rom_.WriteVector(static_cast<int>(pc), data));
    entries_.emplace_back(pc, std::move(original));
    return absl::OkStatus();
  }

  absl::Status Commit() {
    if (native_layout_ && !ranges_.empty()) {
      std::vector<uint8_t> candidate = rom_.vector();
      rom_.mutable_vector() = baseline_;
      RETURN_IF_ERROR(rom_.CommitNativeNonOverworldImage(
          baseline_, std::move(candidate), ranges_));
      baseline_.clear();
    }
    committed_ = true;
    return absl::OkStatus();
  }

 private:
  Rom& rom_;
  bool native_layout_ = false;
  std::vector<uint8_t> baseline_;
  std::vector<std::pair<uint32_t, uint32_t>> ranges_;
  std::vector<std::pair<uint32_t, std::vector<uint8_t>>> entries_;
  bool committed_ = false;
};

absl::Status CheckPolicyWrite(const GfxSheetWritePolicy& policy, uint32_t begin,
                              uint32_t end) {
  if (!policy.check_write) {
    return absl::OkStatus();
  }
  return policy.check_write(begin, end);
}

struct OtherSheetExtents {
  std::vector<GfxSheetExtent> extents;
  std::vector<uint16_t> unreadable;
};

constexpr size_t kOracleExpandedSheetCount = 255;
constexpr size_t kOracleExpandedTableRows = 256;

bool HasOracleBank23Table(const Rom& rom, const GfxSheetPointerTables& tables) {
  const uint32_t bank23 = SnesToPc(0x23FD00);
  const uint32_t high23 = SnesToPc(0x23FE00);
  const uint32_t low23 = SnesToPc(0x23FF00);
  if (static_cast<size_t>(low23) + kOracleExpandedTableRows > rom.size()) {
    return false;
  }
  if (tables.bank == bank23 && tables.high == high23 && tables.low == low23) {
    return true;
  }
  const uint32_t bg_reader_pc = SnesToPc(0x00E78F);
  if (bg_reader_pc < rom.size() && rom.data()[bg_reader_pc] == 0x22) {
    return true;
  }
  if (static_cast<size_t>(tables.bank) + kGfxSheetCount > rom.size() ||
      static_cast<size_t>(tables.high) + kGfxSheetCount > rom.size() ||
      static_cast<size_t>(tables.low) + kGfxSheetCount > rom.size()) {
    return false;
  }
  // Core/gfx_sheet_table.asm requires >= $C0 (192) of the 223 rows 0..$DE
  // to match the base table; use the same floor so in-flight relocations or
  // slight mismatches still guard claimed $DF-$FE streams.
  const auto& data = rom.vector();
  size_t matches = 0;
  for (size_t i = 0; i < kGfxSheetCount; ++i) {
    if (data[bank23 + i] == data[tables.bank + i] &&
        data[high23 + i] == data[tables.high + i] &&
        data[low23 + i] == data[tables.low + i]) {
      ++matches;
    }
  }
  return matches >= 0xC0;
}

// In unbuilt Oracle projects the legacy readers and the expanded table in
// ROM data both own the first 223 rows. Determine this before editing either.
std::optional<GfxSheetPointerTables> RelocationMirror(
    const Rom& rom, const GfxSheetPointerTables& tables, uint16_t id) {
  const uint32_t bg_hook = SnesToPc(0x00E78F);
  if (id >= kGfxSheetCount || rom.size() <= bg_hook ||
      UsesJapaneseGfxSheetTables(rom) || rom.data()[bg_hook] == 0x22 ||
      rom.data()[SnesToPc(0x00E772)] == 0x22) {
    return std::nullopt;
  }
  const GfxSheetPointerTables legacy;
  const GfxSheetPointerTables expanded = {
      SnesToPc(0x23FD00), SnesToPc(0x23FE00), SnesToPc(0x23FF00),
      kOracleExpandedSheetCount, kOracleExpandedTableRows};
  if (tables.bank == expanded.bank && tables.high == expanded.high &&
      tables.low == expanded.low) {
    return legacy;
  }
  if (tables.bank == legacy.bank && tables.high == legacy.high &&
      tables.low == legacy.low &&
      ResolveGfxSheetPointerTable(rom, tables.bank, tables.high, tables.low)
          .expanded_from_rom_data) {
    return expanded;
  }
  return std::nullopt;
}

absl::StatusOr<uint32_t> ReadWorldSlotPcAt(const Rom& rom,
                                           const GfxSheetWindowLayout& window,
                                           GfxSheetWindowWorld world,
                                           uint16_t sheet_id) {
  if (!window.ContainsSheet(sheet_id)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Graphics sheet 0x%02X is outside window 0x%02X-0x%02X", sheet_id,
        window.window_base,
        static_cast<uint16_t>(window.window_base) + window.window_count - 1));
  }
  const size_t plane_idx = window.PlaneIndex(world, sheet_id);
  if (static_cast<size_t>(window.window_tables_pc) + window.window_tables_size >
      rom.size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Graphics window pointer table at 0x%06X is past the ROM end",
        window.window_tables_pc));
  }
  const uint32_t snes = window.ReadWorldSlotSnes(rom, world, sheet_id);
  if (snes == 0x000000u || snes == 0xFFFFFFu) {
    return absl::NotFoundError(absl::StrFormat(
        "Graphics sheet 0x%02X has an unclaimed %.*s window slot", sheet_id,
        static_cast<int>(GfxSheetWindowWorldName(world).size()),
        GfxSheetWindowWorldName(world).data()));
  }
  if ((snes & 0xFFFFu) < 0x8000u) {
    return absl::DataLossError(absl::StrFormat(
        "Sheet 0x%02X (%.*s) pointer $%06X at plane index %zu is not a LoROM "
        "ROM address",
        sheet_id, static_cast<int>(GfxSheetWindowWorldName(world).size()),
        GfxSheetWindowWorldName(world).data(), snes, plane_idx));
  }
  const uint8_t bank = static_cast<uint8_t>((snes >> 16) & 0xFFu);
  if (bank == 0x7Eu || bank == 0x7Fu) {
    return absl::DataLossError(absl::StrFormat(
        "Sheet 0x%02X (%.*s) pointer $%06X names WRAM, not ROM", sheet_id,
        static_cast<int>(GfxSheetWindowWorldName(world).size()),
        GfxSheetWindowWorldName(world).data(), snes));
  }
  const uint32_t pc = SnesToPc(snes);
  if (pc >= rom.size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Sheet 0x%02X (%.*s) pointer $%06X (PC 0x%06X) is past the ROM end",
        sheet_id, static_cast<int>(GfxSheetWindowWorldName(world).size()),
        GfxSheetWindowWorldName(world).data(), snes, pc));
  }
  return pc;
}

OtherSheetExtents CollectOtherExtents(
    const Rom& rom, std::optional<uint16_t> skip_global_sheet,
    const GfxSheetPointerTables& tables,
    const std::optional<GfxSheetWindowLayout>& window = std::nullopt,
    std::optional<std::pair<GfxSheetWindowWorld, uint16_t>> skip_world_sheet =
        std::nullopt) {
  OtherSheetExtents result;
  const size_t usable = TableUsableRows(tables);
  for (uint16_t sheet = 0; sheet < usable; ++sheet) {
    if ((skip_global_sheet.has_value() && sheet == *skip_global_sheet) ||
        IsUnclaimedPointerRow(rom, sheet, tables)) {
      continue;
    }
    auto extent = ReadGfxSheetExtent(rom, sheet, tables);
    if (extent.ok()) {
      result.extents.push_back(*extent);
    } else {
      result.unreadable.push_back(sheet);
    }
  }
  if (window.has_value()) {
    const auto& g = window->global_tables;
    const bool same_global_tables =
        tables.bank == g.bank && tables.high == g.high && tables.low == g.low;
    const uint16_t global_start =
        same_global_tables ? static_cast<uint16_t>(usable) : 0;
    for (uint16_t sheet = global_start; sheet < kOracleExpandedSheetCount;
         ++sheet) {
      if ((skip_global_sheet.has_value() && sheet == *skip_global_sheet) ||
          IsUnclaimedPointerRow(rom, sheet, g)) {
        continue;
      }
      auto pc = ReadSheetPcAt(rom, sheet, g, /*reject_wram=*/true);
      if (!pc.ok()) {
        result.unreadable.push_back(sheet);
        continue;
      }
      auto extent =
          ReadSheetExtentAt(rom, sheet, *pc, /*require_3bpp_size=*/false);
      if (extent.ok()) {
        result.extents.push_back(*extent);
      } else {
        result.unreadable.push_back(sheet);
      }
    }
    for (uint8_t w = 0; w < window->world_count; ++w) {
      const auto world = static_cast<GfxSheetWindowWorld>(w);
      for (uint16_t slot = 0; slot < window->window_count; ++slot) {
        const uint16_t sheet =
            static_cast<uint16_t>(window->window_base + slot);
        if (skip_world_sheet.has_value() && skip_world_sheet->first == world &&
            skip_world_sheet->second == sheet) {
          continue;
        }
        if (window->IsWorldSlotUnclaimed(rom, world, sheet)) {
          continue;
        }
        auto pc = ReadWorldSlotPcAt(rom, *window, world, sheet);
        if (!pc.ok()) {
          result.unreadable.push_back(sheet);
          continue;
        }
        auto extent =
            ReadSheetExtentAt(rom, sheet, *pc, /*require_3bpp_size=*/false);
        if (extent.ok()) {
          result.extents.push_back(*extent);
        } else {
          result.unreadable.push_back(sheet);
        }
      }
    }
  } else if (usable < kOracleExpandedSheetCount &&
             HasOracleBank23Table(rom, tables)) {
    const GfxSheetPointerTables bank23_tables{
        SnesToPc(0x23FD00), SnesToPc(0x23FE00), SnesToPc(0x23FF00)};
    const auto& data = rom.vector();
    for (uint16_t sheet =
             std::max<uint16_t>(kGfxSheetCount, static_cast<uint16_t>(usable));
         sheet < kOracleExpandedSheetCount; ++sheet) {
      if (skip_global_sheet.has_value() && sheet == *skip_global_sheet) {
        continue;
      }
      const uint32_t snes =
          (static_cast<uint32_t>(data[bank23_tables.bank + sheet]) << 16) |
          (static_cast<uint32_t>(data[bank23_tables.high + sheet]) << 8) |
          data[bank23_tables.low + sheet];
      if (snes == 0x000000 || snes == 0xFFFFFF) {
        continue;
      }
      auto pc = ReadSheetPcAt(rom, sheet, bank23_tables, /*reject_wram=*/true);
      if (!pc.ok()) {
        continue;
      }
      auto extent =
          ReadSheetExtentAt(rom, sheet, *pc, /*require_3bpp_size=*/false);
      if (extent.ok()) {
        result.extents.push_back(*extent);
      }
    }
  }
  return result;
}

absl::StatusOr<uint32_t> FindFreeSpace(
    const Rom& rom, const GfxSheetWritePolicy& policy,
    const OtherSheetExtents& others, const GfxSheetPointerTables& tables,
    size_t size, const std::optional<GfxSheetPointerTables>& mirror,
    const std::optional<GfxSheetWindowLayout>& window) {
  std::vector<GfxSheetPcRange> occupied;
  occupied.reserve(others.extents.size() + 8);
  for (const auto& extent : others.extents) {
    occupied.push_back(
        {extent.pc, static_cast<uint32_t>(extent.pc + extent.stored_size)});
  }
  const size_t physical = std::max<size_t>(
      TablePhysicalRows(tables),
      (tables.bank == SnesToPc(0x23FD00) && tables.high == SnesToPc(0x23FE00) &&
       tables.low == SnesToPc(0x23FF00))
          ? kOracleExpandedTableRows
          : 0);
  for (uint32_t table : {tables.bank, tables.high, tables.low}) {
    occupied.push_back({table, static_cast<uint32_t>(table + physical)});
  }
  if (mirror) {
    for (uint32_t table : {mirror->bank, mirror->high, mirror->low}) {
      occupied.push_back(
          {table, static_cast<uint32_t>(table + TablePhysicalRows(*mirror))});
    }
  }
  if (window.has_value()) {
    occupied.push_back({kGfxSheetWindowHeaderPc,
                        static_cast<uint32_t>(kGfxSheetWindowHeaderPc +
                                              kGfxSheetWindowHeaderSize)});
    occupied.push_back({window->window_tables_pc,
                        window->window_tables_pc + window->window_tables_size});
    for (uint32_t table :
         {window->global_tables.bank, window->global_tables.high,
          window->global_tables.low}) {
      occupied.push_back(
          {table, static_cast<uint32_t>(table + kOracleExpandedTableRows)});
    }
  }
  std::sort(
      occupied.begin(), occupied.end(),
      [](const auto& lhs, const auto& rhs) { return lhs.begin < rhs.begin; });

  std::vector<GfxSheetPcRange> regions = policy.allocation_regions;
  std::sort(
      regions.begin(), regions.end(),
      [](const auto& lhs, const auto& rhs) { return lhs.begin < rhs.begin; });
  size_t largest_gap = 0;
  for (const auto& region : regions) {
    if (region.begin >= region.end || region.end > rom.size()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Graphics allocation region [0x%06X, 0x%06X) is empty or past the "
          "ROM end (0x%06zX)",
          region.begin, region.end, rom.size()));
    }
    uint32_t cursor = region.begin;
    auto try_gap = [&](uint32_t gap_end) -> bool {
      if (gap_end > cursor) {
        largest_gap = std::max<size_t>(largest_gap, gap_end - cursor);
        return gap_end - cursor >= size;
      }
      return false;
    };
    for (const auto& used : occupied) {
      if (used.end <= cursor || used.begin >= region.end) {
        continue;
      }
      if (try_gap(std::min(used.begin, region.end))) {
        return cursor;
      }
      cursor = std::max(cursor, used.end);
      if (cursor >= region.end) {
        break;
      }
    }
    if (cursor < region.end && try_gap(region.end)) {
      return cursor;
    }
  }
  return absl::ResourceExhaustedError(absl::StrFormat(
      "No registered graphics free space fits %zu bytes (largest free gap: "
      "%zu bytes)",
      size, largest_gap));
}

absl::Status VerifyCompressedSheet(const Rom& rom, uint16_t sheet_id,
                                   uint32_t expected_pc,
                                   const std::vector<uint8_t>& expected,
                                   size_t expected_stored_size,
                                   const GfxSheetPointerTables& tables) {
  ASSIGN_OR_RETURN(const uint32_t pc, ReadGfxSheetPc(rom, sheet_id, tables));
  if (pc != expected_pc) {
    return absl::DataLossError(absl::StrFormat(
        "Sheet 0x%02X pointer reads back as 0x%06X, expected 0x%06X", sheet_id,
        pc, expected_pc));
  }
  auto decoded =
      gfx::lc_lz2::DecompressExact(rom.data(), rom.size(), pc, expected.size(),
                                   /*big_endian_copy=*/false);
  if (!decoded.ok()) {
    return absl::DataLossError(
        absl::StrFormat("Sheet 0x%02X does not decode after write: %s",
                        sheet_id, decoded.status().message()));
  }
  if (decoded->data != expected ||
      decoded->compressed_size != expected_stored_size) {
    return absl::DataLossError(absl::StrFormat(
        "Sheet 0x%02X read-back differs from the edited sheet", sheet_id));
  }
  return absl::OkStatus();
}

}  // namespace

std::array<int, 4> GfxSheetBlockTiles(int block) {
  const int top_left = (block / 8) * 32 + (block % 8) * 2;
  return {top_left, top_left + 1, top_left + 16, top_left + 17};
}

bool IsGfxSheetBlockEmpty(const std::vector<uint8_t>& data, int block,
                          int bpp) {
  const size_t tile_bytes = static_cast<size_t>(8 * bpp);
  for (int tile : GfxSheetBlockTiles(block)) {
    const size_t begin = static_cast<size_t>(tile) * tile_bytes;
    if (begin + tile_bytes > data.size()) {
      return false;
    }
    for (size_t i = begin; i < begin + tile_bytes; ++i) {
      if (data[i] != 0) {
        return false;
      }
    }
  }
  return true;
}

GfxSheetStorageKind GetGfxSheetStorageKind(uint16_t sheet_id) {
  if (sheet_id >= 115 && sheet_id <= 126) {
    return GfxSheetStorageKind::kRaw3bpp;
  }
  if (sheet_id == 113 || sheet_id == 114 ||
      (sheet_id >= 218 && sheet_id <= 222)) {
    return GfxSheetStorageKind::kCompressed2bpp;
  }
  return GfxSheetStorageKind::kCompressed3bpp;
}

const char* GfxSheetStorageKindName(GfxSheetStorageKind kind) {
  switch (kind) {
    case GfxSheetStorageKind::kCompressed3bpp:
      return "compressed 3bpp";
    case GfxSheetStorageKind::kRaw3bpp:
      return "raw 3bpp";
    case GfxSheetStorageKind::kCompressed2bpp:
      return "compressed 2bpp";
  }
  return "unknown";
}

absl::StatusOr<uint32_t> ReadGfxSheetPc(const Rom& rom, uint16_t sheet_id,
                                        const GfxSheetPointerTables& tables) {
  const size_t usable = TableUsableRows(tables);
  const size_t physical = TablePhysicalRows(tables);
  if (sheet_id >= usable) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Graphics sheet %d is out of range (0-%zu)", sheet_id, usable - 1));
  }
  for (uint32_t table : {tables.bank, tables.high, tables.low}) {
    if (static_cast<size_t>(table) + physical > rom.size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Graphics pointer table at 0x%06X is past the ROM end", table));
    }
  }
  if (IsUnclaimedPointerRow(rom, sheet_id, tables)) {
    return absl::NotFoundError(absl::StrFormat(
        "Graphics sheet 0x%02X has an unclaimed expanded table row", sheet_id));
  }
  return ReadSheetPcAt(rom, sheet_id, tables, /*reject_wram=*/false);
}

absl::StatusOr<GfxSheetExtent> ReadGfxSheetExtent(
    const Rom& rom, uint16_t sheet_id, const GfxSheetPointerTables& tables) {
  ASSIGN_OR_RETURN(const uint32_t pc, ReadGfxSheetPc(rom, sheet_id, tables));
  return ReadSheetExtentAt(rom, sheet_id, pc, /*require_3bpp_size=*/false);
}

absl::StatusOr<std::vector<uint8_t>> ReadGfxSheetData(
    const Rom& rom, uint16_t sheet_id, const GfxSheetPointerTables& tables) {
  ASSIGN_OR_RETURN(const GfxSheetExtent extent,
                   ReadGfxSheetExtent(rom, sheet_id, tables));
  return ReadSheetDataAt(rom, extent);
}

absl::Status ValidateResolvedGfxSheetLayout(
    const Rom& rom, const ResolvedGfxSheetLayout& layout) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  const bool legacy =
      layout.physical_table_rows == 223 && layout.usable_sheet_count == 223;
  const bool expanded =
      layout.physical_table_rows == 256 && layout.usable_sheet_count == 255;
  if ((!legacy && !expanded) || layout.default_sheet_id != 255) {
    return absl::InvalidArgumentError(
        "Graphics layout requires rows/sheets 223/223 or 256/255 and "
        "default sheet 255");
  }
  if (expanded && !layout.explicit_layout) {
    return absl::FailedPreconditionError(
        "Expanded graphics layout requires an explicit ROM-bound layout");
  }
  if (layout.explicit_layout && layout.rom_sha1.empty()) {
    return absl::FailedPreconditionError(
        "Explicit graphics layout requires the loaded ROM SHA1");
  }
  if (layout.explicit_layout) {
    if (layout.rom_role != "development" && layout.rom_role != "compiled") {
      return absl::InvalidArgumentError(
          "Explicit graphics layout requires development or compiled ROM role");
    }
    if (layout.source_path != "Data/graphics/source_sprite_sheets.json") {
      return absl::InvalidArgumentError(
          "Explicit graphics layout requires canonical source sprite path");
    }
    const bool valid_source_sha1 =
        layout.source_sha1.size() == 40 &&
        std::all_of(layout.source_sha1.begin(), layout.source_sha1.end(),
                    [](char c) {
                      return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                             (c >= 'A' && c <= 'F');
                    });
    if (!valid_source_sha1) {
      return absl::InvalidArgumentError(
          "Explicit graphics layout requires a 40-digit hexadecimal source "
          "SHA1");
    }
  }
  if (!layout.rom_sha1.empty() &&
      layout.rom_sha1 != util::ComputeSha1Hex(rom.data(), rom.size())) {
    return absl::FailedPreconditionError(
        "Graphics layout SHA1 does not match the loaded ROM");
  }
  const std::array<uint32_t, 3> starts = {
      layout.tables.bank, layout.tables.high, layout.tables.low};
  for (size_t i = 0; i < starts.size(); ++i) {
    const uint64_t end =
        static_cast<uint64_t>(starts[i]) + layout.physical_table_rows;
    if (end > rom.size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Graphics pointer table at 0x%06X with %u rows is past the ROM end",
          starts[i], layout.physical_table_rows));
    }
    for (size_t j = 0; j < i; ++j) {
      const uint64_t prior_end =
          static_cast<uint64_t>(starts[j]) + layout.physical_table_rows;
      if (starts[i] < prior_end && starts[j] < end) {
        return absl::InvalidArgumentError(
            "Graphics pointer table spans overlap");
      }
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<uint32_t> ReadGfxSheetPcResolved(
    const Rom& rom, uint16_t sheet_id, const ResolvedGfxSheetLayout& layout) {
  RETURN_IF_ERROR(ValidateResolvedGfxSheetLayout(rom, layout));
  if (sheet_id == layout.default_sheet_id ||
      sheet_id >= layout.usable_sheet_count) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Graphics sheet 0x%02X is not usable in this layout", sheet_id));
  }
  return ReadSheetPcAt(rom, sheet_id, layout.tables, /*reject_wram=*/true);
}

absl::StatusOr<GfxSheetExtent> ReadGfxSheetExtentResolved(
    const Rom& rom, uint16_t sheet_id, const ResolvedGfxSheetLayout& layout) {
  ASSIGN_OR_RETURN(const uint32_t pc,
                   ReadGfxSheetPcResolved(rom, sheet_id, layout));
  return ReadSheetExtentAt(rom, sheet_id, pc, /*require_3bpp_size=*/true);
}

absl::StatusOr<std::vector<uint8_t>> ReadGfxSheetDataResolved(
    const Rom& rom, uint16_t sheet_id, const ResolvedGfxSheetLayout& layout) {
  ASSIGN_OR_RETURN(const GfxSheetExtent extent,
                   ReadGfxSheetExtentResolved(rom, sheet_id, layout));
  return ReadSheetDataAt(rom, extent);
}

namespace {

absl::StatusOr<GfxSheetWriteResult> WriteCompressedOrRawSheetInternal(
    Rom& rom, uint16_t sheet_id, const std::vector<uint8_t>& snes_3bpp,
    const GfxSheetWritePolicy& policy, const GfxSheetPointerTables& tables,
    const std::optional<GfxSheetWindowLayout>& window,
    std::optional<GfxSheetWindowWorld> target_world) {
  const bool writing_world_window = window.has_value() &&
                                    target_world.has_value() &&
                                    window->ContainsSheet(sheet_id);

  const GfxSheetStorageKind kind = GetGfxSheetStorageKind(sheet_id);
  const bool unclaimed_row =
      kind == GfxSheetStorageKind::kCompressed3bpp &&
      (writing_world_window
           ? window->IsWorldSlotUnclaimed(rom, *target_world, sheet_id)
           : IsUnclaimedPointerRow(rom, sheet_id, tables));
  uint32_t old_pc = 0;
  if (!unclaimed_row) {
    if (writing_world_window) {
      ASSIGN_OR_RETURN(
          old_pc, ReadWorldSlotPcAt(rom, *window, *target_world, sheet_id));
    } else {
      ASSIGN_OR_RETURN(old_pc, ReadGfxSheetPc(rom, sheet_id, tables));
    }
  }
  GfxSheetWriteResult result;
  result.sheet_id = sheet_id;
  result.old_pc = old_pc;

  auto read_current_extent = [&]() -> absl::StatusOr<GfxSheetExtent> {
    if (writing_world_window) {
      return ReadGfxSheetExtentForWorld(rom, sheet_id, *window, *target_world);
    }
    return ReadGfxSheetExtent(rom, sheet_id, tables);
  };
  auto read_current_data = [&]() -> absl::StatusOr<std::vector<uint8_t>> {
    if (writing_world_window) {
      return ReadGfxSheetDataForWorld(rom, sheet_id, *window, *target_world);
    }
    return ReadGfxSheetData(rom, sheet_id, tables);
  };

  // Unchanged pixels leave the ROM alone. Re-encoding would produce a
  // different (valid) stream and churn every byte of the sheet.
  if (!unclaimed_row) {
    if (auto extent = read_current_extent(); extent.ok()) {
      auto current = read_current_data();
      if (current.ok() && current->size() >= kGfxSheet3bppBytes &&
          extent->decoded_size == kGfxSheet3bppBytes &&
          std::equal(snes_3bpp.begin(), snes_3bpp.end(), current->begin())) {
        result.new_pc = old_pc;
        result.old_stored_size = extent->stored_size;
        result.new_stored_size = extent->stored_size;
        return result;
      }
    }
  }

  RomWriteJournal journal(rom);

  if (kind == GfxSheetStorageKind::kRaw3bpp) {
    const uint32_t end = old_pc + static_cast<uint32_t>(kGfxSheet3bppBytes);
    RETURN_IF_ERROR(CheckPolicyWrite(policy, old_pc, end));
    RETURN_IF_ERROR(journal.Write(old_pc, snes_3bpp));
    ASSIGN_OR_RETURN(auto readback, read_current_data());
    if (readback != snes_3bpp) {
      return absl::DataLossError(absl::StrFormat(
          "Raw sheet 0x%02X read-back differs from the edited sheet",
          sheet_id));
    }
    RETURN_IF_ERROR(journal.Commit());
    result.new_pc = old_pc;
    result.old_stored_size = kGfxSheet3bppBytes;
    result.new_stored_size = kGfxSheet3bppBytes;
    return result;
  }

  // Graphics streams use little-endian LZ source addresses (flag 0); the
  // big-endian form is for overworld map data.
  int encoded_size = 0;
  std::vector<uint8_t> encoded = gfx::HyruleMagicCompress(
      snes_3bpp.data(), static_cast<int>(snes_3bpp.size()), &encoded_size,
      /*flag=*/0);
  encoded.resize(encoded_size);
  {
    auto check = gfx::lc_lz2::DecompressExact(encoded.data(), encoded.size(), 0,
                                              kGfxSheet3bppBytes,
                                              /*big_endian_copy=*/false);
    if (!check.ok() || check->data != snes_3bpp ||
        check->compressed_size != encoded.size()) {
      return absl::InternalError(absl::StrFormat(
          "Encoding sheet 0x%02X did not round-trip; nothing was written",
          sheet_id));
    }
  }
  result.new_stored_size = encoded.size();

  const OtherSheetExtents others =
      writing_world_window
          ? CollectOtherExtents(rom, std::nullopt, tables, window,
                                std::make_pair(*target_world, sheet_id))
          : CollectOtherExtents(rom, sheet_id, tables, window);
  bool fits_in_place = false;
  if (!unclaimed_row) {
    auto old_extent = read_current_extent();
    if (old_extent.ok()) {
      result.old_stored_size = old_extent->stored_size;
      fits_in_place = encoded.size() <= old_extent->stored_size;
      const uint32_t old_end =
          old_pc + static_cast<uint32_t>(old_extent->stored_size);
      for (const auto& other : others.extents) {
        // Another sheet sharing these bytes would change with this write.
        if (Overlaps(old_pc, old_end, other.pc,
                     other.pc + static_cast<uint32_t>(other.stored_size))) {
          fits_in_place = false;
          break;
        }
      }
    }
  }

  std::optional<GfxSheetPointerTables> mirror;
  uint32_t target = old_pc;
  if (!fits_in_place) {
    if (policy.allocation_regions.empty()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Sheet 0x%02X needs %zu bytes but its current stream holds %zu, "
          "and no graphics free space is registered "
          "(hack manifest graphics_sheet_regions.allocation_regions)",
          sheet_id, encoded.size(), result.old_stored_size));
    }
    if (!others.unreadable.empty()) {
      std::vector<std::string> ids;
      for (uint16_t id : others.unreadable) {
        ids.push_back(absl::StrFormat("0x%02X", id));
      }
      return absl::FailedPreconditionError(absl::StrFormat(
          "Cannot compute graphics free space: sheet(s) %s do not decode",
          absl::StrJoin(ids, ", ")));
    }
    if (!writing_world_window)
      mirror = RelocationMirror(rom, tables, sheet_id);
    ASSIGN_OR_RETURN(target, FindFreeSpace(rom, policy, others, tables,
                                           encoded.size(), mirror, window));
  }

  RETURN_IF_ERROR(CheckPolicyWrite(
      policy, target, target + static_cast<uint32_t>(encoded.size())));
  RETURN_IF_ERROR(journal.Write(target, encoded));

  if (unclaimed_row || target != old_pc) {
    const uint8_t reference_bank =
        writing_world_window
            ? (unclaimed_row
                   ? rom.data()[window->global_tables.bank]
                   : rom.data()[window->window_tables_pc +
                                window->PlaneIndex(*target_world, sheet_id)])
            : (unclaimed_row ? rom.data()[tables.bank]
                             : rom.data()[tables.bank + sheet_id]);
    uint8_t bank = static_cast<uint8_t>(target >> 15);
    // Keep the sheet's FastROM form, and never point into the WRAM banks.
    if ((reference_bank & 0x80) != 0 || bank >= 0x7E) {
      bank |= 0x80;
    }
    const uint16_t addr = static_cast<uint16_t>(0x8000 | (target & 0x7FFF));
    std::array<std::pair<uint32_t, uint8_t>, 3> pointer_bytes;
    if (writing_world_window) {
      const size_t plane_idx = window->PlaneIndex(*target_world, sheet_id);
      pointer_bytes = {{
          {static_cast<uint32_t>(window->window_tables_pc + plane_idx), bank},
          {static_cast<uint32_t>(window->window_tables_pc +
                                 window->plane_stride + plane_idx),
           static_cast<uint8_t>(addr >> 8)},
          {static_cast<uint32_t>(window->window_tables_pc +
                                 2 * window->plane_stride + plane_idx),
           static_cast<uint8_t>(addr & 0xFF)},
      }};
    } else {
      pointer_bytes = {{
          {tables.bank + sheet_id, bank},
          {tables.high + sheet_id, static_cast<uint8_t>(addr >> 8)},
          {tables.low + sheet_id, static_cast<uint8_t>(addr & 0xFF)},
      }};
    }
    for (const auto& [pc, value] : pointer_bytes) {
      RETURN_IF_ERROR(CheckPolicyWrite(policy, pc, pc + 1));
      RETURN_IF_ERROR(journal.Write(pc, {value}));
    }
    if (mirror) {
      const std::array<uint32_t, 3> rows = {mirror->bank, mirror->high,
                                            mirror->low};
      for (size_t i = 0; i < rows.size(); ++i) {
        const uint32_t pc = rows[i] + sheet_id;
        RETURN_IF_ERROR(policy.check_mirror_byte
                            ? policy.check_mirror_byte(pc)
                            : CheckPolicyWrite(policy, pc, pc + 1));
        RETURN_IF_ERROR(journal.Write(pc, {pointer_bytes[i].second}));
      }
    }
    result.placement = GfxSheetPlacement::kRelocated;
  }
  result.new_pc = target;

  if (writing_world_window) {
    ASSIGN_OR_RETURN(
        const uint32_t read_pc,
        ReadGfxSheetPcForWorld(rom, sheet_id, *window, *target_world));
    if (read_pc != target) {
      return absl::DataLossError(absl::StrFormat(
          "Window sheet 0x%02X pointer reads back as 0x%06X, expected 0x%06X",
          sheet_id, read_pc, target));
    }
    auto decoded = gfx::lc_lz2::DecompressExact(rom.data(), rom.size(), read_pc,
                                                snes_3bpp.size(),
                                                /*big_endian_copy=*/false);
    if (!decoded.ok() || decoded->data != snes_3bpp ||
        decoded->compressed_size != encoded.size()) {
      return absl::DataLossError(absl::StrFormat(
          "Window sheet 0x%02X read-back differs from the edited sheet",
          sheet_id));
    }
  } else {
    RETURN_IF_ERROR(VerifyCompressedSheet(rom, sheet_id, target, snes_3bpp,
                                          encoded.size(), tables));
  }
  RETURN_IF_ERROR(journal.Commit());
  LOG_INFO("GfxSheetStorage", "Wrote sheet %02X: %zu bytes %s at 0x%06X",
           sheet_id, encoded.size(),
           result.placement == GfxSheetPlacement::kRelocated ? "relocated"
                                                             : "in place",
           target);
  return result;
}

absl::Status ValidateReservedBlocks(
    const Rom& rom, uint16_t sheet_id, const std::vector<uint8_t>& snes_3bpp,
    const GfxSheetWritePolicy& policy,
    const std::function<absl::StatusOr<std::vector<uint8_t>>()>& read_fn) {
  auto reserved = policy.reserved_blocks.find(sheet_id);
  if (reserved == policy.reserved_blocks.end() || reserved->second.empty()) {
    return absl::OkStatus();
  }
  auto current = read_fn();
  if (!current.ok() || current->size() < kGfxSheet3bppBytes) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Sheet 0x%02X has reserved 16x16 blocks but its current data "
        "cannot be read to protect them",
        sheet_id));
  }
  constexpr size_t kTileBytes = 24;
  for (uint16_t block : reserved->second) {
    for (int tile : GfxSheetBlockTiles(block)) {
      const size_t begin = static_cast<size_t>(tile) * kTileBytes;
      if (begin + kTileBytes > kGfxSheet3bppBytes ||
          !std::equal(snes_3bpp.begin() + begin,
                      snes_3bpp.begin() + begin + kTileBytes,
                      current->begin() + begin)) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Sheet 0x%02X 16x16 block %d is reserved by the project and "
            "must keep its pixels",
            sheet_id, block));
      }
    }
  }
  return absl::OkStatus();
}

// Checks every write rule that does not depend on where the sheet lands.
absl::Status ValidateGfxSheetWrite(const Rom& rom, uint16_t sheet_id,
                                   const std::vector<uint8_t>& snes_3bpp,
                                   const GfxSheetWritePolicy& policy,
                                   const GfxSheetPointerTables& tables) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  const size_t usable = TableUsableRows(tables);
  if (sheet_id >= usable) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Graphics sheet %d is out of range (0-%zu)", sheet_id, usable - 1));
  }
  if (policy.reserved_sheets.count(sheet_id) != 0) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Graphics sheet 0x%02X is reserved by the project and must not be "
        "written",
        sheet_id));
  }
  const GfxSheetStorageKind kind = GetGfxSheetStorageKind(sheet_id);
  if (kind == GfxSheetStorageKind::kCompressed2bpp) {
    return absl::UnimplementedError(absl::StrFormat(
        "Graphics sheet 0x%02X is 2bpp; 2bpp sheets are read-only", sheet_id));
  }
  if (snes_3bpp.size() != kGfxSheet3bppBytes) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Sheet 0x%02X data is %zu bytes; a 3bpp sheet is exactly 0x%zX",
        sheet_id, snes_3bpp.size(), kGfxSheet3bppBytes));
  }
  return ValidateReservedBlocks(rom, sheet_id, snes_3bpp, policy, [&]() {
    return ReadGfxSheetData(rom, sheet_id, tables);
  });
}

}  // namespace

absl::StatusOr<GfxSheetWriteResult> WriteGfxSheet(
    Rom& rom, uint16_t sheet_id, const std::vector<uint8_t>& snes_3bpp,
    const GfxSheetWritePolicy& policy, const GfxSheetPointerTables& tables) {
  ASSIGN_OR_RETURN(const auto window, InspectGfxSheetWindowHeader(rom));
  RETURN_IF_ERROR(
      ValidateGfxSheetWrite(rom, sheet_id, snes_3bpp, policy, tables));
  return WriteCompressedOrRawSheetInternal(rom, sheet_id, snes_3bpp, policy,
                                           tables, window, std::nullopt);
}

absl::StatusOr<GfxSheetInPlaceWrite> PlanGfxSheetInPlaceWrite(
    const Rom& rom, uint16_t sheet_id, const std::vector<uint8_t>& snes_3bpp,
    const GfxSheetWritePolicy& policy, const GfxSheetPointerTables& tables) {
  ASSIGN_OR_RETURN(const auto window, InspectGfxSheetWindowHeader(rom));
  RETURN_IF_ERROR(
      ValidateGfxSheetWrite(rom, sheet_id, snes_3bpp, policy, tables));
  ASSIGN_OR_RETURN(const uint32_t old_pc,
                   ReadGfxSheetPc(rom, sheet_id, tables));
  GfxSheetInPlaceWrite plan;
  plan.sheet_id = sheet_id;
  plan.pc = old_pc;

  if (GetGfxSheetStorageKind(sheet_id) == GfxSheetStorageKind::kRaw3bpp) {
    const uint32_t end = old_pc + static_cast<uint32_t>(kGfxSheet3bppBytes);
    if (end > rom.size()) {
      return absl::OutOfRangeError(
          absl::StrFormat("Raw sheet 0x%02X at 0x%06X runs past the ROM end",
                          sheet_id, old_pc));
    }
    RETURN_IF_ERROR(CheckPolicyWrite(policy, old_pc, end));
    plan.old_stored_size = kGfxSheet3bppBytes;
    if (!std::equal(snes_3bpp.begin(), snes_3bpp.end(),
                    rom.vector().begin() + old_pc)) {
      plan.bytes = snes_3bpp;
    }
    return plan;
  }

  ASSIGN_OR_RETURN(const GfxSheetExtent extent,
                   ReadGfxSheetExtent(rom, sheet_id, tables));
  plan.old_stored_size = extent.stored_size;
  // Unchanged pixels plan no bytes; re-encoding would churn a valid stream.
  if (auto current = ReadGfxSheetData(rom, sheet_id, tables);
      current.ok() && current->size() >= kGfxSheet3bppBytes &&
      extent.decoded_size == kGfxSheet3bppBytes &&
      std::equal(snes_3bpp.begin(), snes_3bpp.end(), current->begin())) {
    return plan;
  }

  int encoded_size = 0;
  std::vector<uint8_t> encoded = gfx::HyruleMagicCompress(
      snes_3bpp.data(), static_cast<int>(snes_3bpp.size()), &encoded_size,
      /*flag=*/0);
  encoded.resize(encoded_size);
  auto check = gfx::lc_lz2::DecompressExact(encoded.data(), encoded.size(), 0,
                                            kGfxSheet3bppBytes,
                                            /*big_endian_copy=*/false);
  if (!check.ok() || check->data != snes_3bpp ||
      check->compressed_size != encoded.size()) {
    return absl::InternalError(absl::StrFormat(
        "Encoding sheet 0x%02X did not round-trip; nothing was written",
        sheet_id));
  }
  if (encoded.size() > extent.stored_size) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Sheet 0x%02X needs %zu bytes but its stream holds %zu; this sheet "
        "can only be saved in place, so the edit must compress to the same "
        "size or smaller",
        sheet_id, encoded.size(), extent.stored_size));
  }
  const uint32_t old_end = old_pc + static_cast<uint32_t>(extent.stored_size);
  const OtherSheetExtents others =
      CollectOtherExtents(rom, sheet_id, tables, window);
  for (const auto& other : others.extents) {
    if (Overlaps(old_pc, old_end, other.pc,
                 other.pc + static_cast<uint32_t>(other.stored_size))) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Sheet 0x%02X shares ROM bytes with sheet 0x%02X; an in-place "
          "write would change both",
          sheet_id, other.sheet_id));
    }
  }
  RETURN_IF_ERROR(CheckPolicyWrite(
      policy, old_pc, old_pc + static_cast<uint32_t>(encoded.size())));
  plan.bytes = std::move(encoded);
  return plan;
}

std::string_view GfxSheetWindowWorldName(GfxSheetWindowWorld world) {
  switch (world) {
    case GfxSheetWindowWorld::kLightWorld:
      return "lw";
    case GfxSheetWindowWorld::kDarkWorld:
      return "dw";
    case GfxSheetWindowWorld::kSpecialWorld:
      return "special";
    case GfxSheetWindowWorld::kDungeon:
      return "dungeon";
  }
  return "unknown";
}

absl::StatusOr<GfxSheetWindowWorld> ParseGfxSheetWindowWorld(
    absl::string_view text) {
  const std::string lower =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(text));
  if (lower == "0" || lower == "lw" || lower == "light" ||
      lower == "light_world" || lower == "lightworld") {
    return GfxSheetWindowWorld::kLightWorld;
  }
  if (lower == "1" || lower == "dw" || lower == "dark" ||
      lower == "dark_world" || lower == "darkworld") {
    return GfxSheetWindowWorld::kDarkWorld;
  }
  if (lower == "2" || lower == "special" || lower == "special_world" ||
      lower == "specialworld" || lower == "tail") {
    return GfxSheetWindowWorld::kSpecialWorld;
  }
  if (lower == "3" || lower == "dungeon" || lower == "dungeons") {
    return GfxSheetWindowWorld::kDungeon;
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "Unknown graphics window world '%s' (expected 0-3, lw, dw, special, "
      "or dungeon)",
      std::string(text)));
}

std::optional<GfxSheetWindowWorld> WindowWorldForOverworldMap(int map_id) {
  if (map_id >= 0 && map_id <= 0x3F) {
    return GfxSheetWindowWorld::kLightWorld;
  }
  if (map_id >= 0x40 && map_id <= 0x7F) {
    return GfxSheetWindowWorld::kDarkWorld;
  }
  if (map_id >= 0x80 && map_id <= 0xBF) {
    return GfxSheetWindowWorld::kSpecialWorld;
  }
  return std::nullopt;
}

uint32_t GfxSheetWindowLayout::ReadWorldSlotSnes(const Rom& rom,
                                                 GfxSheetWindowWorld world,
                                                 uint16_t sheet_id) const {
  if (!ContainsSheet(sheet_id) || static_cast<uint8_t>(world) >= world_count ||
      static_cast<size_t>(window_tables_pc) + window_tables_size > rom.size()) {
    return 0;
  }
  const size_t idx = PlaneIndex(world, sheet_id);
  const uint8_t bank = rom.data()[window_tables_pc + idx];
  const uint8_t high = rom.data()[window_tables_pc + plane_stride + idx];
  const uint8_t low = rom.data()[window_tables_pc + 2 * plane_stride + idx];
  return (static_cast<uint32_t>(bank) << 16) |
         (static_cast<uint32_t>(high) << 8) | low;
}

bool GfxSheetWindowLayout::IsWorldSlotUnclaimed(const Rom& rom,
                                                GfxSheetWindowWorld world,
                                                uint16_t sheet_id) const {
  if (!ContainsSheet(sheet_id) || static_cast<uint8_t>(world) >= world_count ||
      static_cast<size_t>(window_tables_pc) + window_tables_size > rom.size()) {
    return false;
  }
  const uint32_t snes = ReadWorldSlotSnes(rom, world, sheet_id);
  return snes == 0x000000u || snes == 0xFFFFFFu;
}

absl::StatusOr<std::optional<GfxSheetWindowLayout>> ResolveGfxSheetWindowLayout(
    const Rom& rom) {
  return InspectGfxSheetWindowHeader(rom);
}

size_t ResolveUsableGfxSheetCount(const Rom& rom) {
  if (!rom.is_loaded()) {
    return kGfxSheetCount;
  }
  const auto window = InspectGfxSheetWindowHeader(rom);
  if (window.ok() && window->has_value()) {
    return kOracleExpandedSheetCount;
  }
  if (UsesJapaneseGfxSheetTables(rom)) {
    return kGfxSheetCount;
  }
  const GfxSheetPointerTables legacy;
  const GfxSheetPointerTable table =
      ResolveGfxSheetPointerTable(rom, legacy.bank, legacy.high, legacy.low);
  if (table.oracle_expanded || table.expanded_from_rom_data) {
    return kOracleExpandedSheetCount;
  }
  return kGfxSheetCount;
}

GfxSheetPointerTables ResolveActiveGfxSheetTables(const Rom& rom,
                                                  uint16_t sheet_id) {
  const GfxSheetPointerTables legacy;
  if (!rom.is_loaded() || UsesJapaneseGfxSheetTables(rom)) {
    return legacy;
  }
  const GfxSheetPointerTable table =
      ResolveGfxSheetPointerTable(rom, legacy.bank, legacy.high, legacy.low);
  if (table.oracle_expanded ||
      (table.expanded_from_rom_data && sheet_id >= kGfxSheetCount)) {
    return GfxSheetPointerTables{table.bank_pc, table.high_pc, table.low_pc,
                                 kOracleExpandedSheetCount,
                                 kOracleExpandedTableRows};
  }
  return legacy;
}

absl::StatusOr<uint32_t> ReadGfxSheetPcForWorld(
    const Rom& rom, uint16_t sheet_id, const GfxSheetWindowLayout& window,
    std::optional<GfxSheetWindowWorld> world) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (sheet_id >= kOracleExpandedSheetCount) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Graphics sheet %d is out of range (0-%zu)", sheet_id,
                        kOracleExpandedSheetCount - 1));
  }
  if (world.has_value() && window.ContainsSheet(sheet_id)) {
    return ReadWorldSlotPcAt(rom, window, *world, sheet_id);
  }
  if (IsUnclaimedPointerRow(rom, sheet_id, window.global_tables)) {
    return absl::NotFoundError(absl::StrFormat(
        "Graphics sheet 0x%02X has an unclaimed global table row", sheet_id));
  }
  return ReadSheetPcAt(rom, sheet_id, window.global_tables,
                       /*reject_wram=*/true);
}

absl::StatusOr<uint32_t> ReadGfxSheetPcForWorld(
    const Rom& rom, uint16_t sheet_id,
    std::optional<GfxSheetWindowWorld> world) {
  ASSIGN_OR_RETURN(const auto window, InspectGfxSheetWindowHeader(rom));
  if (window.has_value()) {
    return ReadGfxSheetPcForWorld(rom, sheet_id, *window, world);
  }
  if (world.has_value() && sheet_id >= kGfxSheetCount) {
    return absl::FailedPreconditionError(
        "ROM has no per-world graphics sheet window header at $0F:FED0 "
        "(PC 0x07FED0)");
  }
  return ReadGfxSheetPc(rom, sheet_id,
                        ResolveActiveGfxSheetTables(rom, sheet_id));
}

absl::StatusOr<GfxSheetExtent> ReadGfxSheetExtentForWorld(
    const Rom& rom, uint16_t sheet_id, const GfxSheetWindowLayout& window,
    std::optional<GfxSheetWindowWorld> world) {
  ASSIGN_OR_RETURN(const uint32_t pc,
                   ReadGfxSheetPcForWorld(rom, sheet_id, window, world));
  return ReadSheetExtentAt(rom, sheet_id, pc, /*require_3bpp_size=*/false);
}

absl::StatusOr<std::vector<uint8_t>> ReadGfxSheetDataForWorld(
    const Rom& rom, uint16_t sheet_id, const GfxSheetWindowLayout& window,
    std::optional<GfxSheetWindowWorld> world) {
  ASSIGN_OR_RETURN(const GfxSheetExtent extent,
                   ReadGfxSheetExtentForWorld(rom, sheet_id, window, world));
  return ReadSheetDataAt(rom, extent);
}

absl::StatusOr<std::vector<uint8_t>> ReadGfxSheetDataForWorld(
    const Rom& rom, uint16_t sheet_id,
    std::optional<GfxSheetWindowWorld> world) {
  ASSIGN_OR_RETURN(const auto window, InspectGfxSheetWindowHeader(rom));
  if (window.has_value()) {
    return ReadGfxSheetDataForWorld(rom, sheet_id, *window, world);
  }
  if (world.has_value() && sheet_id >= kGfxSheetCount) {
    return absl::FailedPreconditionError(
        "ROM has no per-world graphics sheet window header at $0F:FED0 "
        "(PC 0x07FED0)");
  }
  return ReadGfxSheetData(rom, sheet_id,
                          ResolveActiveGfxSheetTables(rom, sheet_id));
}

absl::StatusOr<GfxSheetWriteResult> WriteGfxSheetForWorld(
    Rom& rom, uint16_t sheet_id, std::optional<GfxSheetWindowWorld> world,
    const std::vector<uint8_t>& snes_3bpp, const GfxSheetWritePolicy& policy) {
  ASSIGN_OR_RETURN(const auto window, InspectGfxSheetWindowHeader(rom));
  if (!window.has_value()) {
    if (world.has_value()) {
      return absl::FailedPreconditionError(
          "ROM has no per-world graphics sheet window header at $0F:FED0 "
          "(PC 0x07FED0)");
    }
    return WriteGfxSheet(rom, sheet_id, snes_3bpp, policy,
                         ResolveActiveGfxSheetTables(rom, sheet_id));
  }
  if (sheet_id >= kOracleExpandedSheetCount) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Graphics sheet %d is out of range (0-%zu)", sheet_id,
                        kOracleExpandedSheetCount - 1));
  }
  const GfxSheetStorageKind kind = GetGfxSheetStorageKind(sheet_id);
  if (kind == GfxSheetStorageKind::kCompressed2bpp) {
    return absl::UnimplementedError(absl::StrFormat(
        "Graphics sheet 0x%02X is 2bpp; 2bpp sheets are read-only", sheet_id));
  }
  if (snes_3bpp.size() != kGfxSheet3bppBytes) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Sheet 0x%02X data is %zu bytes; a 3bpp sheet is exactly 0x%zX",
        sheet_id, snes_3bpp.size(), kGfxSheet3bppBytes));
  }

  const bool target_window =
      world.has_value() && window->ContainsSheet(sheet_id);
  if (target_window) {
    const size_t w_idx = static_cast<size_t>(*world);
    if (policy.world_reserved_sheets[w_idx].count(sheet_id) != 0 ||
        (!policy.has_world_reserved_sheets &&
         policy.reserved_sheets.count(sheet_id) != 0)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Graphics sheet 0x%02X in %.*s window is reserved by the project and "
          "must not be written",
          sheet_id, static_cast<int>(GfxSheetWindowWorldName(*world).size()),
          GfxSheetWindowWorldName(*world).data()));
    }
    RETURN_IF_ERROR(
        ValidateReservedBlocks(rom, sheet_id, snes_3bpp, policy, [&]() {
          return ReadGfxSheetDataForWorld(rom, sheet_id, *window, *world);
        }));
    return WriteCompressedOrRawSheetInternal(
        rom, sheet_id, snes_3bpp, policy, window->global_tables, window, world);
  }

  RETURN_IF_ERROR(ValidateGfxSheetWrite(rom, sheet_id, snes_3bpp, policy,
                                        window->global_tables));
  return WriteCompressedOrRawSheetInternal(rom, sheet_id, snes_3bpp, policy,
                                           window->global_tables, window,
                                           std::nullopt);
}

}  // namespace yaze::zelda3
