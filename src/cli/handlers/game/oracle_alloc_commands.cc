#include "cli/handlers/game/oracle_alloc_commands.h"

#include <algorithm>
#include <filesystem>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "core/project.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_tables_descriptor.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/dungeon/room_census.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_layout.h"
#include "zelda3/resource_labels.h"

namespace yaze::cli::handlers {
namespace {

namespace fs = std::filesystem;

class ScopedLabelManifestRestore {
 public:
  explicit ScopedLabelManifestRestore(zelda3::ResourceLabelProvider& provider)
      : provider_(provider), previous_(provider.hack_manifest()) {}
  ~ScopedLabelManifestRestore() { provider_.SetHackManifest(previous_); }
  ScopedLabelManifestRestore(const ScopedLabelManifestRestore&) = delete;
  ScopedLabelManifestRestore& operator=(const ScopedLabelManifestRestore&) =
      delete;

 private:
  zelda3::ResourceLabelProvider& provider_;
  const core::HackManifest* previous_ = nullptr;
};

uint16_t ReadLe16(std::span<const uint8_t> data, size_t pc) {
  return static_cast<uint16_t>(data[pc]) |
         (static_cast<uint16_t>(data[pc + 1]) << 8);
}

uint32_t ReadLe24(std::span<const uint8_t> data, size_t pc) {
  return static_cast<uint32_t>(data[pc]) |
         (static_cast<uint32_t>(data[pc + 1]) << 8) |
         (static_cast<uint32_t>(data[pc + 2]) << 16);
}

std::string FormatSnes24(uint32_t snes) {
  return absl::StrFormat("$%02X:%04X", (snes >> 16) & 0xFFu, snes & 0xFFFFu);
}

std::string FormatSlotHex(OracleAllocKind kind, int id) {
  if (kind == OracleAllocKind::kRoom || kind == OracleAllocKind::kChest) {
    return absl::StrFormat("0x%03X", id);
  }
  return absl::StrFormat("0x%02X", id);
}

std::string FormatAnySlotHex(const std::string& kind, int id) {
  if (kind == "room" || kind == "chest") {
    return absl::StrFormat("0x%03X", id);
  }
  return absl::StrFormat("0x%02X", id);
}

absl::Status LoadAllocProjectFolder(const fs::path& folder,
                                    core::HackManifest* manifest) {
  for (const fs::path candidate : {folder / "Roms" / "hack_manifest.json",
                                   folder / "hack_manifest.json"}) {
    std::error_code ec;
    if (fs::exists(candidate, ec)) {
      RETURN_IF_ERROR(manifest->LoadFromFile(candidate.string()));
      break;
    }
  }
  return manifest->LoadProjectRegistry(folder.string());
}

absl::Status LoadAllocProjectData(const std::string& project_arg,
                                  core::HackManifest* manifest) {
  const fs::path path(project_arg);
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    return absl::NotFoundError(
        absl::StrFormat("--project path does not exist: %s", project_arg));
  }
  const bool is_folder =
      fs::is_directory(path, ec) && path.extension() != ".yazeproj";
  if (is_folder) {
    return LoadAllocProjectFolder(path, manifest);
  }
  project::YazeProject project;
  absl::Status status;
  {
    ScopedLabelManifestRestore restore(zelda3::GetResourceLabels());
    try {
      status = project.Open(project_arg);
    } catch (const std::exception& error) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Cannot load project '%s': %s", project_arg, error.what()));
    }
  }
  if (!status.ok()) {
    return status;
  }
  *manifest = project.hack_manifest;
  return absl::OkStatus();
}

const char* EntranceLayoutKindName(zelda3::EntranceLayoutKind kind) {
  switch (kind) {
    case zelda3::EntranceLayoutKind::kLegacy:
      return "legacy";
    case zelda3::EntranceLayoutKind::kZscreamExpanded:
      return "zscream-expanded";
  }
  return "unknown";
}

