#include "cli/handlers/tools/dungeon_doctor_commands.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <optional>
#include <queue>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "cli/handlers/tools/diagnostic_types.h"
#include "core/project.h"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/chest_edit.h"
#include "zelda3/dungeon/dimension_service.h"
#include "zelda3/dungeon/door_position.h"
#include "zelda3/dungeon/dungeon_layout_lints.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_validator.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/project_wall_kit_resolver.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_layout.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::cli {

namespace {

// Room header pointer table location
constexpr uint32_t kRoomHeaderPointer = 0x882D;

struct RoomDiagnostic {
  int room_id = 0;
  bool header_valid = false;
  bool objects_valid = false;
  bool sprites_valid = false;
  int object_count = 0;
  int sprite_count = 0;
  int chest_count = 0;
  std::vector<DiagnosticFinding> findings;

  bool IsValid() const {
    return header_valid && objects_valid && sprites_valid;
  }

  std::string FormatJson() const {
    std::string findings_json = "[";
    for (size_t i = 0; i < findings.size(); ++i) {
      if (i > 0)
        findings_json += ",";
      findings_json += findings[i].FormatJson();
    }
    findings_json += "]";

    return absl::StrFormat(
        R"({"room_id":%d,"header_valid":%s,"objects_valid":%s,"sprites_valid":%s,)"
        R"("object_count":%d,"sprite_count":%d,"chest_count":%d,"findings":%s})",
        room_id, header_valid ? "true" : "false",
        objects_valid ? "true" : "false", sprites_valid ? "true" : "false",
        object_count, sprite_count, chest_count, findings_json);
  }
};

// The project's source wall kits, for a ROM that carries no compiled kits.
absl::StatusOr<std::optional<zelda3::ProjectWallKitResolver>> SourceKitsFor(
    const Rom& rom, const project::YazeProject* project) {
  std::optional<zelda3::ProjectWallKitResolver> kits;
  if (project && !project->code_folder.empty()) {
    ASSIGN_OR_RETURN(auto compiled, zelda3::LoadWallKitMetadata(rom));
    if (!compiled) {
      ASSIGN_OR_RETURN(kits,
                       zelda3::ProjectWallKitResolver::LoadFromCodeFolder(
                           project->GetAbsolutePath(project->code_folder)));
    }
  }
  return kits;
}

// An earlier ROM the rooms are compared with, and which rooms it could serve.
struct PreviousVersion {
  Rom rom;
  std::optional<zelda3::ProjectWallKitResolver> kits;
  int room_count = 0;
  int rooms_compared = 0;
  std::vector<int> rooms_not_compared;
  std::vector<std::string> errors;
};

void AddConstructionFindings(
    const std::vector<zelda3::RoomConstructionFinding>& reviews, int room_id,
    std::vector<DiagnosticFinding>& findings) {
  for (const auto& review : reviews) {
    DiagnosticFinding finding;
    finding.id = review.id;
    finding.severity = DiagnosticSeverity::kWarning;
    finding.message = review.message;
    finding.location =
        absl::StrFormat("Room $%03X (%d,%d)", room_id, review.x, review.y);
    finding.fixable = false;
    finding.jump_target = JumpTarget{"dungeon", room_id, review.x, review.y};
    findings.push_back(std::move(finding));
  }
}

void CompareWithPreviousVersion(
    Rom& rom, const zelda3::Room& room, int room_id,
    const std::optional<zelda3::ProjectWallKitResolver>& project_kits,
    PreviousVersion& previous, std::vector<DiagnosticFinding>& findings) {
  // Nothing in an empty room can cover a wall.
  if (room.GetTileObjects().empty()) {
    ++previous.rooms_compared;
    return;
  }
  if (room_id < previous.room_count) {
    zelda3::Room earlier =
        zelda3::LoadRoomHeaderFromRom(&previous.rom, room_id);
    earlier.LoadObjects();
    // An empty earlier room has no walls, so everything would look new.
    if (earlier.object_load_status().ok() &&
        !earlier.GetTileObjects().empty()) {
      const auto reviews = zelda3::ReviewNewWallCovers(
          rom, room, project_kits ? &*project_kits : nullptr, previous.rom,
          earlier, previous.kits ? &*previous.kits : nullptr);
      if (reviews.ok()) {
        ++previous.rooms_compared;
        AddConstructionFindings(*reviews, room_id, findings);
        return;
      }
      previous.errors.push_back(
          absl::StrFormat("0x%02X: %s", room_id, reviews.status().message()));
    }
  }
  previous.rooms_not_compared.push_back(room_id);
}

RoomDiagnostic DiagnoseRoom(
    Rom* rom, int room_id,
    const std::optional<zelda3::ProjectWallKitResolver>& project_kits,
    PreviousVersion* previous) {
  RoomDiagnostic diag;
  diag.room_id = room_id;

  // Try to load room header
  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);

