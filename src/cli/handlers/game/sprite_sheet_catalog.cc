// Placement catalog for Oracle's context-sensitive sprite graphics contracts.
#include "cli/handlers/game/dungeon_sprite_audits.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <tuple>

#include "absl/strings/str_format.h"
#include "cli/service/ai/subprocess_runner.h"
#include "cli/util/hex_util.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/sprite/sprite_directory.h"

namespace yaze::cli::handlers {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

absl::StatusOr<int> AreaFilter(const resources::ArgumentParser& parser,
                               const char* name) {
  const auto raw = parser.GetString(name);
  if (!raw)
    return -1;
  int area;
  if (!util::ParseHexString(*raw, &area) || area < 0)
    return absl::InvalidArgumentError(std::string("Invalid hex --") + name);
  return area;
}

// All rule resolution stays with the existing Oracle build auditor. The
// caller explicitly selects the checkout whose assembly contracts to use.
absl::StatusOr<Json> ReadEvidence(const Rom& rom, const fs::path& root) {
  const auto checker = root / "Scripts/Build/check_sprite_sheet_compat.py";
  if (!fs::is_regular_file(checker))
    return absl::NotFoundError(checker.string());
  SubprocessOptions options;
  ASSIGN_OR_RETURN(options.executable, ResolveCliBinary("python3"));
  options.args = {checker.string(), "--rom", std::string(rom.filename()),
                  "--emit-sheet-catalog"};
  options.timeout = std::chrono::seconds(60);
  ASSIGN_OR_RETURN(auto result, RunSubprocess(options));
  if (result.exit_code || result.output_truncated)
    return absl::FailedPreconditionError("Oracle sheet evidence failed: " +
                                         result.stderr_output);
  Json report = Json::parse(result.stdout_output, nullptr, false);
  if (!report.is_object() ||
      report.value("schema", "") != "oracle.sprite_sheet_evidence.v1")
    return absl::DataLossError(
        "Oracle checker does not provide sprite_sheet_evidence.v1");
  auto bytes =
      std::string_view(reinterpret_cast<const char*>(rom.data()), rom.size());
  if (report.value("rom_sha256", "") !=
      core::ComputeSourceArtifactSha256(bytes))
    return absl::FailedPreconditionError(
        "Oracle checker read different ROM bytes");
  return report;
}

struct Scope {
  int room;
  int map;

  bool Selects(bool dungeon, int area) const {
    if (room >= 0)
      return dungeon && room == area;
    if (map >= 0)
      return !dungeon && map == area;
    return true;
  }
};

// group name, numeric ID and raw subtype distinguish different authored
// entities even when the ASM selects graphics by room or by game phase.
using Identity = std::tuple<std::string, int, int, bool>;

absl::Status EmitCatalog(
    const Json& report, Scope scope, bool strict,
    const std::vector<zelda3::SpriteDirectoryEntry>& directory,
    resources::OutputFormatter& out) {
  const int capacity = report.at("room_capacity"),
            maps = report.at("map_capacity");
  if (scope.room >= capacity || scope.map >= maps)
    return absl::OutOfRangeError("Area outside this ROM's declared capacity");

  Json skipped = Json::array(), contexts = Json::object();
  for (int id : report.at("unreadable_room_headers"))
    if (scope.Selects(true, id))
      skipped.push_back(id);

  std::map<Identity, Json> species;
  using SheetUse = std::tuple<int, int, std::string, int, int>;
  std::map<SheetUse, int> matched_slots;
  int rooms = 0, phases = 0, placements = 0, mismatches = 0, unmapped = 0;
  int scene_findings = 0, stream_errors = 0;
  for (const auto& scene : report.at("scenes")) {
    const std::string domain = scene.at("scope");
    bool dungeon = domain == "dungeon";
    const int area = scene.at("area");
    if (!scope.Selects(dungeon, area))
      continue;
    std::string key = absl::StrFormat("%s/%03X", domain, area);
    if (dungeon) {
      ++rooms;
    } else {
      key += absl::StrFormat("/%d", scene.at("phase").get<int>());
      ++phases;
    }
    auto& context = contexts[key];
    context = scene;
    context.erase("actors");
    if (scene.contains("findings"))
      scene_findings += scene.at("findings").size();
    if (scene.contains("read_error"))
      ++stream_errors;
    for (const auto& actor : scene.at("actors")) {
      int id = actor.at("id"), subtype = actor.at("subtype");
      const auto& family = directory.at(id);
      bool overlord = actor.at("sheet_status") == "overlord";
      auto& row = species[{domain, id, subtype, overlord}];
      if (row.is_null()) {
        row = {{"scope", domain},
               {"sprite_id", id},
               {"subtype", subtype},
               {"overlord", overlord},
               {"name", overlord ? "Overlord" : family.DisplayName()}};
        if (!overlord) {
          for (const auto& v : family.variants)
            if (v.subtype == subtype)
              row["catalog_variants"].push_back({{"name", v.label},
                                                 {"world", v.world_scope},
                                                 {"room", v.room_scope}});
        }
      }
      if (actor.at("sheet_status") == "matches_rule") {
        // An alternative may also match. These counts describe accepted art
        // in its actual slot, without guessing which animation ran in-game.
        for (const auto& choice : actor.at("accepted_slots")) {
          int slot = choice.at("slot");
          int sheet = scene.at("effective_sheets").at(slot);
          const auto& allowed = choice.at("sheets");
          if (std::find(allowed.begin(), allowed.end(), sheet) != allowed.end())
            ++matched_slots[{sheet, slot, domain, id, subtype}];
        }
      }
      auto placed = actor;
      placed.erase("id");
      placed.erase("subtype");
      placed["context"] = key;
      row["placements"].push_back(std::move(placed));
      ++placements;
      mismatches += actor.at("sheet_status") == "mismatch";
      unmapped += actor.at("sheet_status") == "unmapped";
    }
  }
  Json by_sheet = Json::object();
  for (const auto& [usage, count] : matched_slots) {
    const auto& [sheet, slot, domain, id, subtype] = usage;
    by_sheet[absl::StrFormat("0x%02X", sheet)].push_back(
        {{"slot", slot},
         {"scope", domain},
         {"sprite_id", id},
         {"subtype", subtype},
         {"matching_placements", count}});
  }
  Json rows = Json::array();
  for (auto& [identity, row] : species)
    rows.push_back(std::move(row));
  out.AddField("rom_sha256", report.at("rom_sha256").get<std::string>());
  out.AddField("room_capacity", capacity);
  out.AddField("rooms_scanned", rooms);
  out.AddRawJsonField("unreadable_rooms", skipped.dump());
  out.AddField("map_capacity", maps);
  out.AddField("map_phases_scanned", phases);
  out.AddField("placements", placements);
  out.AddField("mismatched_placements", mismatches);
  out.AddField("unmapped_placements", unmapped);
  out.AddField("scene_findings", scene_findings);
  out.AddField("unreadable_streams", stream_errors);
  out.AddRawJsonField("contexts", contexts.dump());
  out.AddRawJsonField("sprites", rows.dump());
  out.AddRawJsonField("matches_by_sheet", by_sheet.dump());
  if (strict && (mismatches || unmapped || scene_findings || stream_errors ||
                 !skipped.empty()))
    return absl::FailedPreconditionError(
        absl::StrFormat("%d mismatches, %d unmapped, %d scene findings, %d "
                        "unreadable streams, %d unreadable rooms",
                        mismatches, unmapped, scene_findings, stream_errors,
                        static_cast<int>(skipped.size())));
  return absl::OkStatus();
}
}  // namespace

