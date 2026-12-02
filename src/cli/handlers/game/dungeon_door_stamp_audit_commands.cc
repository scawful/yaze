#include "cli/handlers/game/dungeon_door_stamp_audit_commands.h"

#include <filesystem>

#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/door_stamp_audit.h"

ABSL_DECLARE_FLAG(std::string, rom);

namespace yaze::cli::handlers {

resources::CommandHandler::Descriptor
DungeonDoorStampAuditCommandHandler::Describe() const {
  Descriptor descriptor;
  descriptor.display_name = "Dungeon Door Stamp Audit";
  descriptor.summary =
      "Read-only DS-1 audit for DFR1 door frames: N/S vflip & W/E hflip "
      "symmetry, column repeats/shifts, JSON<->ASM sync, vanilla priority-bit "
      "parity (when ROM loaded), and <Kit>Door_PatternLookup coverage.";
  descriptor.entries = {
      {"--kit", "Audit one wall kit by ID (e.g. lw_houses_timber)", ""},
      {"--all",
       "Audit every kit declaring door_frames under Dungeons/Data/kits", ""},
      {"--code-folder",
       "Oracle code folder containing Dungeons/Data/kits (defaults to "
       "project_context code_folder)",
       ""},
      {"--strict", "Return failure exit code when error_count > 0", ""},
      {"--format", "Output format: json (default) or text", ""},
  };
  return descriptor;
}

absl::Status DungeonDoorStampAuditCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const bool has_all = parser.HasFlag("all");
  const auto kit = parser.GetString("kit");
  if (!has_all && !kit.has_value()) {
    return absl::InvalidArgumentError(
        "Missing required args. Use --kit=<name> or --all.");
  }
  if (has_all && kit.has_value()) {
    return absl::InvalidArgumentError(
        "--kit and --all are mutually exclusive.");
  }
  if (kit.has_value() && kit->empty()) {
    return absl::InvalidArgumentError("--kit cannot be empty");
  }
  if (const auto code = parser.GetString("code-folder");
      code.has_value() && code->empty()) {
    return absl::InvalidArgumentError("--code-folder cannot be empty");
  }
  return absl::OkStatus();
}

absl::Status DungeonDoorStampAuditCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(ValidateArgs(parser));

  zelda3::DoorStampAuditOptions options;
  Rom local_rom;
  if (rom != nullptr && rom->is_loaded()) {
    options.rom = rom;
  } else {
    const std::string rom_path =
        parser.GetString("rom").value_or(absl::GetFlag(FLAGS_rom));
    if (!rom_path.empty()) {
      RETURN_IF_ERROR(local_rom.LoadFromFile(rom_path));
      options.rom = &local_rom;
    }
  }
  options.kit = parser.GetString("kit");

  if (const auto code_arg = parser.GetString("code-folder");
      code_arg.has_value()) {
    options.code_folder = std::filesystem::path(*code_arg);
  } else if (project_ != nullptr && !project_->code_folder.empty()) {
    options.code_folder =
        std::filesystem::path(project_->GetAbsolutePath(project_->code_folder));
  } else {
    return absl::InvalidArgumentError(
        "Missing --code-folder (or load a project with --project-context)");
  }

  ASSIGN_OR_RETURN(const auto report, zelda3::AuditDoorStamps(options));

  formatter.BeginObject("Dungeon Door Stamp Audit");
  formatter.AddField("schema_version", 1);
  formatter.AddField("code_folder", report.code_folder);
  formatter.AddField("rom_checked", report.rom_checked);
  formatter.AddField("passed", report.passed);
  formatter.AddField("total_kits", report.total_kits);
  formatter.AddField("total_stamps", report.total_stamps);
  formatter.AddField("total_rooms", report.total_rooms);
  formatter.AddField("total_doors", report.total_doors);
  formatter.AddField("error_count", report.error_count);
  formatter.AddField("warning_count", report.warning_count);
  formatter.AddField("info_count", report.info_count);

  formatter.BeginArray("kits");
  for (const auto& kit : report.kits) {
    formatter.BeginObject();
    formatter.AddField("kit", kit.kit);
    formatter.AddField("door_frames_json", kit.door_frames_json);
    formatter.AddField("door_patterns_asm", kit.door_patterns_asm);
    formatter.AddField("stamps_checked", kit.stamps_checked);
    formatter.AddField("rooms_checked", kit.rooms_checked);
    formatter.AddField("doors_checked", kit.doors_checked);
    formatter.AddField("error_count", kit.error_count);
    formatter.AddField("warning_count", kit.warning_count);
    formatter.AddField("info_count", kit.info_count);
    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.BeginArray("findings");
  for (const auto& kit : report.kits) {
    for (const auto& f : kit.findings) {
      formatter.BeginObject();
      formatter.AddField("severity",
                         zelda3::DoorStampAuditSeverityName(f.severity));
      formatter.AddField("check", f.check);
      formatter.AddField("kit", f.kit);
      formatter.AddField("stamp", f.stamp);
      formatter.AddField("message", f.message);
      if (f.room_id.has_value()) {
        formatter.AddField("room_id", *f.room_id);
        formatter.AddHexField("room_id_hex", *f.room_id, 3);
      }
      if (f.native_offset.has_value()) {
        formatter.AddHexField("native_offset", *f.native_offset, 4);
      }
      if (f.row.has_value())
        formatter.AddField("row", *f.row);
      if (f.col.has_value())
        formatter.AddField("col", *f.col);
      if (f.expected_word.has_value()) {
        formatter.AddHexField("expected_word", *f.expected_word, 4);
      }
      if (f.actual_word.has_value()) {
        formatter.AddHexField("actual_word", *f.actual_word, 4);
      }
      formatter.EndObject();
    }
  }
  formatter.EndArray();
  formatter.AddField("status", report.passed ? "passed" : "failed");
  formatter.EndObject();

  if (parser.HasFlag("strict") && !report.passed) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Door stamp audit failed with %d error(s)", report.error_count));
  }
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