  // Check if header loaded correctly
  diag.header_valid =
      true;  // LoadRoomHeaderFromRom doesn't fail, it just returns empty

  // Load objects
  room.LoadObjects();
  if (!room.object_load_status().ok()) {
    DiagnosticFinding finding;
    finding.id = "object_load_failed";
    finding.severity = DiagnosticSeverity::kError;
    finding.message = std::string(room.object_load_status().message());
    finding.location = absl::StrFormat("Room 0x%02X", room_id);
    finding.fixable = false;
    diag.findings.push_back(std::move(finding));
    if (previous != nullptr)
      previous->rooms_not_compared.push_back(room_id);
    return diag;
  }
  diag.object_count = static_cast<int>(room.GetTileObjects().size());

  // Load sprites
  room.LoadSprites();
  diag.sprite_count = static_cast<int>(room.GetSprites().size());

  // Use DungeonValidator for detailed checks
  zelda3::DungeonValidator validator;
  auto result = validator.ValidateRoom(room);

  diag.objects_valid = result.is_valid;
  diag.sprites_valid = result.is_valid;

  AddConstructionFindings(
      zelda3::ReviewRoomConstruction(*rom, room,
                                     project_kits ? &*project_kits : nullptr),
      room_id, diag.findings);
  if (previous != nullptr)
    CompareWithPreviousVersion(*rom, room, room_id, project_kits, *previous,
                               diag.findings);

  // Convert validation warnings to findings
  for (const auto& warning : result.warnings) {
    DiagnosticFinding finding;
    finding.id = "room_warning";
    finding.severity = DiagnosticSeverity::kWarning;
    finding.message = warning;
    finding.location = absl::StrFormat("Room 0x%02X", room_id);
    finding.fixable = false;
    diag.findings.push_back(finding);
  }

  // Convert validation errors to findings
  for (const auto& error : result.errors) {
    DiagnosticFinding finding;
    finding.id = "room_error";
    finding.severity = DiagnosticSeverity::kError;
    finding.message = error;
    finding.location = absl::StrFormat("Room 0x%02X", room_id);
    finding.fixable = false;
    diag.findings.push_back(finding);
    diag.objects_valid = false;
  }

  // Count chests
  for (const auto& obj : room.GetTileObjects()) {
    if (zelda3::UsesRoomObjectStream(obj) &&
        zelda3::IsStatefulChestObjectId(obj.id_)) {
      diag.chest_count++;
    }
  }

  // Compare stateful chest objects with chest-table records. The Nth chest
  // object opens the room's Nth record, so extra records are unreachable and
  // a chest object past the last record has no contents.
  room.LoadChests();
  const auto& objects = room.GetTileObjects();
  int chest_objects = 0;
  for (size_t i = 0; i < objects.size(); ++i) {
    if (zelda3::ChestIndexForObject(objects, i).has_value()) {
      ++chest_objects;
    }
  }
  const int chest_records = static_cast<int>(room.GetChests().size());
  if (chest_records > chest_objects) {
    DiagnosticFinding finding;
    finding.id = "chest_orphan_rows";
    finding.severity = DiagnosticSeverity::kWarning;
    finding.message = absl::StrFormat(
        "%d chest-table record(s) with no chest object (%d records, %d "
        "chest objects)",
        chest_records - chest_objects, chest_records, chest_objects);
    finding.location = absl::StrFormat("Room 0x%02X", room_id);
    finding.suggested_action = absl::StrFormat(
        "z3ed dungeon-prune-chest-rows --room=0x%02X --write", room_id);
    finding.fixable = true;
    finding.finding_key =
        absl::StrFormat("dungeon_doctor.chest_orphan_rows.%03X", room_id);
    diag.findings.push_back(finding);
  } else if (chest_objects > chest_records) {
    DiagnosticFinding finding;
    finding.id = "chest_object_without_row";
    finding.severity = DiagnosticSeverity::kWarning;
    finding.message = absl::StrFormat(
        "%d chest object(s) with no chest-table record (%d chest objects, %d "
        "records)",
        chest_objects - chest_records, chest_objects, chest_records);
    finding.location = absl::StrFormat("Room 0x%02X", room_id);
    finding.suggested_action =
        "Remove the chest object, or re-place it with "
        "z3ed dungeon-place-object --chest-item";
    finding.finding_key = absl::StrFormat(
        "dungeon_doctor.chest_object_without_row.%03X", room_id);
    diag.findings.push_back(finding);
  }