nlohmann::ordered_json DomainToJson(const OracleAllocDomainStatus& domain) {
  nlohmann::ordered_json j;
  j["kind"] = domain.kind;
  j["source"] = domain.source;
  j["capacity"] = domain.capacity;
  j["used"] = domain.used;
  j["free"] = domain.free;
  if (domain.kind == "room") {
    j["reclaimable"] = domain.reclaimable;
  }
  j["blocked"] = domain.blocked;
  if (domain.blocked && !domain.blocked_reason.empty()) {
    j["blocked_reason"] = domain.blocked_reason;
  }
  if (!domain.reserved_ids.empty()) {
    j["reserved_ids"] = domain.reserved_ids;
    j["reserved_reason"] = domain.reserved_reason;
  }
  if (domain.first_free().has_value()) {
    j["next_id"] = *domain.first_free();
    j["next_id_hex"] = FormatAnySlotHex(domain.kind, *domain.first_free());
  } else {
    j["next_id"] = nullptr;
    j["next_id_hex"] = nullptr;
  }
  return j;
}

std::string FormatAllocStatusText(const OracleAllocStatusReport& report) {
  std::ostringstream os;
  os << absl::StrFormat("OOSR: %s (rooms=%d, dungeon-entrances=%d, %s)\n",
                        report.oosr_present
                            ? absl::StrFormat("v%u", report.oosr_version)
                            : "absent",
                        report.room_count, report.regular_entrance_count,
                        report.entrance_layout_kind);
  os << absl::StrFormat(
      "OOSX: %s (flags=0x%04X, chests=%s / PC 0x%06X)\n\n",
      report.oosx_present ? absl::StrFormat("v%u", report.oosx_version)
                          : "absent",
      report.oosx_flags, absl::StrFormat("$%06X", report.chests_snes),
      report.chests_pc);
  os << "Kind               Cap   Used   Free  Next     Source\n";
  os << "------------------------------------------------------------------\n";
  for (const auto* d :
       {&report.room, &report.dungeon_entrance, &report.ow_entrance,
        &report.exit, &report.hole, &report.chest, &report.dungeon_id}) {
    const std::string next_str =
        d->first_free().has_value()
            ? FormatAnySlotHex(d->kind, *d->first_free())
            : (d->blocked ? "MERGED" : "FULL");
    os << absl::StrFormat("%-16s %5d  %5d  %5d  %-8s %s\n", d->kind,
                          d->capacity, d->used, d->free, next_str, d->source);
  }
  return os.str();
}

}  // namespace

absl::StatusOr<OracleAllocKind> ParseOracleAllocKind(const std::string& raw) {
  const std::string key = absl::AsciiStrToLower(raw);
  if (key == "room" || key == "rooms") {
    return OracleAllocKind::kRoom;
  }
  if (key == "dungeon-entrance" || key == "dungeon_entrance" ||
      key == "dungeon-entrances") {
    return OracleAllocKind::kDungeonEntrance;
  }
  if (key == "ow-entrance" || key == "ow_entrance" || key == "ow-entrances") {
    return OracleAllocKind::kOwEntrance;
  }
  if (key == "exit" || key == "exits") {
    return OracleAllocKind::kExit;
  }
  if (key == "hole" || key == "holes") {
    return OracleAllocKind::kHole;
  }
  if (key == "chest" || key == "chests") {
    return OracleAllocKind::kChest;
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("Unknown --kind '%s' (expected: "
                      "room|dungeon-entrance|ow-entrance|exit|hole|chest)",
                      raw));
}

std::string OracleAllocKindName(OracleAllocKind kind) {
  switch (kind) {
    case OracleAllocKind::kRoom:
      return "room";
    case OracleAllocKind::kDungeonEntrance:
      return "dungeon-entrance";
    case OracleAllocKind::kOwEntrance:
      return "ow-entrance";
    case OracleAllocKind::kExit:
      return "exit";
    case OracleAllocKind::kHole:
      return "hole";
    case OracleAllocKind::kChest:
      return "chest";
  }
  return "unknown";
}

