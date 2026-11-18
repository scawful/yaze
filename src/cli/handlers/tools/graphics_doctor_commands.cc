#include "cli/handlers/tools/graphics_doctor_commands.h"

#include <algorithm>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/gfx/util/compression.h"
#include "cli/handlers/tools/diagnostic_types.h"
#include "core/hack_manifest.h"
#include "core/rom_settings.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "rom/snes.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze {
namespace cli {

namespace {

constexpr uint32_t kNumGfxSheets = zelda3::kGfxSheetCount;
constexpr uint32_t kNumMainBlocksets = 37;
constexpr uint32_t kNumRoomBlocksets = 82;
constexpr uint32_t kNumSpritesets = 144;
// Spriteset value + 0x73 = graphics sheet id.
constexpr uint32_t kSpriteSheetBase = 0x73;

void AddFinding(DiagnosticReport& report, const std::string& id,
                DiagnosticSeverity severity, const std::string& message,
                const std::string& location,
                const std::string& suggested_action = "") {
  DiagnosticFinding finding;
  finding.id = id;
  finding.severity = severity;
  finding.message = message;
  finding.location = location;
  finding.suggested_action = suggested_action;
  finding.fixable = false;
  report.AddFinding(finding);
}

bool IsSelected(int target_sheet, uint32_t sheet) {
  return target_sheet < 0 || static_cast<uint32_t>(target_sheet) == sheet;
}

// Resolves every sheet through the pointer tables at PC 0x4F80 (bank),
// 0x505F (high) and 0x513E (low), decodes compressed sheets exactly as the
// game does, and checks the decoded size against the game's WRAM buffer.
// Extents are collected for all sheets so overlap checks see the whole ROM.
std::vector<std::optional<zelda3::GfxSheetExtent>> ScanSheets(
    const Rom& rom, DiagnosticReport& report, int target_sheet, bool verbose,
    int& successful, int& failed, int& oversized) {
  std::vector<std::optional<zelda3::GfxSheetExtent>> extents(kNumGfxSheets);
  int reported = 0;
  for (uint32_t sheet = 0; sheet < kNumGfxSheets; ++sheet) {
    auto extent = zelda3::ReadGfxSheetExtent(rom, static_cast<uint16_t>(sheet));
    const bool selected = IsSelected(target_sheet, sheet);
    if (!extent.ok()) {
      if (selected) {
        ++failed;
        if (verbose || reported++ < 10) {
          AddFinding(report, "sheet_unreadable", DiagnosticSeverity::kError,
                     absl::StrFormat("Sheet 0x%02X cannot be read: %s", sheet,
                                     extent.status().message()),
                     absl::StrFormat("Sheet 0x%02X", sheet));
        }
      }
      continue;
    }
    extents[sheet] = *extent;
    if (!selected) {
      continue;
    }
    ++successful;

    const size_t expected =
        extent->kind == zelda3::GfxSheetStorageKind::kCompressed2bpp
            ? zelda3::kGfxSheet2bppBytes
            : zelda3::kGfxSheet3bppBytes;
    if (extent->decoded_size != expected) {
      ++oversized;
      AddFinding(
          report, "sheet_decoded_size", DiagnosticSeverity::kError,
          absl::StrFormat("Sheet 0x%02X (%s) decodes to 0x%zX bytes; the game "
                          "expects 0x%zX",
                          sheet, zelda3::GfxSheetStorageKindName(extent->kind),
                          extent->decoded_size, expected),
          absl::StrFormat("Sheet 0x%02X at 0x%06X", sheet, extent->pc),
          "A longer stream overwrites the next sheet in WRAM; re-save the "
          "sheet with the graphics editor");
    }
  }
  return extents;
}

// Two sheets with the same pointer and length share data (vanilla aliases
// 0x71/0xDD and 0x72/0xDE). Any other overlap means one sheet's stream runs
// into another's.
void CheckSheetOverlaps(
    const std::vector<std::optional<zelda3::GfxSheetExtent>>& extents,
    DiagnosticReport& report, int target_sheet, int& aliased,
    int& overlapping) {
  for (uint32_t a = 0; a < extents.size(); ++a) {
    if (!extents[a].has_value()) {
      continue;
    }
    for (uint32_t b = a + 1; b < extents.size(); ++b) {
      if (!extents[b].has_value() ||
          !(IsSelected(target_sheet, a) || IsSelected(target_sheet, b))) {
        continue;
      }
      const auto& ea = *extents[a];
      const auto& eb = *extents[b];
      const uint64_t a_end = ea.pc + ea.stored_size;
      const uint64_t b_end = eb.pc + eb.stored_size;
      if (!(ea.pc < b_end && eb.pc < a_end)) {
        continue;
      }
      if (ea.pc == eb.pc && ea.stored_size == eb.stored_size) {
        ++aliased;
        AddFinding(report, "sheet_alias", DiagnosticSeverity::kInfo,
                   absl::StrFormat("Sheets 0x%02X and 0x%02X share the same "
                                   "data at 0x%06X",
                                   a, b, ea.pc),
                   absl::StrFormat("0x%06X", ea.pc));
      } else {
        ++overlapping;
        AddFinding(
            report, "sheet_overlap", DiagnosticSeverity::kError,
            absl::StrFormat("Sheet 0x%02X [0x%06X, 0x%06llX) overlaps sheet "
                            "0x%02X [0x%06X, 0x%06llX)",
                            a, ea.pc, static_cast<unsigned long long>(a_end), b,
                            eb.pc, static_cast<unsigned long long>(b_end)),
            absl::StrFormat("0x%06X", std::max(ea.pc, eb.pc)));
      }
    }
  }
}

// Main blocksets (word pointer at kGfxGroupsPointer, 37 x 8 sheet ids), room
// blocksets (kEntranceGfxGroup, 82 x 4 sheet ids) and spritesets
// (kSpriteBlocksetPointer, 144 x 4 values, sheet = value + 0x73) must name
// sheets that exist in the 223-entry pointer tables.
void ValidateGroupTables(const Rom& rom, DiagnosticReport& report,
                         int& invalid_refs) {
  const auto& data = rom.vector();
  int reported = 0;
  auto report_ref = [&](const std::string& group, uint32_t index, int slot,
                        uint32_t pc, uint32_t value, uint32_t sheet) {
    ++invalid_refs;
    if (reported++ < 20) {
      AddFinding(
          report, "invalid_group_sheet_ref", DiagnosticSeverity::kWarning,
          absl::StrFormat("%s %u slot %d value 0x%02X names sheet %u "
                          "(the pointer tables hold %u)",
                          group, index, slot, value, sheet, kNumGfxSheets),
          absl::StrFormat("0x%06X", pc));
    }
  };

  if (static_cast<size_t>(zelda3::kGfxGroupsPointer) + 1 < data.size()) {
    const uint32_t word = data[zelda3::kGfxGroupsPointer] |
                          (data[zelda3::kGfxGroupsPointer + 1] << 8);
    const uint32_t main_pc = SnesToPc(word);
    for (uint32_t i = 0; i < kNumMainBlocksets; ++i) {
      for (int slot = 0; slot < 8; ++slot) {
        const uint32_t pc = main_pc + i * 8 + slot;
        if (pc >= data.size()) {
          break;
        }
        if (data[pc] >= kNumGfxSheets) {
          report_ref("Main blockset", i, slot, pc, data[pc], data[pc]);
        }
      }
    }
  }

  for (uint32_t i = 0; i < kNumRoomBlocksets; ++i) {
    for (int slot = 0; slot < 4; ++slot) {
      const uint32_t pc = zelda3::kEntranceGfxGroup + i * 4 + slot;
      if (pc >= data.size()) {
        break;
      }
      if (data[pc] >= kNumGfxSheets) {
        report_ref("Room blockset", i, slot, pc, data[pc], data[pc]);
      }
    }
  }

  for (uint32_t i = 0; i < kNumSpritesets; ++i) {
    for (int slot = 0; slot < 4; ++slot) {
      const uint32_t pc = zelda3::kSpriteBlocksetPointer + i * 4 + slot;
      if (pc >= data.size()) {
        break;
      }
      const uint32_t sheet = data[pc] + kSpriteSheetBase;
      if (sheet >= kNumGfxSheets) {
        report_ref("Spriteset", i, slot, pc, data[pc], sheet);
      }
    }
  }

  if (invalid_refs > 0) {
    AddFinding(report, "group_ref_summary", DiagnosticSeverity::kInfo,
               absl::StrFormat("Found %d group slot(s) naming a sheet past "
                               "the pointer tables",
                               invalid_refs),
               "Graphics group tables");
  }
}

// Empty sheets are normal (filler and reserved sheets); all-0xFF sheets
// usually mean erased or uninitialized data.
void CheckSheetContents(
    const Rom& rom,
    const std::vector<std::optional<zelda3::GfxSheetExtent>>& extents,
    DiagnosticReport& report, int target_sheet, bool verbose, int& empty_sheets,
    int& suspicious_sheets) {
  for (uint32_t sheet = 0; sheet < extents.size(); ++sheet) {
    if (!extents[sheet].has_value() || !IsSelected(target_sheet, sheet)) {
      continue;
    }
    auto data = zelda3::ReadGfxSheetData(rom, static_cast<uint16_t>(sheet));
    if (!data.ok() || data->empty()) {
      continue;
    }
    const bool all_zero = std::all_of(data->begin(), data->end(),
                                      [](uint8_t b) { return b == 0x00; });
    const bool all_ff = std::all_of(data->begin(), data->end(),
                                    [](uint8_t b) { return b == 0xFF; });
    const std::string location =
        absl::StrFormat("Sheet 0x%02X at 0x%06X", sheet, extents[sheet]->pc);
    if (all_zero) {
      if (verbose || empty_sheets < 10) {
        AddFinding(report, "empty_sheet", DiagnosticSeverity::kInfo,
                   absl::StrFormat("Sheet 0x%02X is all zeros (empty)", sheet),
                   location);
      }
      ++empty_sheets;
    } else if (all_ff) {
      if (verbose || suspicious_sheets < 10) {
        AddFinding(
            report, "erased_sheet", DiagnosticSeverity::kWarning,
            absl::StrFormat("Sheet 0x%02X is all 0xFF (erased/uninitialized)",
                            sheet),
            location, "Sheet may need to be restored");
      }
      ++suspicious_sheets;
    }
  }
}

constexpr size_t kLz2WorstCase3bppBytes = 1541;
// 90% of the 1,541-byte worst-case LC-LZ2 ceiling (ceil(1541 * 0.9) = 1387).
constexpr size_t kLz2NearCeilingBytes = 1387;

struct HeadroomSheetRow {
  uint16_t sheet_id = 0;
  zelda3::GfxSheetExtent extent;
  size_t slot_size = 0;
  size_t slack_bytes = 0;
  bool aliased = false;
  bool has_lz2_ceiling = false;
  double ceiling_pct = 0.0;
  bool near_ceiling = false;
};

struct HeadroomRegionRow {
  uint32_t begin_pc = 0;
  uint32_t end_pc = 0;
  uint32_t start_snes = 0;
  uint32_t end_snes = 0;
  size_t total_bytes = 0;
  size_t used_bytes = 0;
  size_t free_bytes = 0;
  size_t largest_gap_bytes = 0;
  size_t worst_case_sheets_fit = 0;
};

absl::StatusOr<zelda3::GfxSheetExtent> ReadAnySheetExtent(
    const Rom& rom, uint16_t sheet_id,
    const zelda3::GfxSheetPointerTables& tables) {
  if (sheet_id < zelda3::kGfxSheetCount) {
    return zelda3::ReadGfxSheetExtent(rom, sheet_id, tables);
  }
  const auto& data = rom.vector();
  for (uint32_t table : {tables.bank, tables.high, tables.low}) {
    if (static_cast<size_t>(table) + sheet_id >= data.size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Graphics pointer table at 0x%06X is past the ROM end", table));
    }
  }
  const uint32_t snes =
      (static_cast<uint32_t>(data[tables.bank + sheet_id]) << 16) |
      (static_cast<uint32_t>(data[tables.high + sheet_id]) << 8) |
      data[tables.low + sheet_id];
  if (snes == 0x000000 || snes == 0xFFFFFF) {
    return absl::NotFoundError("Unclaimed extended sheet row");
  }
  const uint8_t bank = static_cast<uint8_t>(snes >> 16);
  if ((snes & 0xFFFF) < 0x8000 || bank == 0x7E || bank == 0x7F) {
    return absl::DataLossError(absl::StrFormat(
        "Sheet 0x%02X pointer $%06X is not a valid LoROM ROM address", sheet_id,
        snes));
  }
  const uint32_t pc = SnesToPc(snes);
  if (pc >= data.size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Sheet 0x%02X pointer $%06X (PC 0x%06X) is past the ROM end", sheet_id,
        snes, pc));
  }
  ASSIGN_OR_RETURN(auto decoded,
                   gfx::lc_lz2::DecompressExact(data.data(), data.size(), pc,
                                                /*max_output=*/0x8000,
                                                /*big_endian_copy=*/false));
  zelda3::GfxSheetExtent extent;
  extent.sheet_id = sheet_id;
  extent.kind = zelda3::GetGfxSheetStorageKind(sheet_id);
  extent.pc = pc;
  extent.stored_size = decoded.compressed_size;
  extent.decoded_size = decoded.data.size();
  return extent;
}

