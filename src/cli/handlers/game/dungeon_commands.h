#ifndef YAZE_SRC_CLI_HANDLERS_DUNGEON_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_DUNGEON_COMMANDS_H_

#include <string_view>

#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {
namespace handlers {

// Writes the dedicated seven-record dungeon spawn schema. If object_title is
// non-empty, the report is nested under an object with that name.
absl::Status WriteDungeonSpawnPointReport(Rom* rom, int spawn_id,
                                          resources::OutputFormatter& formatter,
                                          std::string_view object_title);

// Loads the Oracle sprite registry named by --sprite-registry, if given, so
// sprite names use project labels. No flag: returns OK and loads nothing.
absl::Status LoadDungeonSpriteRegistryArg(
    const resources::ArgumentParser& parser);

/**
 * @brief Command handler for listing sprites in a dungeon room
 */
class DungeonListSpritesCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "dungeon-list-sprites"; }
  std::string GetDescription() const {
    return "List all sprites in a dungeon room";
  }
  std::string GetUsage() const {
    return "dungeon-list-sprites --room <room_id> [--sprite-registry <path>] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for describing a dungeon room
 */
class DungeonDescribeRoomCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "dungeon-describe-room"; }
  std::string GetDescription() const {
    return "Get detailed description of a dungeon room";
  }
  std::string GetUsage() const {
    return "dungeon-describe-room --room <room_id> [--sprite-registry <path>] "
           "[--include-objects] [--include-staircase-resolution] "
           "[--include-relationships] [--project-context <project.yaze> | "
           "--project <project.yaze>] "
           "[--manifest <hack_manifest.json> [--project-root <dir>]] "
           "[--object-labels <object_labels.json>] "
           "[--format "
           "<json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for listing chest items in dungeon rooms
 */
class DungeonListChestsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "dungeon-list-chests"; }
  std::string GetDescription() const {
    return "List chest contents for dungeon rooms";
  }
  std::string GetUsage() const {
    return "dungeon-list-chests [--room <room_id>] [--format <json|text>]";
  }

  absl::Status ValidateArgs(
      const resources::ArgumentParser& /*parser*/) override {
    return absl::OkStatus();
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for inspecting a dungeon entrance
 */
class DungeonGetEntranceCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "dungeon-get-entrance"; }
  std::string GetDescription() const {
    return "Get entrance metadata for a dungeon room";
  }
  std::string GetUsage() const {
    return "dungeon-get-entrance --entrance <entrance_id> [--spawn] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"entrance"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for exporting room data
 */
class DungeonExportRoomCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "dungeon-export-room"; }
  std::string GetDescription() const {
    return "Read saved dungeon objects, special tables, doors, sprites, items, "
           "and room properties";
  }
  std::string GetUsage() const {
    return "dungeon-export-room --room <room_id> [--objects-out <new.bin>] "
           "[--include-relationships] [--project-context "
           "<project.yaze> | --project <project.yaze>] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for listing objects in a room
 */
class DungeonListObjectsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "dungeon-list-objects"; }
  std::string GetDescription() const {
    return "List all objects in a dungeon room";
  }
  std::string GetUsage() const {
    return "dungeon-list-objects --room <room_id> "
           "[--manifest <hack_manifest.json> [--project-root <dir>]] "
           "[--object-labels <object_labels.json>] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Read-only: each room object's draw-routine tile rectangle.
 *
 * Uses DimensionService / ObjectGeometry so extents match what ObjectDrawer
 * actually covers (pit masks, pit edges width=size+3, stud trim 034, etc.).
 */
class DungeonObjectExtentsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "dungeon-object-extents"; }
  std::string GetDescription() const {
    return "List dungeon object tile footprints as draw routines cover them";
  }
  std::string GetUsage() const {
    return "dungeon-object-extents --room <room_id> [--rom <path>] "
           "[--manifest <hack_manifest.json> [--project-root <dir>]] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for getting room tiles
 */
class DungeonGetRoomTilesCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "dungeon-get-room-tiles"; }
  std::string GetDescription() const {
    return "Get tile data for a dungeon room";
  }
  std::string GetUsage() const {
    return "dungeon-get-room-tiles --room <room_id> [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for setting room properties
 */
class DungeonSetRoomPropertyCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "dungeon-set-room-property"; }
  std::string GetDescription() const {
    return "Save a dungeon room property by default, or preview it with "
           "--dry-run. Room and value are hexadecimal (0x0C = decimal 12).";
  }
  std::string GetUsage() const {
    return "dungeon-set-room-property --room <room_id> --property <property> "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "--value <value> [--dry-run] [--manifest <path>] [--format "
           "<json|text>]";
  }

  Descriptor Describe() const override {
    auto descriptor = resources::CommandHandler::Describe();
    descriptor.summary = GetDescription();
    return descriptor;
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "property", "value"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for reading raw room header bytes (diagnostic)
 */
class DungeonRoomHeaderCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "dungeon-room-header"; }
  std::string GetDescription() const {
    return "Read raw room header bytes for debugging ROM address issues";
  }
  std::string GetUsage() const {
    return "dungeon-room-header --room <room_id> [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Generate track collision data from rail objects in a room.
 *
 * Reads Object 0x31 (rail) positions, classifies tiles by neighbor
 * connectivity, and optionally writes the collision map to ROM.
 * Dry-run by default (preview only). Use --write to commit.
 */
class DungeonGenerateTrackCollisionCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const { return "dungeon-generate-track-collision"; }
  std::string GetDescription() const {
    return "Generate collision overlay from rail objects for minecart rooms";
  }
  std::string GetUsage() const {
    return "dungeon-generate-track-collision --room <room_id> | "
           "--rooms <hex,hex,...> "
           "[--write] [--preserve-stops] [--visualize] [--promote-switch X,Y] "
           "[--project-context <path.yaze|path.yazeproj>] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    // Accept either --room (single) or --rooms (batch)
    if (parser.GetString("room").has_value() ||
        parser.GetString("rooms").has_value()) {
      return absl::OkStatus();
    }
    return absl::InvalidArgumentError("Either --room or --rooms is required");
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Rewrite one existing minecart rail collision cell.
 *
 * Changes exactly one custom-collision cell (e.g. a corner promoted to a
 * SwitchTrack junction $D0-$D3) and carries every other override over
 * unchanged. Refuses out-of-room, non-rail and stop cells. Dry-run by default;
 * --write commits, reopens the collision and fails unless exactly the
 * requested cell differs.
 */
class DungeonSetTrackCellCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "dungeon-set-track-cell"; }
  std::string GetDescription() const {
    return "Set one minecart rail collision cell (e.g. promote a corner to a "
           "$D0-$D3 switch) without regenerating the room";
  }
  std::string GetUsage() const {
    return "dungeon-set-track-cell --room <hex> --x <0..63> --y <0..63> "
           "--type <switch|0xB0..0xB6|0xBB..0xBE|0xD0..0xD3> "
           "[--dry-run|--write] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "x", "y", "type"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_DUNGEON_COMMANDS_H_