std::string OracleAllocSlotRegion(OracleAllocKind kind, int slot_id,
                                  const OracleAllocStatusReport& report) {
  switch (kind) {
    case OracleAllocKind::kRoom:
      return slot_id >= zelda3::kLegacyDungeonRoomCount ? "oosr-tail" : "base";
    case OracleAllocKind::kDungeonEntrance:
      return slot_id >= zelda3::kNumRegularDungeonEntrances
                 ? (report.oosr_present ? "oosr-extended" : "extended")
                 : "base";
    case OracleAllocKind::kOwEntrance:
      return slot_id >= rom::kExpandedOwEntranceBaseCount
                 ? (report.oosx_present ? "oosx-ext" : "extended")
                 : "base";
    case OracleAllocKind::kExit:
      return slot_id >= zelda3::kNumOverworldExits
                 ? (report.oosx_present ? "oosx-exits" : "extended")
                 : "base";
    case OracleAllocKind::kHole:
      return slot_id >= zelda3::kNumOverworldHoles
                 ? (report.oosx_present ? "oosx-holes" : "extended")
                 : "base";
    case OracleAllocKind::kChest:
      return slot_id >= zelda3::kChestTableCapacityRecords
                 ? (report.oosx_present ? "oosx-chests" : "extended")
                 : "base";
  }
  return "base";
}