absl::Status ExecuteHeadroomReport(const Rom& rom,
                                   const resources::ArgumentParser& parser,
                                   const core::HackManifest* project_manifest,
                                   resources::OutputFormatter& formatter) {
  std::optional<core::HackManifest> loaded_manifest;
  const core::HackManifest* manifest = project_manifest;
  if (auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value()) {
    loaded_manifest.emplace();
    RETURN_IF_ERROR(loaded_manifest->LoadFromFile(*manifest_path));
    manifest = &*loaded_manifest;
  }

  const auto& vc = zelda3::kVersionConstantsMap.at(
      zelda3::UsesJapaneseGfxSheetTables(rom) ? zelda3_version::JP
                                              : zelda3_version::US);
  const uint32_t ptr1 = core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldGfxPtr1, vc.kOverworldGfxPtr1);
  const uint32_t ptr2 = core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldGfxPtr2, vc.kOverworldGfxPtr2);
  const uint32_t ptr3 = core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldGfxPtr3, vc.kOverworldGfxPtr3);
  const zelda3::GfxSheetPointerTable resolved =
      zelda3::ResolveGfxSheetPointerTable(rom, ptr1, ptr2, ptr3);
  const zelda3::GfxSheetPointerTables tables{resolved.bank_pc, resolved.high_pc,
                                             resolved.low_pc};
  const uint32_t sheet_count = resolved.count;

  auto sheet_arg = parser.GetInt("sheet");
  const bool single_sheet = sheet_arg.ok();
  const int target_sheet = single_sheet ? *sheet_arg : -1;
  if (single_sheet &&
      (target_sheet < 0 || target_sheet >= static_cast<int>(sheet_count))) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Sheet ID %d out of range (0-%u)", target_sheet, sheet_count - 1));
  }

  std::vector<std::optional<zelda3::GfxSheetExtent>> extents(sheet_count);
  int active_sheets = 0;
  int unclaimed_sheets = 0;
  int failed_sheets = 0;
  for (uint32_t sheet = 0; sheet < sheet_count; ++sheet) {
    auto extent = ReadAnySheetExtent(rom, static_cast<uint16_t>(sheet), tables);
    if (extent.ok()) {
      extents[sheet] = *extent;
      ++active_sheets;
    } else if (extent.status().code() == absl::StatusCode::kNotFound) {
      ++unclaimed_sheets;
    } else {
      ++failed_sheets;
    }
  }

  std::vector<HeadroomRegionRow> region_rows;
  std::vector<zelda3::GfxSheetPcRange> alloc_pc_regions;
  if (manifest != nullptr && manifest->loaded()) {
    for (const auto& range :
         manifest->graphics_sheet_layout().allocation_regions) {
      if ((range.start & 0xFFFFu) < 0x8000u) {
        continue;
      }
      const uint32_t begin = SnesToPc(range.start);
      const uint32_t end = SnesToPc(range.end);
      if (begin < end && end <= rom.size()) {
        alloc_pc_regions.push_back({begin, end});
        HeadroomRegionRow row;
        row.begin_pc = begin;
        row.end_pc = end;
        row.start_snes = range.start;
        row.end_snes = range.end;
        row.total_bytes = end - begin;
        region_rows.push_back(row);
      }
    }
  }

  std::map<std::pair<uint32_t, size_t>, int> stream_refs;
  std::vector<zelda3::GfxSheetPcRange> occupied;
  for (const auto& extent : extents) {
    if (!extent.has_value()) {
      continue;
    }
    ++stream_refs[{extent->pc, extent->stored_size}];
    occupied.push_back(
        {extent->pc, static_cast<uint32_t>(extent->pc + extent->stored_size)});
  }
  const uint32_t table_rows =
      (resolved.oracle_expanded || resolved.expanded_from_rom_data)
          ? zelda3::kMaxGfxSheets
          : zelda3::kLegacyNumGfxSheets;
  for (uint32_t table : {tables.bank, tables.high, tables.low}) {
    occupied.push_back({table, table + table_rows});
  }
  std::sort(occupied.begin(), occupied.end(), [](const auto& a, const auto& b) {
    return a.begin < b.begin || (a.begin == b.begin && a.end < b.end);
  });

  std::vector<uint32_t> unique_starts;
  unique_starts.reserve(stream_refs.size());
  for (const auto& [key, count] : stream_refs) {
    (void)count;
    unique_starts.push_back(key.first);
  }
  std::sort(unique_starts.begin(), unique_starts.end());

  size_t total_region_bytes = 0;
  size_t total_region_free_bytes = 0;
  size_t largest_region_gap_bytes = 0;
  for (auto& region : region_rows) {
    uint32_t cursor = region.begin_pc;
    auto add_gap = [&](uint32_t gap_end) {
      if (gap_end > cursor) {
        const size_t gap = gap_end - cursor;
        region.free_bytes += gap;
        region.largest_gap_bytes = std::max(region.largest_gap_bytes, gap);
        region.worst_case_sheets_fit += gap / kLz2WorstCase3bppBytes;
      }
    };
    for (const auto& used : occupied) {
      if (used.end <= cursor || used.begin >= region.end_pc) {
        continue;
      }
      add_gap(std::min(used.begin, region.end_pc));
      cursor = std::max(cursor, used.end);
      if (cursor >= region.end_pc) {
        break;
      }
    }
    if (cursor < region.end_pc) {
      add_gap(region.end_pc);
    }
    region.used_bytes = region.total_bytes - region.free_bytes;
    total_region_bytes += region.total_bytes;
    total_region_free_bytes += region.free_bytes;
    largest_region_gap_bytes =
        std::max(largest_region_gap_bytes, region.largest_gap_bytes);
  }

  std::vector<HeadroomSheetRow> rows;
  std::vector<HeadroomSheetRow> near_ceiling_rows;
  for (uint32_t sheet = 0; sheet < sheet_count; ++sheet) {
    if (!extents[sheet].has_value()) {
      continue;
    }
    const auto& ext = *extents[sheet];
    HeadroomSheetRow row;
    row.sheet_id = static_cast<uint16_t>(sheet);
    row.extent = ext;
    row.aliased = stream_refs[{ext.pc, ext.stored_size}] > 1;
    const uint32_t end = ext.pc + static_cast<uint32_t>(ext.stored_size);
    uint32_t bound = end;
    if (!row.aliased) {
      const uint32_t bank_end = (ext.pc & ~0x7FFFu) + 0x8000u;
      bound = std::min<uint32_t>(bank_end, static_cast<uint32_t>(rom.size()));
      for (const auto& reg : alloc_pc_regions) {
        if (ext.pc >= reg.begin && ext.pc < reg.end) {
          bound = std::min(bound, reg.end);
        }
      }
      const auto next_it =
          std::upper_bound(unique_starts.begin(), unique_starts.end(), ext.pc);
      if (next_it != unique_starts.end()) {
        bound = std::min(bound, *next_it);
      }
    }
    row.slack_bytes = bound > end ? bound - end : 0;
    row.slot_size = ext.stored_size + row.slack_bytes;
    row.has_lz2_ceiling =
        ext.kind == zelda3::GfxSheetStorageKind::kCompressed3bpp;
    if (row.has_lz2_ceiling) {
      row.ceiling_pct = 100.0 * static_cast<double>(ext.stored_size) /
                        static_cast<double>(kLz2WorstCase3bppBytes);
      row.near_ceiling = ext.stored_size >= kLz2NearCeilingBytes;
    }
    if (row.near_ceiling && IsSelected(target_sheet, sheet)) {
      near_ceiling_rows.push_back(row);
    }
    if (IsSelected(target_sheet, sheet)) {
      rows.push_back(row);
    }
  }

  const char* table_mode = resolved.oracle_expanded ? "oracle_expanded"
                           : resolved.expanded_from_rom_data
                               ? "expanded_from_rom_data"
                               : "vanilla";
  formatter.AddField("mode", "headroom");
  formatter.AddField("table_mode", table_mode);
  formatter.AddField("total_sheets", static_cast<int>(sheet_count));
  formatter.AddField("active_sheets", active_sheets);
  formatter.AddField("unclaimed_sheets", unclaimed_sheets);
  formatter.AddField("failed_decompressions", failed_sheets);
  formatter.AddField("lz2_ceiling_bytes",
                     static_cast<int>(kLz2WorstCase3bppBytes));
  formatter.AddField("near_ceiling_threshold_bytes",
                     static_cast<int>(kLz2NearCeilingBytes));
  formatter.AddField("near_ceiling_count",
                     static_cast<int>(near_ceiling_rows.size()));
  formatter.AddField("total_region_bytes",
                     static_cast<int>(total_region_bytes));
  formatter.AddField(
      "total_region_used_bytes",
      static_cast<int>(total_region_bytes - total_region_free_bytes));
  formatter.AddField("total_region_free_bytes",
                     static_cast<int>(total_region_free_bytes));
  formatter.AddField("largest_region_gap_bytes",
                     static_cast<int>(largest_region_gap_bytes));

  nlohmann::json near_json = nlohmann::json::array();
  for (const auto& row : near_ceiling_rows) {
    near_json.push_back({
        {"sheet", absl::StrFormat("0x%02X", row.sheet_id)},
        {"sheet_id", row.sheet_id},
        {"pc", absl::StrFormat("0x%06X", row.extent.pc)},
        {"stored_size", row.extent.stored_size},
        {"slot_size", row.slot_size},
        {"slack_bytes", row.slack_bytes},
        {"ceiling_pct", row.ceiling_pct},
    });
  }
  formatter.AddRawJsonField("near_ceiling_sheets", near_json.dump());

  nlohmann::json regions_json = nlohmann::json::array();
  for (const auto& region : region_rows) {
    regions_json.push_back({
        {"start_pc", absl::StrFormat("0x%06X", region.begin_pc)},
        {"end_pc", absl::StrFormat("0x%06X", region.end_pc)},
        {"start_snes", absl::StrFormat("0x%06X", region.start_snes)},
        {"end_snes", absl::StrFormat("0x%06X", region.end_snes)},
        {"total_bytes", region.total_bytes},
        {"used_bytes", region.used_bytes},
        {"free_bytes", region.free_bytes},
        {"largest_gap_bytes", region.largest_gap_bytes},
        {"worst_case_sheets_fit", region.worst_case_sheets_fit},
    });
  }
  formatter.AddRawJsonField("allocation_regions", regions_json.dump());

  nlohmann::json sheets_json = nlohmann::json::array();
  for (const auto& row : rows) {
    nlohmann::json entry = {
        {"sheet", absl::StrFormat("0x%02X", row.sheet_id)},
        {"sheet_id", row.sheet_id},
        {"kind", zelda3::GfxSheetStorageKindName(row.extent.kind)},
        {"pc", absl::StrFormat("0x%06X", row.extent.pc)},
        {"stored_size", row.extent.stored_size},
        {"decoded_size", row.extent.decoded_size},
        {"slot_size", row.slot_size},
        {"slack_bytes", row.slack_bytes},
        {"aliased", row.aliased},
        {"near_ceiling", row.near_ceiling},
    };
    if (row.has_lz2_ceiling) {
      entry["ceiling_bytes"] = kLz2WorstCase3bppBytes;
      entry["ceiling_pct"] = row.ceiling_pct;
    } else {
      entry["ceiling_bytes"] = nullptr;
      entry["ceiling_pct"] = nullptr;
    }
    sheets_json.push_back(std::move(entry));
  }
  formatter.AddRawJsonField("sheets", sheets_json.dump());

  if (!formatter.IsJson()) {
    std::ostringstream text;
    text << "\n=== Graphics Headroom Report (" << table_mode << ") ===\n";
    text << absl::StrFormat(
        "Sheets: %d active, %d unclaimed, %d failed (of %u)\n", active_sheets,
        unclaimed_sheets, failed_sheets, sheet_count);
    text << absl::StrFormat(
        "Near 3bpp LC-LZ2 ceiling (>= 90%%, >= %zu / %zu bytes): %zu "
        "sheet(s)\n",
        kLz2NearCeilingBytes, kLz2WorstCase3bppBytes, near_ceiling_rows.size());
    if (!near_ceiling_rows.empty()) {
      for (const auto& row : near_ceiling_rows) {
        text << absl::StrFormat(
            "  0x%02X: %4zu / %zu bytes (%.1f%%) at 0x%06X (slot=%zu, "
            "slack=%zu)\n",
            row.sheet_id, row.extent.stored_size, kLz2WorstCase3bppBytes,
            row.ceiling_pct, row.extent.pc, row.slot_size, row.slack_bytes);
      }
    }
    text << "\nAllocation Regions "
            "(graphics_sheet_regions.allocation_regions):\n";
    if (region_rows.empty()) {
      text << "  (none; pass --project-context or --manifest)\n";
    } else {
      for (const auto& r : region_rows) {
        text << absl::StrFormat(
            "  $%06X-$%06X (PC 0x%06X-0x%06X): total=%zu used=%zu free=%zu "
            "largest_gap=%zu worst_case_fit=%zu\n",
            r.start_snes, r.end_snes, r.begin_pc, r.end_pc, r.total_bytes,
            r.used_bytes, r.free_bytes, r.largest_gap_bytes,
            r.worst_case_sheets_fit);
      }
      text << absl::StrFormat(
          "  Total: total=%zu used=%zu free=%zu largest_gap=%zu\n",
          total_region_bytes, total_region_bytes - total_region_free_bytes,
          total_region_free_bytes, largest_region_gap_bytes);
    }
    text << "\nPer-Sheet Headroom:\n";
    text << "  Sheet  Kind             PC        Stored   Slot   Slack  "
            "Ceiling%\n";
    for (const auto& row : rows) {
      const std::string pct_str =
          row.has_lz2_ceiling ? absl::StrFormat("%5.1f%%%s", row.ceiling_pct,
                                                row.near_ceiling ? "*" : " ")
                              : "   n/a ";
      text << absl::StrFormat(
          "  0x%02X   %-15s  0x%06X  %6zu  %6zu  %5zu  %s%s\n", row.sheet_id,
          zelda3::GfxSheetStorageKindName(row.extent.kind), row.extent.pc,
          row.extent.stored_size, row.slot_size, row.slack_bytes, pct_str,
          row.aliased ? " (aliased)" : "");
    }
    formatter.AddRawText(text.str());
  }

  return absl::OkStatus();
}

}  // namespace