resources::CommandHandler::Descriptor
SpriteSheetCatalogCommandHandler::Describe() const {
  Descriptor d;
  d.display_name = GetName();
  d.summary =
      "Catalog authored sprites and exact sheet slots across dungeon rooms and "
      "overworld phases using the Oracle project's build auditor.";
  d.entries = {{"--oracle-root",
                "Trusted local Oracle source checkout supplying the build "
                "checker and sprite catalog.",
                ""},
               {"--room", "One dungeon room (hex).", ""},
               {"--map", "One overworld map (hex), all three phases.", ""},
               {"--strict",
                "Fail for mismatches, unknown rules, incompatible sheets, VRAM "
                "conflicts or incomplete scope.",
                ""}};
  return d;
}

absl::Status SpriteSheetCatalogCommandHandler::ValidateArgs(
    const resources::ArgumentParser& p) {
  if (!p.GetString("oracle-root") || p.GetString("oracle-root")->empty())
    return absl::InvalidArgumentError("--oracle-root is required");
  if (p.GetString("room") && p.GetString("map"))
    return absl::InvalidArgumentError("Select one room or one map");
  return absl::OkStatus();
}

absl::Status SpriteSheetCatalogCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& p,
    resources::OutputFormatter& out) {
  if (!rom || !rom->is_loaded())
    return absl::FailedPreconditionError("ROM required");
  RETURN_IF_ERROR(ValidateArgs(p));
  ASSIGN_OR_RETURN(int room, AreaFilter(p, "room"));
  ASSIGN_OR_RETURN(int map, AreaFilter(p, "map"));
  auto root = fs::path(*p.GetString("oracle-root"));
  auto path = root / zelda3::kProjectSpriteCatalogPath;
  if (!fs::is_regular_file(path))
    return absl::NotFoundError(path.string());
  ASSIGN_OR_RETURN(auto project, zelda3::LoadProjectSpriteCatalog(path));
  try {
    ASSIGN_OR_RETURN(auto report, ReadEvidence(*rom, root));
    return EmitCatalog(report, {room, map}, p.HasFlag("strict"),
                       zelda3::BuildSpriteDirectory(project), out);
  } catch (const Json::exception& error) {
    return absl::DataLossError(error.what());
  } catch (const std::out_of_range& error) {
    return absl::DataLossError(error.what());
  }
}
}  // namespace yaze::cli::handlers