absl::StatusOr<OracleAllocStatusReport> InspectOracleAllocStatusImpl(
    Rom* rom, const core::HackManifest* manifest, bool include_room_census) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  const auto& rom_data = rom->vector();

  ASSIGN_OR_RETURN(const auto room_layout,
                   zelda3::ResolveDungeonRoomLayout(rom_data));
  ASSIGN_OR_RETURN(const auto entrance_layout,
                   zelda3::ResolveEntranceLayout(
                       rom_data, zelda3::EntranceLayoutAccess::kInspect));
  ASSIGN_OR_RETURN(const auto oosx, rom::InspectExpandedTables(rom_data));
  const auto ow_layout = zelda3::InspectOverworldLayout(
      *rom, zelda3::OverworldLayoutOptions::Defaults());
  if (ow_layout.expanded_tables_invalid) {
    return absl::FailedPreconditionError(ow_layout.expanded_tables_error);
  }

  OracleAllocStatusReport report;
  report.oosr_present = room_layout.is_expanded();
  report.oosr_version = room_layout.is_expanded() ? 1 : 0;
  report.room_count = room_layout.room_count;
  report.regular_entrance_count =
      zelda3::ActiveRegularEntranceCount(entrance_layout);
  report.entrance_layout_kind = EntranceLayoutKindName(entrance_layout.kind);
  report.holes_merged_with_entrances = ow_layout.holes_merged_with_entrances;

  if (oosx.has_value()) {
    report.oosx_present = true;
    report.oosx_version = oosx->version;
    report.oosx_flags = oosx->flags;
    if (oosx->has_exits_256()) {
      report.oosx_flags_active.push_back("exits_256");
    }
    if (oosx->has_ow_entrances_256()) {
      report.oosx_flags_active.push_back("ow_entrances_256");
    }
    if (oosx->has_holes_64()) {
      report.oosx_flags_active.push_back("holes_64");
    }
    if (oosx->has_chests_512()) {
      report.oosx_flags_active.push_back("chests_512");
    }
    if (oosx->has_dungeon_ids_16()) {
      report.oosx_flags_active.push_back("dungeon_ids_16");
    }
  }

  // 1. Rooms (OOSR + ComputeRoomCensus, skipped on fast non-room queries)
  if (include_room_census) {
    zelda3::RoomCensusOptions census_opts;
    if (manifest != nullptr && manifest->loaded()) {
      if (!manifest->project_registry().dungeons.empty()) {
        census_opts.project = &manifest->project_registry();
      }
      census_opts.manifest = manifest;
    }
    ASSIGN_OR_RETURN(const auto census,
                     zelda3::ComputeRoomCensus(rom, census_opts));
    auto& d = report.room;
    d.kind = "room";
    d.source = report.oosr_present ? "OOSR $0F:FE80" : "legacy";
    d.capacity = static_cast<int>(census.rooms.size());
    d.used = census.in_use_count;
    d.reclaimable = census.reclaimable_count;
    // Prefer expanded OOSR tail slots (0x128..max-1) first, then unused base
    // slots (0x000..0x127).
    const int tail_start =
        std::min(zelda3::kLegacyDungeonRoomCount, d.capacity);
    for (int id = tail_start; id < d.capacity; ++id) {
      if (census.rooms[id].status == zelda3::RoomCensusStatus::kFree) {
        d.free_ids.push_back(id);
      } else if (census.rooms[id].status ==
                 zelda3::RoomCensusStatus::kReclaimable) {
        d.reclaimable_ids.push_back(id);
      }
    }
    for (int id = 0; id < tail_start; ++id) {
      if (census.rooms[id].status == zelda3::RoomCensusStatus::kFree) {
        d.free_ids.push_back(id);
      } else if (census.rooms[id].status ==
                 zelda3::RoomCensusStatus::kReclaimable) {
        d.reclaimable_ids.push_back(id);
      }
    }
    d.free = static_cast<int>(d.free_ids.size());
  } else {
    report.room.kind = "room";
    report.room.source = report.oosr_present ? "OOSR $0F:FE80" : "legacy";
    report.room.capacity = report.room_count;
  }

  // 2. Overworld entrances, exits, holes + live entrance ID references
  std::set<int> referenced_dungeon_entrances;
  {
    ASSIGN_OR_RETURN(const auto ow_entrances, zelda3::LoadEntrances(rom));
    auto& d = report.ow_entrance;
    d.kind = "ow-entrance";
    if (ow_layout.split_ow_entrances.has_value()) {
      const auto& split = *ow_layout.split_ow_entrances;
      d.source = absl::StrFormat(
          "%s (%s + %s)", split.is_oosx() ? "OOSX split" : "pre-OOSX overflow",
          FormatSnes24(split.base_snes), FormatSnes24(split.ext_snes));
    } else if (ow_layout.has_expanded_entrances) {
      d.source = "zscream-expanded ($1B:B35F)";
    } else {
      d.source = "legacy ($1B:B96F)";
    }
    d.capacity = static_cast<int>(ow_entrances.size());
    // Pre-OOSX overflow slots 6/7/8 belong to the Oracle build while they
    // are still $FFFF: slot 6 is the Loomi Ent $89 margin, and the
    // "Conditional slot #7/#8 init" in Overworld/entrances.asm writes Ent
    // $8A / $8B there. A sealed OOSX header stops that init.
    std::set<int> reserved_rows;
    if (ow_layout.split_ow_entrances.has_value() &&
        ow_layout.split_ow_entrances->is_pre_oosx()) {
      const int base = ow_layout.split_ow_entrances->base_count;
      reserved_rows = {base + 6, base + 7, base + 8};
      d.reserved_reason =
          "pre-OOSX overflow slots 6-8: Loomi Ent $89 margin and the "
          "Overworld/entrances.asm conditional Ent $8A/$8B init";
    }
    for (size_t i = 0; i < ow_entrances.size(); ++i) {
      if (ow_entrances[i].deleted &&
          reserved_rows.count(static_cast<int>(i)) != 0) {
        d.reserved_ids.push_back(static_cast<int>(i));
      } else if (ow_entrances[i].deleted) {
        d.free_ids.push_back(static_cast<int>(i));
      } else {
        ++d.used;
        referenced_dungeon_entrances.insert(ow_entrances[i].entrance_id_);
      }
    }
    d.free = static_cast<int>(d.free_ids.size());
  }

  {
    auto& d = report.hole;
    d.kind = "hole";
    if (report.holes_merged_with_entrances &&
        !(oosx.has_value() && oosx->has_holes_64())) {
      d.source = "merged-in-ow-entrance";
      d.capacity = 0;
      d.used = 0;
      d.free = 0;
      d.blocked = true;
      d.blocked_reason =
          "Overworld holes are merged with ow-entrance (bit 0x8000) on this "
          "ZScream layout; allocate via --kind=ow-entrance";
    } else {
      ASSIGN_OR_RETURN(const auto holes, zelda3::LoadHoles(rom));
      d.source =
          (oosx.has_value() && oosx->has_holes_64())
              ? absl::StrFormat("OOSX %s", FormatSnes24(oosx->holes_base_snes))
              : "legacy ($1B:B800)";
      d.capacity = static_cast<int>(holes.size());
      for (size_t i = 0; i < holes.size(); ++i) {
        if (holes[i].deleted) {
          d.free_ids.push_back(static_cast<int>(i));
        } else {
          ++d.used;
          referenced_dungeon_entrances.insert(holes[i].entrance_id_);
        }
      }
      d.free = static_cast<int>(d.free_ids.size());
    }
  }

  {
    ASSIGN_OR_RETURN(const auto exits, zelda3::LoadExits(rom));
    auto& d = report.exit;
    d.kind = "exit";
    d.source =
        (oosx.has_value() && oosx->has_exits_256())
            ? absl::StrFormat("OOSX %s", FormatSnes24(oosx->exits_base_snes))
            : "legacy ($02:DD8A)";
    d.capacity = static_cast<int>(exits.size());
    for (size_t i = 0; i < exits.size(); ++i) {
      if (exits[i].deleted_) {
        d.free_ids.push_back(static_cast<int>(i));
      } else {
        ++d.used;
      }
    }
    d.free = static_cast<int>(d.free_ids.size());
  }

  // 3. Regular Dungeon Entrances (ResolveEntranceLayout + ROM rows + OW refs)
  std::set<int> active_dungeon_ids;
  {
    auto& d = report.dungeon_entrance;
    d.kind = "dungeon-entrance";
    d.source =
        report.oosr_present && entrance_layout.kind ==
                                   zelda3::EntranceLayoutKind::kZscreamExpanded
            ? "OOSR + $0F:8000"
            : (entrance_layout.kind ==
                       zelda3::EntranceLayoutKind::kZscreamExpanded
                   ? "zscream-expanded ($0F:8000)"
                   : "legacy ($02:C813)");
    d.capacity = report.regular_entrance_count;
    const int expanded_start =
        std::min(zelda3::kNumRegularDungeonEntrances, d.capacity);
    std::vector<bool> slot_free(d.capacity, false);
    for (int id = 0; id < d.capacity; ++id) {
      const uint16_t room_word = ReadLe16(
          rom_data, entrance_layout.address(zelda3::EntranceField::kRoom, id));
      const uint16_t y_scroll = ReadLe16(
          rom_data,
          entrance_layout.address(zelda3::EntranceField::kYScroll, id));
      const uint16_t x_scroll = ReadLe16(
          rom_data,
          entrance_layout.address(zelda3::EntranceField::kXScroll, id));
      const uint16_t y_pos = ReadLe16(
          rom_data,
          entrance_layout.address(zelda3::EntranceField::kYPosition, id));
      const uint16_t x_pos = ReadLe16(
          rom_data,
          entrance_layout.address(zelda3::EntranceField::kXPosition, id));
      const uint8_t dungeon_id = rom_data[entrance_layout.address(
          zelda3::EntranceField::kDungeon, id)];

      const bool tombstoned =
          room_word == 0xFFFF && y_pos == 0xFFFF && x_pos == 0xFFFF;
      const bool blank_row = !tombstoned && room_word == 0 && y_scroll == 0 &&
                             x_scroll == 0 && y_pos == 0 && x_pos == 0;
      const bool is_legacy_spillover =
          id >= zelda3::kNumRegularDungeonEntrances &&
          entrance_layout.kind ==
              zelda3::EntranceLayoutKind::kZscreamExpanded &&
          (room_word != 0 || y_pos != 0 || x_pos != 0) &&
          room_word ==
              ReadLe16(rom_data, zelda3::kLegacyEntranceLayout.address(
                                     zelda3::EntranceField::kRoom, id)) &&
          y_pos ==
              ReadLe16(rom_data, zelda3::kLegacyEntranceLayout.address(
                                     zelda3::EntranceField::kYPosition, id)) &&
          x_pos ==
              ReadLe16(rom_data, zelda3::kLegacyEntranceLayout.address(
                                     zelda3::EntranceField::kXPosition, id)) &&
          dungeon_id == rom_data[zelda3::kLegacyEntranceLayout.address(
                            zelda3::EntranceField::kDungeon, id)];
      const bool referenced = referenced_dungeon_entrances.contains(id);

      if ((blank_row || tombstoned || is_legacy_spillover) && !referenced) {
        slot_free[id] = true;
      } else {
        ++d.used;
        if (dungeon_id != 0xFF && (dungeon_id & 1) == 0) {
          active_dungeon_ids.insert(dungeon_id);
        }
      }
    }
    for (int id = expanded_start; id < d.capacity; ++id) {
      if (slot_free[id]) {
        d.free_ids.push_back(id);
      }
    }
    for (int id = 0; id < expanded_start; ++id) {
      if (slot_free[id]) {
        d.free_ids.push_back(id);
      }
    }
    d.free = static_cast<int>(d.free_ids.size());
  }

  // 4. Dungeon Chests ($01:EBF6 / $01:EBFB / OOSX chests)
  {
    if (zelda3::kChestsLengthPointer + 1 >= static_cast<int>(rom_data.size()) ||
        zelda3::kChestsDataPointer1 + 2 >= static_cast<int>(rom_data.size())) {
      return absl::OutOfRangeError("ROM chest pointers out of range");
    }
    report.chests_snes = ReadLe24(rom_data, zelda3::kChestsDataPointer1);
    report.chests_pc = SnesToPc(report.chests_snes);
    const uint16_t len_bytes = ReadLe16(rom_data, zelda3::kChestsLengthPointer);

    auto& d = report.chest;
    d.kind = "chest";
    d.capacity = (oosx.has_value() && oosx->has_chests_512())
                     ? oosx->chest_capacity
                     : zelda3::kChestTableCapacityRecords;
    d.source = (oosx.has_value() && oosx->has_chests_512())
                   ? absl::StrFormat("OOSX %s", FormatSnes24(oosx->chests_snes))
                   : "legacy ($01:EBF6)";
    const int cap_bytes = d.capacity * zelda3::kChestTableRecordSize;
    if (len_bytes > cap_bytes ||
        (len_bytes % zelda3::kChestTableRecordSize) != 0) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Chest table byte length %u is invalid for capacity %d records "
          "(%d bytes)",
          len_bytes, d.capacity, cap_bytes));
    }
    d.used = len_bytes / zelda3::kChestTableRecordSize;
    d.free = d.capacity - d.used;
    for (int slot = d.used; slot < d.capacity; ++slot) {
      d.free_ids.push_back(slot);
    }
  }

  // 5. Dungeon IDs (14 even IDs legacy $00..$1A, 16 even IDs OOSX $00..$1E)
  {
    auto& d = report.dungeon_id;
    d.kind = "dungeon-id";
    d.capacity = (oosx.has_value() && oosx->has_dungeon_ids_16())
                     ? oosx->dungeon_id_capacity
                     : 14;
    d.source = (oosx.has_value() && oosx->has_dungeon_ids_16())
                   ? "OOSX DungeonIDs16 ($00..$1E)"
                   : "legacy ($00..$1A)";
    for (int idx = 0; idx < d.capacity; ++idx) {
      const int even_id = idx * 2;
      if (active_dungeon_ids.contains(even_id)) {
        ++d.used;
      } else {
        d.free_ids.push_back(even_id);
      }
    }
    d.free = static_cast<int>(d.free_ids.size());
  }

  return report;
}