absl::Status GraphicsDoctorCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  bool verbose = parser.HasFlag("verbose");
  // Every sheet is always scanned; --all is kept for compatibility.
  (void)parser.HasFlag("all");

  DiagnosticReport report;

  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }

  if (parser.HasFlag("headroom")) {
    const core::HackManifest* project_manifest =
        (project_ != nullptr && project_->hack_manifest.loaded())
            ? &project_->hack_manifest
            : nullptr;
    return ExecuteHeadroomReport(*rom, parser, project_manifest, formatter);
  }

  // Check for specific sheet
  auto sheet_arg = parser.GetInt("sheet");
  bool single_sheet = sheet_arg.ok();
  int target_sheet = single_sheet ? *sheet_arg : -1;

  if (single_sheet) {
    if (target_sheet < 0 || target_sheet >= static_cast<int>(kNumGfxSheets)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Sheet ID %d out of range (0-%d)", target_sheet, kNumGfxSheets - 1));
    }
  }

  // 1-2. Resolve pointers, decode every sheet, check decoded sizes
  int successful_decomp = 0;
  int failed_decomp = 0;
  int oversized_sheets = 0;
  const auto extents =
      ScanSheets(*rom, report, target_sheet, verbose, successful_decomp,
                 failed_decomp, oversized_sheets);
  if (single_sheet && extents[target_sheet].has_value()) {
    formatter.AddField("decoded_size",
                       static_cast<int>(extents[target_sheet]->decoded_size));
    formatter.AddField("stored_size",
                       static_cast<int>(extents[target_sheet]->stored_size));
    formatter.AddField("pc_offset",
                       absl::StrFormat("0x%06X", extents[target_sheet]->pc));
  }

  // 3. Overlapping or aliased sheet data
  int aliased_sheets = 0;
  int overlapping_sheets = 0;
  CheckSheetOverlaps(extents, report, target_sheet, aliased_sheets,
                     overlapping_sheets);

  // 4. Blockset and spriteset references
  int invalid_group_refs = 0;
  if (!single_sheet) {
    ValidateGroupTables(*rom, report, invalid_group_refs);
  }

  // 5. Sheet contents
  int empty_sheets = 0;
  int suspicious_sheets = 0;
  CheckSheetContents(*rom, extents, report, target_sheet, verbose, empty_sheets,
                     suspicious_sheets);

  // Output results
  formatter.AddField("total_sheets", static_cast<int>(kNumGfxSheets));
  formatter.AddField("successful_decompressions", successful_decomp);
  formatter.AddField("failed_decompressions", failed_decomp);
  formatter.AddField("oversized_sheets", oversized_sheets);
  formatter.AddField("overlapping_sheets", overlapping_sheets);
  formatter.AddField("aliased_sheets", aliased_sheets);
  formatter.AddField("invalid_group_refs", invalid_group_refs);
  formatter.AddField("empty_sheets", empty_sheets);
  formatter.AddField("suspicious_sheets", suspicious_sheets);
  formatter.AddField("total_findings", report.TotalFindings());
  formatter.AddField("critical_count", report.critical_count);
  formatter.AddField("error_count", report.error_count);
  formatter.AddField("warning_count", report.warning_count);
  formatter.AddField("info_count", report.info_count);

  // JSON findings array
  if (formatter.IsJson()) {
    formatter.BeginArray("findings");
    for (const auto& finding : report.findings) {
      formatter.AddArrayItem(finding.FormatJson());
    }
    formatter.EndArray();
  }

  // Text output
  if (!formatter.IsJson()) {
    std::cout << "\n";
    std::cout << "╔════════════════════════════════════════════════════════════"
                 "═══╗\n";
    std::cout << "║                     GRAPHICS DOCTOR                        "
                 "   ║\n";
    std::cout << "╠════════════════════════════════════════════════════════════"
                 "═══╣\n";
    std::cout << absl::StrFormat("║  Total Sheets: %-46d ║\n",
                                 static_cast<int>(kNumGfxSheets));
    std::cout << absl::StrFormat("║  Successful Decompressions: %-33d ║\n",
                                 successful_decomp);
    std::cout << absl::StrFormat("║  Failed Decompressions: %-37d ║\n",
                                 failed_decomp);
    std::cout << absl::StrFormat("║  Empty Sheets: %-46d ║\n", empty_sheets);
    std::cout << absl::StrFormat("║  Suspicious Sheets: %-41d ║\n",
                                 suspicious_sheets);
    std::cout << "╠════════════════════════════════════════════════════════════"
                 "═══╣\n";
    std::cout << absl::StrFormat(
        "║  Findings: %d total (%d errors, %d warnings, %d info)%-8s ║\n",
        report.TotalFindings(), report.error_count, report.warning_count,
        report.info_count, "");
    std::cout << "╚════════════════════════════════════════════════════════════"
                 "═══╝\n";

    if (verbose && !report.findings.empty()) {
      std::cout << "\n=== Detailed Findings ===\n";
      for (const auto& finding : report.findings) {
        std::cout << "  " << finding.FormatText() << "\n";
      }
    } else if (!verbose && report.HasProblems()) {
      std::cout << "\nUse --verbose to see detailed findings.\n";
    }

    if (!report.HasProblems()) {
      std::cout << "\n  \033[1;32mNo critical issues found.\033[0m\n";
    }
    std::cout << "\n";
  }

  return absl::OkStatus();
}

}  // namespace cli
}  // namespace yaze