  for (const auto& lint :
       zelda3::RunDungeonRoomLayoutLints(rom, room, room_id)) {
    DiagnosticFinding finding;
    finding.id = lint.id;
    finding.severity = lint.is_error ? DiagnosticSeverity::kError
                                     : DiagnosticSeverity::kWarning;
    finding.message = lint.message;
    finding.location = lint.location;
    finding.suggested_action = lint.suggested_action;
    finding.fixable = false;
    finding.finding_key = lint.finding_key;
    if (lint.has_tile_target) {
      finding.jump_target =
          JumpTarget{"dungeon", lint.room_id, lint.tile_x, lint.tile_y};
    }
    diag.findings.push_back(std::move(finding));
  }

  return diag;
}

void OutputTextBanner(bool is_json) {
  if (is_json)
    return;
  std::cout << "\n";
  std::cout
      << "╔═══════════════════════════════════════════════════════════════╗\n";
  std::cout
      << "║                    DUNGEON DOCTOR                             ║\n";
  std::cout
      << "║         Room Data Integrity Tool                              ║\n";
  std::cout
      << "╚═══════════════════════════════════════════════════════════════╝\n";
}

void OutputTextSummary(int total_rooms, int valid_rooms, int warning_rooms,
                       int error_rooms, int total_objects, int total_sprites) {
  std::cout << "\n";
  std::cout
      << "╔═══════════════════════════════════════════════════════════════╗\n";
  std::cout
      << "║                    DIAGNOSTIC SUMMARY                         ║\n";
  std::cout
      << "╠═══════════════════════════════════════════════════════════════╣\n";
  std::cout << absl::StrFormat("║  Rooms Analyzed: %-44d ║\n", total_rooms);
  std::cout << absl::StrFormat("║  Valid Rooms: %-47d ║\n", valid_rooms);
  std::cout << absl::StrFormat("║  Rooms with Warnings: %-39d ║\n",
                               warning_rooms);
  std::cout << absl::StrFormat("║  Rooms with Errors: %-41d ║\n", error_rooms);
  std::cout
      << "╠═══════════════════════════════════════════════════════════════╣\n";
  std::cout << absl::StrFormat("║  Total Objects: %-45d ║\n", total_objects);
  std::cout << absl::StrFormat("║  Total Sprites: %-45d ║\n", total_sprites);
  std::cout
      << "╚═══════════════════════════════════════════════════════════════╝\n";
}

void CheckUnusedRooms(const std::vector<RoomDiagnostic>& diagnostics,
                      std::vector<DiagnosticFinding>& findings) {
  for (const auto& diag : diagnostics) {
    if (diag.object_count == 0 && diag.sprite_count == 0) {
      DiagnosticFinding finding;
      finding.id = "unused_room";
      finding.severity = DiagnosticSeverity::kInfo;
      finding.message = "Room appears to be empty (0 objects, 0 sprites)";
      finding.location = absl::StrFormat("Room 0x%02X", diag.room_id);
      finding.suggested_action = "Verify if this room is intended to be empty.";
      finding.fixable = false;
      findings.push_back(finding);
    }
  }
}

}  // namespace