absl::StatusOr<OracleAllocStatusReport> InspectOracleAllocStatus(
    Rom* rom, const core::HackManifest* manifest) {
  return InspectOracleAllocStatusImpl(rom, manifest,
                                      /*include_room_census=*/true);
}

absl::StatusOr<OracleAllocNextResult> AllocateNextOracleSlots(
    Rom* rom, OracleAllocKind kind, int count, bool include_reclaimable,
    const core::HackManifest* manifest) {
  if (count <= 0) {
    return absl::InvalidArgumentError("--count must be >= 1");
  }
  ASSIGN_OR_RETURN(const auto report, InspectOracleAllocStatusImpl(
                                          rom, manifest,
                                          /*include_room_census=*/
                                          kind == OracleAllocKind::kRoom));

  const OracleAllocDomainStatus* domain = nullptr;
  switch (kind) {
    case OracleAllocKind::kRoom:
      domain = &report.room;
      break;
    case OracleAllocKind::kDungeonEntrance:
      domain = &report.dungeon_entrance;
      break;
    case OracleAllocKind::kOwEntrance:
      domain = &report.ow_entrance;
      break;
    case OracleAllocKind::kExit:
      domain = &report.exit;
      break;
    case OracleAllocKind::kHole:
      domain = &report.hole;
      break;
    case OracleAllocKind::kChest:
      domain = &report.chest;
      break;
  }

  if (domain->blocked) {
    return absl::FailedPreconditionError(domain->blocked_reason);
  }

  OracleAllocNextResult result;
  result.kind = kind;
  result.kind_name = domain->kind;
  result.source = domain->source;
  result.capacity = domain->capacity;
  result.used = domain->used;
  result.free = domain->free;
  result.requested = count;

  for (int id : domain->free_ids) {
    if (static_cast<int>(result.allocated.size()) >= count) {
      break;
    }
    result.allocated.push_back({id, FormatSlotHex(kind, id),
                                OracleAllocSlotRegion(kind, id, report),
                                false});
  }
  if (kind == OracleAllocKind::kRoom && include_reclaimable) {
    for (int id : domain->reclaimable_ids) {
      if (static_cast<int>(result.allocated.size()) >= count) {
        break;
      }
      result.allocated.push_back({id, FormatSlotHex(kind, id),
                                  OracleAllocSlotRegion(kind, id, report),
                                  true});
    }
  }

  if (static_cast<int>(result.allocated.size()) < count) {
    return absl::ResourceExhaustedError(absl::StrFormat(
        "Insufficient free slots for kind '%s': requested %d, available %d "
        "(used %d / capacity %d)",
        domain->kind, count, static_cast<int>(result.allocated.size()),
        domain->used, domain->capacity));
  }

  return result;
}

