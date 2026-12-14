#ifndef YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_EXPANDED_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_EXPANDED_COMMANDS_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"
#include "core/compiled_build_receipt.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/dungeon/room_object_labels.h"

namespace yaze {
class Rom;
namespace core {
class HackManifest;
}
namespace project {
struct YazeProject;
}
namespace cli {
namespace handlers {

// A catalog decoded from the ROM's OOSO/OOSD tables, optionally overlaid with
// the manifest's declared catalog JSON (names, slugs, param labels, tags).
struct ExpandedCliCatalog {
  zelda3::ExpandedEntityCatalog catalog;
  std::string manifest_path;
  std::string project_root;
  // "none" (ROM only), "applied", or "unavailable: <reason>".
  std::string overlay_status = "none";
};

// Loads the catalog for a z3ed command. Reads `--manifest <hack_manifest.json>`
// (project root inferred from the manifest location unless `--project-root` is
// given) and the direct overlays `--objects-json` / `--doors-json`. Without a
// manifest the ROM is probed at the default OOSO/OOSD addresses and a missing
// table is not an error. A manifest that declares a table the ROM does not
// carry, or a catalog whose SHA-256 differs, is an error.
absl::StatusOr<ExpandedCliCatalog> LoadExpandedCliCatalog(
    const Rom& rom, const resources::ArgumentParser& parser);

// Same, for callers that already parsed the manifest at `manifest_path`.
absl::StatusOr<ExpandedCliCatalog> LoadExpandedCliCatalog(
    const Rom& rom, const resources::ArgumentParser& parser,
    const core::HackManifest* manifest, const std::string& manifest_path);

// Best-effort catalog for read-only commands: never fails the command.
std::optional<ExpandedCliCatalog> TryLoadExpandedCliCatalog(
    const Rom& rom, const resources::ArgumentParser& parser);

// Read-only expanded-object decode context for dungeon room readers. Combines
// any loaded catalog (ROM OOSO/OOSD, --manifest, --objects-json, or project
// code_folder overlay) with build-recipe / code-folder symbol detection so
// editable base ROMs without an OOSO header still decode five-byte $F7 records
// when the project builds OOSO.
struct ExpandedRoomReadContext {
  std::optional<ExpandedCliCatalog> cli_catalog;
  bool expanded_object_records = false;

  const zelda3::ExpandedEntityCatalog* catalog() const {
    return cli_catalog.has_value() ? &cli_catalog->catalog : nullptr;
  }
};

zelda3::ExpandedObjectBuildSources BuildExpandedObjectBuildSources(
    const project::YazeProject* project, const core::HackManifest* manifest);

ExpandedRoomReadContext ResolveExpandedRoomReadContext(
    const Rom& rom, const resources::ArgumentParser& parser,
    const project::YazeProject* project);

struct RoomObjectLabelsLoad {
  std::optional<zelda3::RoomObjectLabelTable> table;
  // Set when a discovered table could not be read. Names then fall back to
  // the vanilla catalog; the command still succeeds.
  std::string warning;

  const zelda3::RoomObjectLabelTable* get() const {
    return table.has_value() ? &*table : nullptr;
  }
};

// The project's names for repurposed vanilla object ids. `--object-labels
// <path>` must load (an error otherwise). Without it the first existing
// object_labels.json is used: next to the manifest's expanded object catalog,
// under the project's code folder, or Data/dungeons/ beside the manifest or
// its two parents (for --manifest and the project's manifest). A discovered
// file that does not parse is reported in `warning` (and on stderr) and
// ignored.
absl::StatusOr<RoomObjectLabelsLoad> LoadRoomObjectLabels(
    const resources::ArgumentParser& parser,
    const project::YazeProject* project);

struct ObjectPlanCatalog {
  std::optional<ExpandedCliCatalog> expanded;
  std::optional<core::CompiledBuildIdentity> companion;
};

absl::StatusOr<ObjectPlanCatalog> LoadObjectPlanCatalog(
    const Rom& rom, const resources::ArgumentParser& parser,
    const core::HackManifest* manifest);

// `slug_or_hex` is a catalog slug or a hex id (0x001). Refuses ids that are
// not compiled into the ROM table when `require_compiled_in_rom` is true.
absl::StatusOr<uint16_t> ResolveExpandedObjectId(
    const zelda3::ExpandedEntityCatalog& catalog, std::string_view slug_or_hex,
    bool require_compiled_in_rom = true);

// `name_or_int` is a declared enum name or an integer 0..15.
absl::StatusOr<uint8_t> ResolveExpandedParam(
    const zelda3::ExpandedObjectDef& def, std::string_view name_or_int);

// `slug_or_hex` is a catalog slug or hex id in 0x80..0xFE. Refuses doors that
// are not compiled into the OOSD table.
absl::StatusOr<uint8_t> ResolveExpandedDoorType(
    const zelda3::ExpandedEntityCatalog& catalog, std::string_view slug_or_hex);

const char* ExpandedDrawKindName(zelda3::ExpandedObjectDrawKind kind);
const char* ExpandedCollisionKindName(zelda3::ExpandedObjectCollisionKind kind);

// Adds is_expanded (always) plus, for $F7 objects, expanded_id,
// expanded_slug, expanded_flags, param and param_name to the open object.
void AddExpandedObjectFields(resources::OutputFormatter& formatter,
                             const zelda3::RoomObject& object,
                             const zelda3::ExpandedEntityCatalog* catalog);

class DungeonListExpandedObjectsCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "dungeon-list-expanded-objects";
  }
  std::string GetDescription() const {
    return "List compiled OOSO expanded dungeon objects ($F7)";
  }
  std::string GetUsage() const override {
    return "dungeon-list-expanded-objects [--category <name>] [--tag <name>] "
           "[--manifest <hack_manifest.json> [--project-root <dir>]] "
           "[--objects-json <path>] [--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser&) override {
    return absl::OkStatus();
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class DungeonListExpandedDoorsCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-list-expanded-doors"; }
  std::string GetDescription() const {
    return "List compiled OOSD expanded dungeon doors (types 0x80..0xFE)";
  }
  std::string GetUsage() const override {
    return "dungeon-list-expanded-doors [--manifest <hack_manifest.json> "
           "[--project-root <dir>]] [--doors-json <path>] "
           "[--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser&) override {
    return absl::OkStatus();
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_EXPANDED_COMMANDS_H_