absl::Status DungeonDoctorCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  // Use the same source-kit fallback as dungeon-render for an authoring ROM.
  // Compiled metadata takes precedence. Resolve the project index once per scan.
  ASSIGN_OR_RETURN(const auto project_kits, SourceKitsFor(*rom, project_));
  std::optional<PreviousVersion> previous;
  if (const auto path = parser.GetString("baseline")) {
    previous.emplace();
    RETURN_IF_ERROR(
        previous->rom.LoadFromFile(*path, {.load_resource_labels = false}));
    if (previous->rom.vector() == rom->vector()) {
      return absl::InvalidArgumentError(
          "--baseline has the same bytes as --rom, so it cannot show a "
          "change. Pass an earlier version.");
    }
    if (rom::EnvRequestsExperimentalPageTile16())
      previous->rom.EnableExperimentalPageTile16();
    ASSIGN_OR_RETURN(previous->kits, SourceKitsFor(previous->rom, project_));
    previous->room_count = zelda3::ResolveRoomCount(previous->rom);
  }
  PreviousVersion* const previous_version = previous ? &*previous : nullptr;
  bool verbose = parser.HasFlag("verbose");
  bool all_rooms = parser.HasFlag("all");
  bool deep_scan = parser.HasFlag("deep");
  auto room_id_arg = parser.GetInt("room");
  bool is_json = formatter.IsJson();

  if (deep_scan)
    all_rooms = true;

  const auto layout = zelda3::ResolveDungeonRoomLayout(rom->vector());
  if (!layout.ok()) {
    return layout.status();
  }
  const int room_count = layout->room_count;

  OutputTextBanner(is_json);

  std::vector<RoomDiagnostic> diagnostics;
  int total_objects = 0;
  int total_sprites = 0;
  int valid_rooms = 0;
  int warning_rooms = 0;
  int error_rooms = 0;
  bool is_default_sample_scope = false;

  if (room_id_arg.ok()) {
    // Single room mode
    int room_id = room_id_arg.value();
    if (room_id < 0 || room_id >= room_count) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Room ID must be between 0 and %d", room_count - 1));
    }

    auto diag = DiagnoseRoom(rom, room_id, project_kits, previous_version);
    diagnostics.push_back(diag);
    total_objects = diag.object_count;
    total_sprites = diag.sprite_count;

    if (diag.IsValid() && diag.findings.empty()) {
      valid_rooms = 1;
    } else {
      bool has_errors = false;
      bool has_warnings = false;
      for (const auto& finding : diag.findings) {
        if (finding.severity == DiagnosticSeverity::kError ||
            finding.severity == DiagnosticSeverity::kCritical) {
          has_errors = true;
        } else if (finding.severity == DiagnosticSeverity::kWarning) {
          has_warnings = true;
        }
      }
      if (has_errors)
        error_rooms = 1;
      else if (has_warnings)
        warning_rooms = 1;
      else
        valid_rooms = 1;
    }

  } else if (all_rooms) {
    // All rooms mode
    if (!is_json) {
      std::cout << "\nAnalyzing all " << room_count << " rooms...\n";
    }

    for (int room_id = 0; room_id < room_count; ++room_id) {
      auto diag = DiagnoseRoom(rom, room_id, project_kits, previous_version);
      diagnostics.push_back(diag);
      total_objects += diag.object_count;
      total_sprites += diag.sprite_count;

      bool has_errors = false;
      bool has_warnings = false;
      for (const auto& finding : diag.findings) {
        if (finding.severity == DiagnosticSeverity::kError ||
            finding.severity == DiagnosticSeverity::kCritical) {
          has_errors = true;
        } else if (finding.severity == DiagnosticSeverity::kWarning) {
          has_warnings = true;
        }
      }

      if (has_errors) {
        error_rooms++;
      } else if (has_warnings) {
        warning_rooms++;
      } else {
        valid_rooms++;
      }
    }
  } else {
    is_default_sample_scope = true;
    // Default: sample key rooms
    std::vector<int> sample_rooms = {0,   1,   2,  3,
                                     4,   5,   6,  7,   // Eastern Palace
                                     32,  33,  34, 35,  // Desert Palace
                                     64,  65,  66, 67,  // Tower of Hera
                                     128, 129, 130};    // Dark rooms

    // Loud on stderr (JSON stdout stays parseable) so a default run is never
    // mistaken for whole-ROM coverage of custom dungeons.
    std::cerr << "WARNING: dungeon-doctor was run without --all or --room; "
              << "only the " << sample_rooms.size()
              << " default sample rooms (0x00..07, 0x20..23, 0x40..43, "
                 "0x80..82) are checked. A '0 errors' result says nothing "
                 "about any other room (custom dungeons included). Use --all "
                 "or --room <hex>.\n";

    if (!is_json) {
      std::cout << "\n[SCOPE WARNING] Checked " << sample_rooms.size()
                << " default sample rooms only; pass --all or --room=<hex> to "
                   "validate edited dungeon rooms\n";
      std::cout << "\nAnalyzing " << sample_rooms.size()
                << " sample rooms...\n";
      std::cout << "(Use --all to analyze all " << room_count << " rooms)\n";
    }

    for (int room_id : sample_rooms) {
      if (room_id >= room_count)
        continue;
      auto diag = DiagnoseRoom(rom, room_id, project_kits, previous_version);
      diagnostics.push_back(diag);
      total_objects += diag.object_count;
      total_sprites += diag.sprite_count;

      bool has_errors = false;
      bool has_warnings = false;
      for (const auto& finding : diag.findings) {
        if (finding.severity == DiagnosticSeverity::kError ||
            finding.severity == DiagnosticSeverity::kCritical) {
          has_errors = true;
        } else if (finding.severity == DiagnosticSeverity::kWarning) {
          has_warnings = true;
        }
      }

      if (has_errors) {
        error_rooms++;
      } else if (has_warnings) {
        warning_rooms++;
      } else {
        valid_rooms++;
      }
    }
  }

  // Deep scan analysis
  std::vector<DiagnosticFinding> deep_findings;
  if (deep_scan) {
    CheckUnusedRooms(diagnostics, deep_findings);
  }

  // Output results
  // OOSR v2 ROMs resolve 336 rooms ($0000..$014F); rooms $0140..$014F come
  // from split tables, which LoadRoomHeaderFromRom/LoadObjects/LoadSprites
  // read through the same layout.
  formatter.AddField(
      "scope", room_id_arg.ok() ? "single_room"
                                : (all_rooms ? "all_rooms" : "default_sample"));
  if (is_default_sample_scope) {
    formatter.AddField(
        "scope_warning",
        absl::StrFormat("Checked %zu default sample rooms only; pass --all or "
                        "--room=<hex> to validate edited dungeon rooms",
                        diagnostics.size()));
  }
  formatter.AddField("room_layout_version", static_cast<int>(layout->version));
  formatter.AddField("room_capacity", room_count);
  formatter.AddField("total_rooms", static_cast<int>(diagnostics.size()));
  formatter.AddField("valid_rooms", valid_rooms);
  formatter.AddField("warning_rooms", warning_rooms);
  formatter.AddField("error_rooms", error_rooms);
  formatter.AddField("total_objects", total_objects);
  formatter.AddField("total_sprites", total_sprites);

  // A clean result must not be read as covering a comparison that did not run.
  formatter.AddField("previous_version_check", previous ? "run" : "not_run");
  const size_t not_compared =
      previous ? previous->rooms_not_compared.size() : diagnostics.size();
  if (not_compared == diagnostics.size()) {
    formatter.AddField("previous_version_note",
                       zelda3::kPreviousVersionNotComparedNote);
  } else if (not_compared > 0) {
    formatter.AddField(
        "previous_version_note",
        absl::StrFormat("%d room(s) could not be compared with the earlier "
                        "version. New ceilings or floors over walls were not "
                        "checked there.",
                        not_compared));
  }
  if (previous) {
    formatter.AddField("previous_version_rooms_compared",
                       previous->rooms_compared);
    formatter.BeginArray("previous_version_rooms_not_compared");
    for (int room_id : previous->rooms_not_compared)
      formatter.AddArrayItem(absl::StrFormat("0x%02X", room_id));
    formatter.EndArray();
    formatter.BeginArray("previous_version_errors");
    for (const auto& error : previous->errors)
      formatter.AddArrayItem(error);
    formatter.EndArray();
  }

  formatter.BeginArray("rooms");
  for (const auto& diag : diagnostics) {
    if (is_json) {
      formatter.AddArrayItem(diag.FormatJson());
    } else if (verbose || !diag.findings.empty()) {
      // In text mode, show rooms with issues or in verbose mode
      std::string status =
          diag.IsValid() && diag.findings.empty() ? "OK" : "ISSUES";
      formatter.AddArrayItem(absl::StrFormat(
          "Room 0x%02X: %s (objects=%d, sprites=%d, chests=%d)", diag.room_id,
          status, diag.object_count, diag.sprite_count, diag.chest_count));
    }
  }
  formatter.EndArray();

  // Collect all findings
  std::vector<DiagnosticFinding> all_findings;
  for (const auto& diag : diagnostics) {
    for (const auto& finding : diag.findings) {
      all_findings.push_back(finding);
    }
  }
  // Add deep scan findings
  for (const auto& finding : deep_findings) {
    all_findings.push_back(finding);
  }

  // Lets a caller tell a z3ed without the wall lint apart from a room with
  // no wall findings.
  formatter.BeginArray("wall_lint_rules");
  for (const char* rule : zelda3::kDungeonLayoutLintRuleIds) {
    formatter.AddArrayItem(rule);
  }
  formatter.EndArray();

  formatter.BeginArray("findings");
  for (const auto& finding : all_findings) {
    formatter.AddArrayItem(finding.FormatJson());
  }
  formatter.EndArray();

  // Text summary
  if (!is_json) {
    OutputTextSummary(static_cast<int>(diagnostics.size()), valid_rooms,
                      warning_rooms, error_rooms, total_objects, total_sprites);

    if (!all_findings.empty()) {
      std::cout << "\n=== Issues Found ===\n";
      for (const auto& finding : all_findings) {
        std::cout << "  " << finding.FormatText() << "\n";
      }
    }
  }

  return absl::OkStatus();
}

}  // namespace yaze::cli