resources::CommandHandler::Descriptor
OracleAllocStatusCommandHandler::Describe() const {
  Descriptor desc;
  desc.display_name = "Oracle Allocator Status";
  desc.summary =
      "Inspects OOSR v1 ($0F:FE80), OOSX v1 ($6D:8000), and live ROM tables "
      "to report used/free capacities and next deterministic slot across "
      "rooms, dungeon entrances, overworld entrances, exits, holes, chests, "
      "and dungeon IDs.";
  desc.entries = {
      {"--project", "Optional project path or folder for dungeon room owners",
       ""},
      {"--format", "Output format: json (default) or text", ""},
      {"--json", "Emit structured JSON output", ""},
  };
  return desc;
}

absl::Status OracleAllocStatusCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (auto fmt = parser.GetString("format"); fmt.has_value()) {
    const std::string lower = absl::AsciiStrToLower(*fmt);
    if (lower != "json" && lower != "text") {
      return absl::InvalidArgumentError("--format must be 'json' or 'text'");
    }
  }
  return absl::OkStatus();
}

absl::Status OracleAllocStatusCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  core::HackManifest manifest;
  const core::HackManifest* manifest_ptr = nullptr;
  if (auto project_arg = parser.GetString("project"); project_arg.has_value()) {
    RETURN_IF_ERROR(LoadAllocProjectData(*project_arg, &manifest));
    manifest_ptr = &manifest;
  }

  ASSIGN_OR_RETURN(const auto report,
                   InspectOracleAllocStatus(rom, manifest_ptr));

  if (formatter.IsText()) {
    formatter.AddRawText(FormatAllocStatusText(report));
    return absl::OkStatus();
  }

  nlohmann::ordered_json layout_json;
  layout_json["oosr_present"] = report.oosr_present;
  layout_json["oosr_version"] = report.oosr_version;
  layout_json["room_count"] = report.room_count;
  layout_json["regular_entrance_count"] = report.regular_entrance_count;
  layout_json["entrance_layout"] = report.entrance_layout_kind;
  layout_json["oosx_present"] = report.oosx_present;
  layout_json["oosx_version"] = report.oosx_version;
  layout_json["oosx_flags"] = absl::StrFormat("0x%04X", report.oosx_flags);
  layout_json["oosx_flags_active"] = report.oosx_flags_active;
  layout_json["chests_snes"] = absl::StrFormat("$%06X", report.chests_snes);
  layout_json["chests_pc"] = absl::StrFormat("0x%06X", report.chests_pc);
  layout_json["holes_merged_with_entrances"] =
      report.holes_merged_with_entrances;
  formatter.AddRawJsonField("layout", layout_json.dump());

  nlohmann::ordered_json slots_json;
  for (const auto* d :
       {&report.room, &report.dungeon_entrance, &report.ow_entrance,
        &report.exit, &report.hole, &report.chest, &report.dungeon_id}) {
    slots_json[d->kind] = DomainToJson(*d);
  }
  formatter.AddRawJsonField("slots", slots_json.dump());
  return absl::OkStatus();
}

