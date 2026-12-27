#ifndef YAZE_SRC_CLI_HANDLERS_GAME_MINECART_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_MINECART_COMMANDS_H_

#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {
namespace handlers {

class DungeonMinecartAuditCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-minecart-audit"; }
  std::string GetDescription() const {
    return "Audit minecart-related objects/sprites/collision in dungeon rooms";
  }
  std::string GetUsage() const override {
    return "dungeon-minecart-audit [--room <room_id> | --rooms <hex,hex,...> | "
           "--all] [--only-issues] [--only-matches] [--include-track-objects] "
           "[--ignore-disconnected-rooms <hex,hex,...>] [--no-style-warnings] "
           "[--track-object-id <hex>] [--minecart-sprite-id <hex>] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Audit viable walk / Roc's Feather / minecart paths and detect cart bypasses,
// unreachable portals, and door-vs-cart mismatches across one or more rooms.
class DungeonPathAuditCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-path-audit"; }
  std::string GetDescription() const {
    return "Audit foot, Roc's Feather, and minecart reachability and detect "
           "cart bypasses, or evaluate an Oracle D4 replay assertion";
  }
  std::string GetUsage() const override {
    return "dungeon-path-audit [--room <hex> | --rooms <hex,hex,...> | "
           "--entrance <hex> | --all | --action-graph <file> --from <portal> "
           "--to <portal> "
           " (--kit <names> --hp <1..160> --magic <0..128> | --entry-profiles "
           "<file> --entry-stop <id> --scenario low|typical|high "
           "[--optional-items <names>]) [--without <names>] [--mail <tier>] "
           "[--magic-upgrade <tier>] | --assert <check> --receipt <file> "
           "--oracle-root <trusted_checkout>] [--feather-span <tiles>] "
           "[--from <portal_or_anchor> --to <portal_or_anchor> "
           "(--kit <names> | --entry-profiles <file> --entry-stop <id>) "
           "[--allow-cart] [--without <names>]] [--only-issues] [--format "
           "<json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Enumerate all track tile positions and types from a room's custom collision
// data. Outputs a tile list with (x, y, value, type, category) for every
// non-zero track tile, plus a bounded ASCII grid for spatial reasoning.
class DungeonMinecartMapCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-minecart-map"; }
  std::string GetDescription() const {
    return "Enumerate track tile positions and types from custom collision "
           "data";
  }
  std::string GetUsage() const override {
    return "dungeon-minecart-map --room <hex> [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Build shared minecart route network model and optionally trace two-wheel
// rides across rooms, roadblocks, switches, and partner docks.
class DungeonMinecartRouteCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-minecart-route"; }
  std::string GetDescription() const {
    return "Inspect and trace passenger minecart routes, switches, and rubble";
  }
  std::string GetUsage() const override {
    return "dungeon-minecart-route [--room <hex> | --rooms <hex,hex,...> | "
           "--all] [--starts-file <asm_path>] [--trace] "
           "[--switch-mask <hex|int>] [--rubble-cleared <room:idx,...>] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Attach or move a return dock ($A3 + $B7..$BA) in one transaction without
// modifying .TrackStartingRooms/.TrackStartingX/.TrackStartingY.
class DungeonMinecartAttachDockCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "dungeon-minecart-attach-dock";
  }
  std::string GetDescription() const {
    return "Attach or move a minecart return dock ($A3 + $B7-$BA stop)";
  }
  std::string GetUsage() const override {
    return "dungeon-minecart-attach-dock --room <hex> --route-id <0..31> "
           "--x <even> --y <even> --stop <north|south|west|east|0xB7..0xBA> "
           "[--move-from <x,y>] [--starts-file <asm_path>] "
           "[--manifest <json>] [--write] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Plan or write a centerline minecart rail stroke preserving existing objects
// and manual collision outside the stroke footprint.
class DungeonMinecartDrawRailCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-minecart-draw-rail"; }
  std::string GetDescription() const {
    return "Draw a centerline stroke or compact consecutive Oracle straight "
           "rails";
  }
  std::string GetUsage() const override {
    return "dungeon-minecart-draw-rail --room <hex> "
           "(--compact-straights | --path \"x0,y0;x1,y1;...\") [--style "
           "<floor|pit>] "
           "[--crossing <ask|junction|separate-floor>] [--cap-endpoints] "
           "[--manifest <json>] [--write] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Update the switch channel on a $AF lever or $B0 switch track with multi-room
// impact summary.
class DungeonMinecartLinkSwitchCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "dungeon-minecart-link-switch";
  }
  std::string GetDescription() const {
    return "Set switch channel on a $AF lever or $B0 switch track sprite";
  }
  std::string GetUsage() const override {
    return "dungeon-minecart-link-switch --room <hex> "
           "(--sprite-index <idx> | --x <even> --y <even>) --channel <0..31> "
           "[--rooms <hex,hex,...>] [--starts-file <asm_path>] "
           "[--manifest <json>] [--write] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_MINECART_COMMANDS_H_
