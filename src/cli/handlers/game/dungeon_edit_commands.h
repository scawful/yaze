#ifndef YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_EDIT_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_EDIT_COMMANDS_H_

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace core {
class HackManifest;
}  // namespace core

namespace zelda3 {
class Room;
}  // namespace zelda3

namespace cli {
namespace handlers {

absl::StatusOr<uint32_t> ResolveRoomHeaderPcStrict(const Rom& rom, int room_id);
absl::Status WriteDungeonPotItems(Rom& rom, int room_id, bool pair_liftables,
                                  const std::string& section,
                                  resources::OutputFormatter& formatter);
void WriteDungeonSharedPaletteScope(const Rom& rom, int room_id,
                                    resources::OutputFormatter& formatter);

// Native special-overworld ROMs refuse generic writes. Dungeon edits on them
// are staged into a copy of the ROM image and committed as a whole through
// Rom::CommitNativeDungeonImage, which accepts only the staged ranges.
bool IsNativeDungeonLayout(const Rom& rom);

// Revision-5 images without explicit --allow-lyra-layout-writes /
// --experimental-page-tile16 or matching project opt-in surface as Invalid;
// refuse them instead of treating the ROM as a non-native vanilla writer.
absl::Status RefuseInvalidDungeonLayout(const Rom& rom);

using NativeImageCheck =
    std::function<absl::Status(const std::vector<uint8_t>& image)>;

// Reports the staged ranges and refuses any that a manifest protects or that
// native overworld storage owns. check must confirm the candidate reopens to
// the intended room. With do_write the candidate is committed, saved with a
// backup, and check runs again on the image reloaded from disk.
absl::Status CommitNativeDungeonCandidate(
    Rom* rom, const std::vector<uint8_t>& baseline,
    std::vector<uint8_t> candidate,
    const std::vector<std::pair<uint32_t, uint32_t>>& ranges,
    const core::HackManifest* manifest, bool do_write,
    resources::OutputFormatter& formatter, const NativeImageCheck& check);

// Reopens room_id from image and refuses unless its object lists and doors
// match expected and the runtime door pointer reaches the saved door list.
absl::Status CheckReopenedRoomObjects(const std::vector<uint8_t>& image,
                                      int room_id,
                                      const zelda3::Room& expected);

// Reopens room_id from image and refuses unless its chest-table records
// (receipt and big-chest bit, in order) match expected.
absl::Status CheckReopenedRoomChests(const std::vector<uint8_t>& image,
                                     int room_id, const zelda3::Room& expected);

// Emits one sunken-pit platform as object-plan append edits (no ROM needed):
// a 4x4-block floor plus sized rims, with open sides and rim gaps where the
// platform joins other floor.
class DungeonPitPlatformCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-pit-platform"; }
  std::string GetUsage() const override {
    return "dungeon-pit-platform --x <int> --y <int> --width <int> "
           "--height <int> [--open <north,south,west,east>] "
           "[--gap <side:begin-end>[,...]] [--list <0-2>] "
           "[--floor-id <hex>] [--format <json|text>]";
  }
  Descriptor Describe() const override {
    auto descriptor = resources::CommandHandler::Describe();
    descriptor.summary =
        "Emit a pit platform (floor + rims) as object-plan append edits";
    descriptor.entries = {
        {"x/y", "Floor top-left in Tile8 units", ""},
        {"width/height", "Floor size in Tile8 units, multiples of 4", ""},
        {"open", "Sides with no rim, where the platform meets other floor", ""},
        {"gap",
         "Tile ranges with no rim on a closed side, e.g. south:30-33 "
         "(x for north/south, y for west/east)",
         ""},
        {"list", "Object list (layer) for every object; default 0", ""},
        {"floor-id", "Floor object; default 0x0C4", ""}};
    return descriptor;
  }
  bool RequiresRom() const override { return false; }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Applies the same guarded single-room plan as dungeon-render. Dry-run is
// default; --write uses one normal transaction, required backup and reopen.
class DungeonApplyObjectPlanCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-apply-object-plan"; }
  std::string GetUsage() const override {
    return "dungeon-apply-object-plan --room <int> --object-plan <path> "
           "[--room-state <name> [--room-states <path>] [--state-root <dir>] "
           "| --bin <path>] [--out <path>] [--objects-json <path>] "
           "[--doors-json <path>] [--manifest <path>] "
           "[--catalog-build-receipt <path>] [--project-root <dir>] [--write] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }
  Descriptor Describe() const override {
    auto descriptor = resources::CommandHandler::Describe();
    descriptor.summary =
        "Apply a guarded single-room object plan to a ROM room or a "
        "room-state/standalone .bin stream";
    descriptor.entries = {
        {"catalog-build-receipt",
         "Use the matched build's OOSO catalog for a base-ROM object plan; "
         "requires its --manifest. Use --project-root to resolve catalog "
         "slugs.",
         ""},
        {"object-plan", "Same version 1 JSON and preimages as dungeon-render",
         ""},
        {"room-state",
         "Edit a named room state's object .bin (requires object_stream_sha256 "
         "in plan; refuses composite/sliced ASM labels, build_generated "
         "outputs on --write, and 0-byte bins)",
         ""},
        {"room-states",
         "Room-state manifest JSON or Dungeons/d4_water_control.asm for "
         "--room-state",
         ""},
        {"state-root", "Folder room-state files are relative to", ""},
        {"bin",
         "Edit a standalone room object-stream .bin file (requires "
         "object_stream_sha256 in plan; mutually exclusive with --room-state)",
         ""},
        {"out",
         "Write edited .bin bytes to a separate path instead of updating in "
         "place (only with --bin or --room-state)",
         ""},
        {"objects-json",
         "Expanded object catalog JSON for $F7 slugs in --bin/--room-state "
         "mode",
         ""},
        {"doors-json", "Expanded door catalog JSON for --bin/--room-state mode",
         ""},
        {"manifest", "Optional copy_on_write object stream manifest", ""},
        {"write",
         "Persist once with backup and verified reopen; default is dry-run",
         ""},
        {"allow-lyra-layout-writes",
         "Admit revision-5 Lyra layout writes (preferred for non-page-tile16 "
         "edits); alias of --experimental-page-tile16",
         ""},
        {"experimental-page-tile16",
         "Historical revision-5 admission alias (or project "
         "experimental_page_tile16)",
         ""}};
    return descriptor;
  }
  bool RequiresRomForArgs(
      const resources::ArgumentParser& parser) const override {
    return !parser.GetString("bin").has_value() &&
           !parser.GetString("room-state").has_value() &&
           !parser.HasFlag("bin") && !parser.HasFlag("room-state");
  }
  bool OptionalRom() const override { return true; }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
};

/**
 * @brief Place a sprite in a dungeon room and optionally write to ROM.
 *
 * Dry-run by default (preview only). Use --write to commit + save ROM.
 */
class DungeonPlaceSpriteCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-place-sprite"; }
  std::string GetDescription() const {
    return "Place a sprite in a dungeon room";
  }
  std::string GetUsage() const override {
    return "dungeon-place-sprite --room <hex> --id <hex> --x <int> --y <int> "
           "[--subtype <int>] [--layer <0|1>] [--manifest <path>] "
           "[--write] [--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "id", "x", "y"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Remove a sprite from a dungeon room by index or position.
 *
 * Dry-run by default. Use --write to commit + save ROM.
 */
class DungeonRemoveSpriteCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-remove-sprite"; }
  std::string GetDescription() const {
    return "Remove a sprite from a dungeon room";
  }
  std::string GetUsage() const override {
    return "dungeon-remove-sprite --room <hex> "
           "[--index <int> | --x <int> --y <int>] [--manifest <path>] "
           "[--write] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Update one dungeon sprite's position or subtype in place.
 *
 * Dry-run by default. Use --write to commit + save ROM.
 */
class DungeonMoveSpriteCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-move-sprite"; }
  std::string GetDescription() const {
    return "Update a sprite position and optional subtype without reordering";
  }
  std::string GetUsage() const override {
    return "dungeon-move-sprite --room <hex> --index <int> --x <int> "
           "--y <int> [--subtype <0-31>] [--manifest <path>] [--write] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "index", "x", "y"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Give a room with a null header pointer its first 14-byte header.
 *
 * The header goes into the first erased run inside --alloc-range (or the
 * manifest's editor-managed regions) that overlaps no existing header or
 * header pointer slot. Dry-run by default. Use --write to commit + save ROM.
 */
class DungeonCreateRoomHeaderCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-create-room-header"; }
  std::string GetDescription() const {
    return "Allocate the first room header for a room whose header pointer "
           "is null";
  }
  std::string GetUsage() const override {
    return "dungeon-create-room-header --room <hex> [--from-room <hex>] "
           "(--alloc-range <snes_begin>-<snes_end> | --manifest <path>) "
           "[--write] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Replace a room's object stream with the same room from another ROM.
 *
 * Copies stream objects (all three lists) and doors; torches, pushable blocks,
 * sprites and headers stay as they are. Used to land a room authored on a
 * private copy. Dry-run by default. Use --write to commit + save ROM.
 */
class DungeonImportRoomObjectsCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-import-room-objects"; }
  std::string GetDescription() const {
    return "Copy a room's objects and doors from another ROM";
  }
  std::string GetUsage() const override {
    return "dungeon-import-room-objects --room <hex> --source-rom <path> "
           "[--manifest <path> [--alloc-range <snes_begin>-<snes_end>]] "
           "[--write] [--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "source-rom"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Place a dungeon object (track segment, door, etc.) in a room.
 *
 * Dry-run by default. Use --write to commit + save ROM.
 */
class DungeonPlaceObjectCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-place-object"; }
  std::string GetDescription() const {
    return "Place a dungeon object in a room";
  }
  std::string GetUsage() const override {
    return "dungeon-place-object --room <hex> "
           "(--id <hex> [--size <int>] | --expanded <slug|hex> "
           "[--param <name|int 0..15>] [--flags <hex 0..F>]) "
           "--x <int> --y <int> [--layer <0|1|2>] "
           "[--objects-json <path>] [--project-root <dir>] "
           "[--chest-item <hex>] "
           "[--manifest <path> [--alloc-range <snes_begin>-<snes_end>] "
           "[--start-empty]] "
           "[--write] [--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--layout-intent <reason>] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    // $F7 expanded objects replace --id with --expanded.
    if (parser.GetString("expanded").has_value()) {
      return parser.RequireArgs({"room", "x", "y"});
    }
    return parser.RequireArgs({"room", "id", "x", "y"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Remove one ordinary dungeon object with exact identity guards.
 *
 * Dry-run by default. Use --write to commit + save ROM.
 */
class DungeonRemoveObjectCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-remove-object"; }
  std::string GetDescription() const {
    return "Remove a guarded dungeon object from a room";
  }
  std::string GetUsage() const override {
    return "dungeon-remove-object --room <hex> --index <int> "
           "--expect-id <hex> --expect-x <int> --expect-y <int> "
           "--expect-size <int> --expect-layer <0|1|2> "
           "[--manifest <path> [--alloc-range <snes_begin>-<snes_end>]] "
           "[--write] [--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "index", "expect-id", "expect-x",
                               "expect-y", "expect-size", "expect-layer"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Changes one chest-table receipt for a room. Dry-run is default; --write
// commits the chest table only and reopens the room to confirm the record.
class DungeonSetChestItemCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-set-chest-item"; }
  std::string GetDescription() const {
    return "Set the receipt of one chest-table record in a room";
  }
  std::string GetUsage() const override {
    return "dungeon-set-chest-item --room <hex> --index <int> --item <hex> "
           "[--expect-item <hex>] [--write] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "index", "item"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Drops chest-table records that no stateful chest object can open (records
// past the room's chest-object count). Dry-run is default.
class DungeonPruneChestRowsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-prune-chest-rows"; }
  std::string GetDescription() const {
    return "Remove chest-table records with no matching chest object";
  }
  std::string GetUsage() const override {
    return "dungeon-prune-chest-rows (--room <hex> | --all) [--write] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser&) override {
    return absl::OkStatus();
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Resolve and inspect the shared dungeon palette used by one room.
 *
 * Room headers contain an 8-bit palette-set ID. This command follows the
 * palette-set and pointer tables to the global dungeon palette and reports
 * every room affected by edits to that shared palette.
 */
class DungeonGetPaletteCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-get-palette"; }
  std::string GetDescription() const {
    return "Inspect a room's resolved shared dungeon palette in a US/OOS ROM";
  }
  std::string GetUsage() const override {
    return "dungeon-get-palette --room <hex> [--index <0..89>] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Change one color in a room's resolved shared dungeon palette.
 *
 * Dry-run is the default. The full palette-set ID, resolved palette index, and
 * old color are compare-and-swap guards. A Hack Manifest is always required.
 */
class DungeonSetPaletteColorCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-set-palette-color"; }
  std::string GetDescription() const {
    return "Change one US/OOS shared dungeon palette color with safety guards";
  }
  std::string GetUsage() const override {
    return "dungeon-set-palette-color --room <hex> --index <0..89> "
           "--expect-palette-set <hex> --expect-palette-index <0..19> "
           "--expect-color <hex> --color <hex> --manifest <path> "
           "[--write] [--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "index", "expect-palette-set",
                               "expect-palette-index", "expect-color", "color",
                               "manifest"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Change one existing dungeon door's fixed-width type byte.
 *
 * The target is selected by exact tile coordinates and guarded by a required
 * expected old type. Dry-run is the default; use --write to commit + save ROM.
 */
class DungeonSetDoorTypeCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-set-door-type"; }
  std::string GetDescription() const {
    return "Change an existing dungeon door type";
  }
  std::string GetUsage() const override {
    return "dungeon-set-door-type --room <hex> --x <int> --y <int> "
           "--type <hex> --expect-type <hex> --manifest <path> "
           "[--write] [--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs(
        {"room", "x", "y", "type", "expect-type", "manifest"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Remove one existing dungeon door by exact tile coordinates.
 *
 * Target is guarded by --expect-type (CAS). Rewrites the object stream through
 * the maintained SaveObjects / native candidate path so remaining doors and
 * objects are preserved. Dry-run by default; --write commits.
 */
class DungeonRemoveDoorCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-remove-door"; }
  std::string GetDescription() const {
    return "Remove an existing dungeon door with coordinate/type CAS";
  }
  std::string GetUsage() const override {
    return "dungeon-remove-door --room <hex> --x <int> --y <int> "
           "--expect-type <hex> --manifest <path> "
           "[--write] [--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "x", "y", "expect-type", "manifest"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Add one door to a room (vanilla even type or OOSD expanded 0x80+).
 *
 * One frame per (direction, position), plus a compatible exit or layer marker.
 * Expanded doors must exist in the ROM OOSD table. Dry-run unless --write.
 */
class DungeonPlaceDoorCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-place-door"; }
  std::string GetDescription() const {
    return "Place a door (vanilla or OOSD expanded) in a dungeon room";
  }
  std::string GetUsage() const override {
    return "dungeon-place-door --room <hex> --dir <north|south|west|east> "
           "(--list-positions --type <hex|expanded_slug> "
           "[--access-entrance <hex>|--access-door <index>] "
           "[--oracle-collision] | "
           "--pos <0..11> --type <hex|expanded_slug> --manifest <path>) "
           "[--project-root <dir>] [--doors-json <path>] [--write] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--layout-intent <reason>] [--format <json|text>]";
  }

  Descriptor Describe() const override {
    auto d = resources::CommandHandler::Describe();
    d.summary = GetDescription();
    d.entries.push_back(
        {"--list-positions",
         "Inspect all twelve slots for a room, direction and type. "
         "Reports slot occupancy and fixed-layout preflight. Read only.",
         ""});
    d.entries.push_back({"--access-door",
                         "Measure a same-plane walk from an existing ordinary "
                         "door to each candidate's approach before placement.",
                         "index"});
    d.entries.push_back({"--access-entrance",
                         "Measure the same walk from this room's direct "
                         "entrance, using its graphics and plane.",
                         "hex"});
    d.entries.push_back({"--oracle-collision",
                         "Include the room's Oracle custom collision overrides "
                         "in the approach measurement.",
                         ""});
    return d;
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    const bool entrance = parser.HasFlag("access-entrance") ||
                          parser.HasExplicitValue("access-entrance");
    const bool door =
        parser.HasFlag("access-door") || parser.HasExplicitValue("access-door");
    const bool collision = parser.HasFlag("oracle-collision");
    if (parser.HasExplicitValue("oracle-collision") ||
        parser.HasExplicitValue("list-positions"))
      return absl::InvalidArgumentError(
          "--oracle-collision and --list-positions take no value");
    if (entrance && door)
      return absl::InvalidArgumentError("Choose one approach origin");
    if (collision && !entrance && !door)
      return absl::InvalidArgumentError(
          "--oracle-collision needs an approach origin and takes no value");
    if (!parser.HasFlag("list-positions") && (entrance || door))
      return absl::InvalidArgumentError(
          "--access-door and --access-entrance require --list-positions");
    if (parser.HasFlag("list-positions")) {
      if (parser.HasFlag("write") || parser.HasExplicitValue("write") ||
          parser.HasFlag("pos") || parser.HasExplicitValue("pos"))
        return absl::InvalidArgumentError(
            "--list-positions is a read-only query across all 12 slots");
      return parser.RequireArgs({"room", "dir", "type"});
    }
    return parser.RequireArgs({"room", "dir", "pos", "type", "manifest"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Replace a room's door list from a doors JSON (compiled OOSD-aware).
 *
 * Reads `--room-doors-json` as either a bare array of
 * `{dir,pos,type}` objects or `{"doors":[...]}`. Clears existing doors, places
 * the requested set (vanilla or compiled expanded types), dry-run by default,
 * `--write` commits with readback. Stops agents inventing ASM door sync.
 */
class DungeonWriteCompiledRoomDoorsCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "dungeon-write-compiled-room-doors";
  }
  std::string GetDescription() const {
    return "Replace dungeon room doors from JSON (compiled OOSD-aware)";
  }
  std::string GetUsage() const override {
    return "dungeon-write-compiled-room-doors --room <hex> "
           "--room-doors-json <path> --manifest <path> "
           "[--project-root <dir>] [--doors-json <path>] [--write] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--layout-intent <reason>] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "room-doors-json", "manifest"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief List existing pot-item entries and their exact ROM addresses.
 *
 * --pair-liftables also lists the room's replayed pots, pegs, rocks and
 * blocks and classifies each row against the liftable that would reveal it.
 */
class DungeonListPotItemsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-list-pot-items"; }
  std::string GetDescription() const {
    return "List existing dungeon pot-item entries";
  }
  std::string GetUsage() const override {
    return "dungeon-list-pot-items --room <hex> [--pair-liftables] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Change one existing pot item's value or encoded position.
 *
 * The target is selected by exact stream index and guarded by expected raw
 * position and item values. Dry-run is the default; use --write to commit.
 */
class DungeonSetPotItemCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-set-pot-item"; }
  std::string GetDescription() const {
    return "Change an existing dungeon pot item";
  }
  std::string GetUsage() const override {
    return "dungeon-set-pot-item --room <hex> --index <int> "
           "--expect-position <hex> --expect-item <hex> --item <hex> "
           "[--new-position <hex>] --manifest <path> [--write] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] [--format "
           "<json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "index", "expect-position",
                               "expect-item", "item", "manifest"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Append one pot-item row via copy-on-write stream planning.
 *
 * Empty aliased FFFF streams get a unique allocated stream; the shared
 * terminator is never overwritten. CAS on expected entry count and the
 * current encoded-stream sha256. Dry-run by default.
 */
class DungeonAppendPotItemCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-append-pot-item"; }
  std::string GetDescription() const {
    return "Append one dungeon pot-item row with COW allocation";
  }
  std::string GetUsage() const override {
    return "dungeon-append-pot-item --room <hex> --x <tile> --y <tile> "
           "--item <hex> --expect-count <int> --expect-stream-sha256 <hex> "
           "--manifest <path> [--write] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "x", "y", "item", "expect-count",
                               "expect-stream-sha256", "manifest"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Set individual custom collision tiles in a dungeon room.
 *
 * Supports setting one or more tiles. Dry-run by default.
 * Use --write to commit + save ROM.
 */
class DungeonSetCollisionTileCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-set-collision-tile"; }
  std::string GetDescription() const {
    return "Set custom collision tiles in a dungeon room";
  }
  std::string GetUsage() const override {
    return "dungeon-set-collision-tile --room <hex> "
           "--tiles <x,y,tile>[;<x,y,tile>...] "
           "[--write] [--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "tiles"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Update regular dungeon entrance metadata in vanilla or expanded tables.
 *
 * Uses ResolveEntranceLayout and RoomEntrance::Save so Bank $0F expanded
 * tables ($0F:8000..) and vanilla Bank $02 tables ($02:C813..) are handled
 * consistently. On expanded ROMs, edits to IDs 0x00-0x84 mirror the edited
 * fields to the legacy Bank $02 tables by default (disable with
 * --no-sync-legacy). Dry-run by default; --write commits with backup and
 * disk readback verification.
 */
class DungeonSetEntranceCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-set-entrance"; }
  std::string GetDescription() const {
    return "Update regular dungeon entrance fields (dry-run by default; "
           "--write persists with backup and readback)";
  }
  std::string GetUsage() const override {
    return "dungeon-set-entrance --entrance <hex> [--dungeon-id <hex>] "
           "[--exit <hex>] [--room <hex>] [--blockset <hex>] [--floor <hex>] "
           "[--door <hex>] [--ladder-bg <hex>] [--scrolling <hex>] "
           "[--scroll-quadrant <hex>] [--music <hex>] [--x <hex>] [--y <hex>] "
           "[--camera-x <hex>] [--camera-y <hex>] "
           "[--camera-trigger-x <hex>] [--camera-trigger-y <hex>] "
           "[--camera-boundaries <qn,fn,qs,fs,qw,fw,qe,fe>] "
           "[--faces-down <0|1>] [--expect-dungeon-id <hex>] "
           "[--expect-exit <hex>] [--expect-room <hex>] "
           "[--no-sync-legacy] [--manifest <path>] [--write] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }
  Descriptor Describe() const override {
    auto descriptor = resources::CommandHandler::Describe();
    descriptor.summary = GetDescription();
    descriptor.entries = {
        {"entrance",
         "Regular dungeon entrance ID in hex (0x00-0x84 legacy, "
         "0x00-0xFE/0xFF expanded)",
         ""},
        {"dungeon-id", "Dungeon ID byte (0x00-0xFF; e.g. 0x2A, 0xFF for cave)",
         ""},
        {"exit", "Overworld door tilemap word kEntranceExit (0x0000-0xFFFF)",
         ""},
        {"room", "Destination room ID in hex", ""},
        {"camera-boundaries",
         "Eight comma-separated hex bytes in stored order: "
         "qn,fn,qs,fs,qw,fw,qe,fe",
         ""},
        {"expect-dungeon-id", "Optional CAS guard for current dungeon_id byte",
         ""},
        {"expect-exit", "Optional CAS guard for current kEntranceExit word",
         ""},
        {"expect-room", "Optional CAS guard for current room word", ""},
        {"no-sync-legacy",
         "On expanded Bank $0F ROMs, skip mirroring edited fields to legacy "
         "Bank $02 tables for entrance IDs 0x00-0x84",
         ""},
        {"manifest", "Optional hack_manifest.json for protected-range checks",
         ""},
        {"write",
         "Persist once with backup and verified disk reload; default is "
         "dry-run",
         ""}};
    return descriptor;
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Move an existing lightable torch in the dungeon torch table
 * (kTorchData / SaveAllTorches), preserving lit, draw_layer, and reserved bits.
 */
class DungeonMoveTorchCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-move-torch"; }
  std::string GetDescription() const {
    return "Move a lightable torch in a dungeon room's torch table (dry-run by "
           "default; --write persists with backup and readback)";
  }
  std::string GetUsage() const override {
    return "dungeon-move-torch --room <room_id> --from-x <0..62> "
           "--from-y <0..62> --to-x <0..62> --to-y <0..62> [--layer <0|1>] "
           "[--write] [--format <json|text>]";
  }
  Descriptor Describe() const override {
    auto descriptor = resources::CommandHandler::Describe();
    descriptor.summary = GetDescription();
    descriptor.entries = {
        {"room", "Dungeon room ID in hex (e.g. 0xCC)", ""},
        {"from-x", "Existing torch X tile coordinate (0..62)", ""},
        {"from-y", "Existing torch Y tile coordinate (0..62)", ""},
        {"to-x", "Destination torch X tile coordinate (0..62)", ""},
        {"to-y", "Destination torch Y tile coordinate (0..62)", ""},
        {"layer", "Optional draw layer filter (0 = BG1/upper, 1 = BG2/lower)",
         ""},
        {"write",
         "Persist once with backup and verified disk reload; default is "
         "dry-run",
         ""}};
    return descriptor;
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Add a lightable torch to a room in the dungeon torch table
 * (kTorchData / SaveAllTorches). Appends a table segment when the room has
 * none; other rooms' segments keep their bytes.
 */
class DungeonPlaceTorchCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-place-torch"; }
  std::string GetDescription() const {
    return "Add a lightable torch to a dungeon room's torch table (dry-run by "
           "default; --write persists with backup and readback)";
  }
  std::string GetUsage() const override {
    return "dungeon-place-torch --room <room_id> --x <0..62> --y <0..62> "
           "[--layer <0|1>] [--lit] [--write] [--format <json|text>]";
  }
  Descriptor Describe() const override {
    auto descriptor = resources::CommandHandler::Describe();
    descriptor.summary = GetDescription();
    descriptor.entries = {
        {"room", "Dungeon room ID in hex (e.g. 0xCB)", ""},
        {"x", "Torch X tile coordinate (0..62)", ""},
        {"y", "Torch Y tile coordinate (0..62)", ""},
        {"layer", "Draw layer (0 = BG1/upper, 1 = BG2/lower); default 0", ""},
        {"lit", "Start the torch lit; default is unlit", ""},
        {"write",
         "Persist once with backup and verified disk reload; default is "
         "dry-run",
         ""}};
    return descriptor;
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_EDIT_COMMANDS_H_