resources::CommandHandler::Descriptor OracleAllocNextCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Oracle Allocator Next Slot";
  desc.summary =
      "Deterministically returns the next free ROM slot(s) for "
      "room|dungeon-entrance|ow-entrance|exit|hole|chest after inspecting "
      "OOSR, OOSX, and live ROM tables.";
  desc.entries = {
      {"--kind",
       "Allocation kind: room, dungeon-entrance, ow-entrance, exit, hole, or "
       "chest",
       ""},
      {"--count", "Number of consecutive free slots to return (default 1)", ""},
      {"--reclaimable",
       "For --kind=room, fall back to reclaimable vanilla rooms if no "
       "completely free rooms remain",
       ""},
      {"--project", "Optional project path or folder for dungeon room owners",
       ""},
      {"--format", "Output format: json (default) or text", ""},
      {"--json", "Emit structured JSON output", ""},
  };
  return desc;
}

absl::Status OracleAllocNextCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"kind"}));
  ASSIGN_OR_RETURN(const auto kind,
                   ParseOracleAllocKind(parser.GetString("kind").value()));
  (void)kind;
  if (parser.GetString("count").has_value()) {
    ASSIGN_OR_RETURN(const int count, parser.GetInt("count"));
    if (count < 1) {
      return absl::InvalidArgumentError("--count must be >= 1");
    }
  }
  if (auto fmt = parser.GetString("format"); fmt.has_value()) {
    const std::string lower = absl::AsciiStrToLower(*fmt);
    if (lower != "json" && lower != "text") {
      return absl::InvalidArgumentError("--format must be 'json' or 'text'");
    }
  }
  return absl::OkStatus();
}

