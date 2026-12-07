#include "cli/handlers/game/overworld_expanded_table_audit_commands.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "cli/util/hex_util.h"
#include "rom/expanded_overworld_old_table_audit.h"
#include "util/macro.h"

namespace yaze::cli::handlers {

namespace {

absl::StatusOr<std::optional<uint16_t>> ParseMapFilter(
    const resources::ArgumentParser& parser) {
  const auto raw = parser.GetString("map");
  if (!raw.has_value() || raw->empty())
    return std::optional<uint16_t>();
  int value = -1;
  if (!util::ParseHexString(*raw, &value) || value < 0 || value > 0xFF) {
    return absl::InvalidArgumentError("--map must be a hex map ID ($00-$FF)");
  }
  return std::optional<uint16_t>(static_cast<uint16_t>(value));
}

std::string HexBytes(const std::vector<uint8_t>& bytes) {
  std::string out;
  for (size_t i = 0; i < bytes.size(); ++i) {
    if (i)
      out += ' ';
    out += absl::StrFormat("%02X", bytes[i]);
  }
  return out;
}

std::string HexPc(size_t pc) {
  return absl::StrFormat("0x%06X", pc);
}

}  // namespace

resources::CommandHandler::Descriptor
OverworldLyraTableAuditCommandHandler::Describe() const {
  Descriptor descriptor;
  descriptor.display_name = "Overworld Lyra Table Audit";
  descriptor.summary =
      "Compare the old ZScream pool tables the game reads for maps < $A0 "
      "with the Lyra directory tables yaze renders. Read-only; nonzero exit "
      "when any row differs.";
  descriptor.todo_reference = "todo#oracle-z3ed-behavior";
  descriptor.entries = {
      {"--map", "Optional map ID in hex (e.g. 0x5A); default all maps", ""},
  };
  return descriptor;
}

absl::Status OverworldLyraTableAuditCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return ParseMapFilter(parser).status();
}

absl::Status OverworldLyraTableAuditCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  ASSIGN_OR_RETURN(const auto map_filter, ParseMapFilter(parser));
  const auto& image = rom->vector();
  ASSIGN_OR_RETURN(
      const auto audit,
      rom::AuditLyraOldTables(image.data(), image.size(), map_filter));

  formatter.AddField("revision", static_cast<int>(audit.revision));
  if (map_filter.has_value()) {
    formatter.AddField("map", absl::StrFormat("0x%02X", *map_filter));
  }
  formatter.AddField("compared_rows", audit.compared_rows);
  formatter.AddField("mismatch_count",
                     static_cast<int>(audit.mismatches.size()));
  formatter.AddField("missing_family_count", audit.missing_families);
  formatter.BeginArray("families");
  for (const auto& result : audit.families) {
    formatter.BeginObject();
    formatter.AddField("name", std::string(result.family->name));
    formatter.AddField("table_id", static_cast<int>(result.family->table_id));
    formatter.AddField("old_pc", HexPc(result.family->old_pc));
    formatter.AddField("present", result.present);
    if (result.present) {
      formatter.AddField("current_pc", HexPc(result.current_pc));
      formatter.AddField("stride", static_cast<int>(result.stride));
    }
    formatter.AddField("compared", result.compared);
    formatter.AddField("mismatches", result.mismatches);
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.BeginArray("mismatches");
  for (const auto& m : audit.mismatches) {
    formatter.BeginObject();
    formatter.AddField("map", absl::StrFormat("0x%02X", m.map_id));
    formatter.AddField("family", std::string(m.family->name));
    formatter.AddField("table_id", static_cast<int>(m.family->table_id));
    formatter.AddField("old_pc", HexPc(m.old_pc));
    formatter.AddField("current_pc", HexPc(m.current_pc));
    formatter.AddField("old", HexBytes(m.old_bytes));
    formatter.AddField("current", HexBytes(m.current_bytes));
    if (m.old_bytes.size() > 1) {
      formatter.BeginArray("differing_slots");
      for (size_t i = 0; i < m.old_bytes.size(); ++i) {
        if (m.old_bytes[i] != m.current_bytes[i])
          formatter.AddArrayItem(absl::StrFormat("%d", i));
      }
      formatter.EndArray();
    }
    formatter.EndObject();
  }
  formatter.EndArray();

  if (!audit.mismatches.empty()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "%d old/current table row%s differ: the game reads the old row for "
        "maps < $A0, yaze shows the current row",
        audit.mismatches.size(), audit.mismatches.size() == 1 ? "" : "s"));
  }
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