absl::Status OracleAllocNextCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const auto kind,
                   ParseOracleAllocKind(parser.GetString("kind").value()));
  int count = 1;
  if (parser.GetString("count").has_value()) {
    ASSIGN_OR_RETURN(count, parser.GetInt("count"));
  }
  const bool include_reclaimable = parser.HasFlag("reclaimable");

  core::HackManifest manifest;
  const core::HackManifest* manifest_ptr = nullptr;
  if (auto project_arg = parser.GetString("project"); project_arg.has_value()) {
    RETURN_IF_ERROR(LoadAllocProjectData(*project_arg, &manifest));
    manifest_ptr = &manifest;
  }

  ASSIGN_OR_RETURN(const auto alloc,
                   AllocateNextOracleSlots(rom, kind, count,
                                           include_reclaimable, manifest_ptr));

  if (formatter.IsText()) {
    std::ostringstream os;
    os << absl::StrFormat(
        "kind=%s next=%s (%d) region=%s used=%d/%d free=%d source=%s\n",
        alloc.kind_name, alloc.allocated.front().hex,
        alloc.allocated.front().id, alloc.allocated.front().region, alloc.used,
        alloc.capacity, alloc.free, alloc.source);
    if (alloc.allocated.size() > 1) {
      os << "allocated:";
      for (const auto& entry : alloc.allocated) {
        os << " " << entry.hex;
      }
      os << "\n";
    }
    formatter.AddRawText(os.str());
    return absl::OkStatus();
  }

  formatter.AddField("kind", alloc.kind_name);
  formatter.AddField("next_id", alloc.allocated.front().id);
  formatter.AddField("next_id_hex", alloc.allocated.front().hex);
  formatter.AddField("region", alloc.allocated.front().region);
  formatter.AddField("source", alloc.source);
  formatter.AddField("capacity", alloc.capacity);
  formatter.AddField("used", alloc.used);
  formatter.AddField("free", alloc.free);
  formatter.AddField("requested", alloc.requested);

  nlohmann::ordered_json allocated_json = nlohmann::ordered_json::array();
  for (const auto& entry : alloc.allocated) {
    nlohmann::ordered_json item;
    item["id"] = entry.id;
    item["hex"] = entry.hex;
    item["region"] = entry.region;
    item["reclaimable"] = entry.reclaimable;
    allocated_json.push_back(std::move(item));
  }
  formatter.AddRawJsonField("allocated", allocated_json.dump());
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
