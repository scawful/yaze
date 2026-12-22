#ifndef YAZE_SRC_CLI_HANDLERS_OVERWORLD_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_OVERWORLD_COMMANDS_H_

#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {
namespace handlers {

class OverworldGetTileCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-get-tile"; }
  std::string GetDescription() const {
    return "Read the tile16 id at an overworld area position. --map is a hex "
           "screen id; x/y are decimal (or 0x-hex) tile16 coordinates "
           "relative to the top-left of the screen's parent area: 0-31 for a "
           "small area, 0-63 on each doubled axis of a large/wide/tall area";
  }
  std::string GetUsage() const {
    return "overworld-get-tile --map <hex> --x <area_tile_x> --y <area_tile_y> "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] [--format "
           "<json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"map", "x", "y"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class OverworldInspectSpecialEntrancesCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-inspect-special-entrances"; }
  std::string GetDescription() const {
    return "Inspect verified four-row special-area tile triggers in the loaded "
           "ROM";
  }
  std::string GetUsage() const {
    return "overworld-inspect-special-entrances --map <hex> [--format "
           "<json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"map"});
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Batch form of overworld-set-tile: every change is guarded and resolved
// first, then all edits share one save, one backup and one reload check.
class OverworldSetTilesCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-set-tiles"; }
  std::string GetDescription() const {
    return "Write many tile16 ids, rectangular fills, and multi-tile stamps in "
           "one verified atomic save (dry-run by default). --changes is a JSON "
           "array of {map, x, y, before?, after} or an object with optional "
           "default_map, fills[], changes[], stamps[], and "
           "reject_stamp_overlap. Blocks new sprite collision errors. "
           "--allow-placement-at=0x22,3,17 exempts one parent-map position "
           "across phases. Supports --check-placements / "
           "--fail-on-placement-error and --output <new-rom>";
  }
  std::string GetUsage() const {
    return "overworld-set-tiles --changes <file.json|inline-json> "
           "[--map <hex>] [--output <new-rom>] [--allow-override] "
           "[--reject-stamp-overlap] [--check-placements] "
           "[--allow-placement-at=0xHH,x,y] "
           "[--fail-on-placement-error] [--summary-only] [--write] "
           "[--allow-project-rom] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] [--format "
           "<json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"changes"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
};

class OverworldSetTileCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-set-tile"; }
  std::string GetDescription() const {
    return "Write one tile16 id at an overworld area position (dry-run by "
           "default). Blocks new sprite collision errors. An intentional "
           "exception applies to one parent-map position across phases. "
           "Coordinates match overworld-get-tile. --write rebuilds "
           "tile32/map data, verifies a fresh reload, saves with a required "
           "backup, and refuses ROMs inside an Oracle checkout unless "
           "--allow-project-rom";
  }
  std::string GetUsage() const {
    return "overworld-set-tile --map <hex> --x <area_tile_x> --y <area_tile_y> "
           "--tile <hex> [--write] [--allow-project-rom] "
           "[--check-placements] [--fail-on-placement-error] "
           "[--allow-placement-at=0xHH,x,y] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] [--format "
           "<json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"map", "x", "y", "tile"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
};

// Hash-bound relocation of existing live native entrance/return rows.
class OverworldApplyEndpointPlanCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "overworld-apply-endpoint-plan";
  }
  Descriptor Describe() const override {
    Descriptor descriptor;
    descriptor.display_name = GetName();
    descriptor.summary =
        "Apply a hash-bound native endpoint plan through the model; dry-run by "
        "default";
    return descriptor;
  }
  std::string GetUsage() const override {
    return "overworld-apply-endpoint-plan --plan <json> --plan-sha256 <sha256> "
           "--output <new-rom> "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] [--write] "
           "[--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
};

// Imports physical pages into an already-loaded native overworld. Publication
// is deliberately separate from the caller's ROM and is exclusive-create only.
// --native-source consumes a hash-bound native-source export instead of a
// donor ROM: selected special pages' grids and page Tile16 definitions, plus
// their appearance profiles when --apply-native-profiles is set.
class OverworldImportMapsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-import-maps"; }
  std::string GetDescription() const {
    return "Stage selected physical map grids, referenced Tile16 definitions, "
           "ordinary graphics assignments and palette dependencies from a "
           "donor (or selected special-page grids and page Tile16 definitions "
           "from a native-source export) into a native overworld; reject "
           "foreign owners; dry-run by default";
  }
  Descriptor Describe() const override {
    Descriptor descriptor;
    descriptor.display_name = GetName();
    descriptor.summary = GetDescription();
    return descriptor;
  }
  std::string GetUsage() const override {
    return "overworld-import-maps (--donor <rom> | --native-source <json>) "
           "[--native-source-sha256 <sha256>] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--apply-native-profiles] "
           "--maps <hex,hex,...> --output <new-rom> [--write] "
           "[--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
};

/**
 * @brief Command handler for finding tiles in overworld
 */
class OverworldFindTileCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-find-tile"; }
  std::string GetDescription() const {
    return "Find tiles by ID in overworld maps";
  }
  std::string GetUsage() const {
    return "overworld-find-tile --tile <hex> [--map <hex>] "
           "[--world <light|dark|special>] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"tile"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for describing overworld maps
 */
class OverworldDescribeMapCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-describe-map"; }
  std::string GetDescription() const {
    return "Get detailed description of an overworld map";
  }
  std::string GetUsage() const {
    return "overworld-describe-map --screen <hex> [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"screen"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for listing warps in overworld
 */
class OverworldListWarpsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-list-warps"; }
  std::string GetDescription() const {
    return "List all warps in overworld maps";
  }
  std::string GetUsage() const {
    return "overworld-list-warps [--screen <screen_id>] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return absl::OkStatus();  // No required args
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for listing sprites in overworld
 */
class OverworldListSpritesCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-list-sprites"; }
  std::string GetDescription() const {
    return "List all sprites in overworld maps";
  }
  std::string GetUsage() const {
    return "overworld-list-sprites [--screen <screen_id>] [--phase <0|1|2>] "
           "[--sprite <hex id>] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return absl::OkStatus();  // No required args
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for listing items in overworld
 */
class OverworldListItemsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-list-items"; }
  std::string GetDescription() const {
    return "List all hidden item placements in overworld maps";
  }
  std::string GetUsage() const {
    return "overworld-list-items [--screen <screen_id>] [--format "
           "<json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return absl::OkStatus();  // No required args
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for getting entrance information
 */
class OverworldGetEntranceCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-get-entrance"; }
  std::string GetDescription() const {
    return "Find the overworld markers that lead to an entrance ID";
  }
  std::string GetUsage() const {
    return "overworld-get-entrance --entrance <entrance_id> "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] [--format "
           "<json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"entrance"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for getting tile statistics
 */
class OverworldTileStatsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-tile-stats"; }
  std::string GetDescription() const {
    return "Count tile16 usage per screen, per world and per tile16 id";
  }
  std::string GetUsage() const {
    return "overworld-tile-stats [--screen <hex>|--map <hex>] "
           "[--world <light|dark|special>] [--tile <hex> [--details]] "
           "[--top <n>] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return absl::OkStatus();  // No required args
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Inspect or set per-map mosaic (....udlr) including Lyra tail maps
 * $A0-$BF and ZSCustomOverworld v3 maps $00-$9F.
 * Without --value, inspects the map's current mosaic flags. With --value,
 * previews in dry-run by default; --write persists either to a new --output
 * path or in-place with backup (guarded by --allow-project-rom inside an
 * Oracle checkout), then verifies cold disk readback.
 */
class OverworldSetMosaicCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-set-mosaic"; }
  std::string GetDescription() const {
    return "Inspect or set one overworld map mosaic byte (....udlr). Supports "
           "Lyra native maps $00-$BF (directory table id 3 with CRC-safe seal "
           "+ ZS pool mirror for $00-$9F) and ZSCustomOverworld v3 maps "
           "$00-$9F. Inspects when --value is omitted; dry-run by default "
           "unless --write, with backup (in-place) and cold readback "
           "verification";
  }
  std::string GetUsage() const {
    return "overworld-set-mosaic --map <hex> [--value <hex>] "
           "[--output <new-rom>] [--write|--dry-run] [--allow-project-rom] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"map"});
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
};

/**
 * @brief Set one static graphics-group slot (directory table id 6) for one
 * overworld map. Maps $00-$9F also update the matching byte of the legacy
 * ZS pool table (PC 0x140480, the one the game reads); the rest of that pool
 * row is left as it was. Dry-run by default. --write requires --output as a
 * new ROM path and seals via SealNativeOverworldTerrain (entry 6 + CRCs).
 */
class OverworldSetGfxSlotCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-set-gfx-slot"; }
  std::string GetDescription() const {
    return "Set one overworld map's static graphics-group slot (0-7) to a "
           "sheet id. Updates directory table id 6 and, for maps $00-$9F, the "
           "same slot of the legacy pool table; CRC-safe seal. Dry-run unless "
           "--write; --output must be a new file";
  }
  std::string GetUsage() const {
    return "overworld-set-gfx-slot --map <hex> --slot <0-7> --sheet <hex> "
           "--output <new-rom> [--write] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"map", "slot", "sheet", "output"});
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Set one overworld map's area_palette (palette set index) and/or
 * per-map main_palette. Supports native Lyra descriptor ROMs (directory tables
 * 31 and 2 + legacy mirrors with CRC-safe seal), ZSCustomOverworld v2/v3, and
 * vanilla ROMs. Dry-run by default; --write requires a new --output path.
 */
class OverworldSetAreaPaletteCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-set-area-palette"; }
  std::string GetDescription() const {
    return "Set an overworld map's area_palette (palette set selector) and/or "
           "main_palette. Validates bounds against vanilla or project-extended "
           "palette counts and supports Lyra native, ZSCustomOverworld v2/v3, "
           "and vanilla save paths. Dry-run unless --write; --output must be a "
           "new file";
  }
  std::string GetUsage() const override {
    return "overworld-set-area-palette --map <hex> [--palette <hex>] "
           "[--main <hex>] [--output <new-rom>] [--write|--dry-run] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--project-context <project.yaze>] [--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    if (auto status = parser.RequireArgs({"map"}); !status.ok()) {
      return status;
    }
    if (!parser.GetString("palette").has_value() &&
        !parser.GetString("main").has_value()) {
      return absl::InvalidArgumentError(
          "At least one of --palette or --main is required");
    }
    return absl::OkStatus();
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Set aux1, aux2, and/or anim selectors on an overworld palette group
 * row (4-byte entry in OverworldPaletteSets or bound palette-set extension).
 * Validates bounds against vanilla or project-extended aux/anim counts and
 * checks dungeon palette-set ownership on legacy rows. Dry-run by default;
 * --write requires a new --output path.
 */
class OverworldSetPaletteGroupCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-set-palette-group"; }
  std::string GetDescription() const {
    return "Set aux1, aux2, and/or anim palette indices on an overworld "
           "palette group row. Validates bounds against vanilla or "
           "project-extended palette counts. Dry-run unless --write; --output "
           "must be a new file";
  }
  std::string GetUsage() const override {
    return "overworld-set-palette-group --group <hex> [--aux1 <hex>] "
           "[--aux2 <hex>] [--anim <hex>] [--output <new-rom>] "
           "[--write|--dry-run] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--project-context <project.yaze>] [--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    if (auto status = parser.RequireArgs({"group"}); !status.ok()) {
      return status;
    }
    if (parser.GetString("main").has_value()) {
      return absl::InvalidArgumentError(
          "Overworld palette groups only store --aux1, --aux2, and --anim; "
          "set per-map main palette with overworld-set-area-palette --map "
          "<hex> --main <hex>");
    }
    if (!parser.GetString("aux1").has_value() &&
        !parser.GetString("aux2").has_value() &&
        !parser.GetString("anim").has_value()) {
      return absl::InvalidArgumentError(
          "At least one of --aux1, --aux2, or --anim is required");
    }
    return absl::OkStatus();
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Write colors of one overworld main/aux/animated palette record,
 * legacy or in a project-bound palette extension. --copy-from seeds the whole
 * record from another record of the same family; --colors / --index+--color
 * then override single entries (RRGGBB, quantized to BGR555). Reports the
 * palette-set rows that select the record so shared rows are visible before a
 * write (aux/anim only; main reports consumer_scan "not_computed").
 * --expect-sha256 refuses a stale input ROM in every mode. Dry-run by default;
 * --write requires a new --output path, only the record's own color bytes may
 * change, and the written file is read back (removed on mismatch).
 */
class OverworldSetPaletteColorCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const { return "overworld-set-palette-color"; }
  std::string GetDescription() const {
    return "Write colors of an overworld main/aux/animated palette record "
           "(legacy or project-extended); optional --copy-from seeds the "
           "record. Dry-run unless --write; --output must be a new file";
  }
  std::string GetUsage() const override {
    return "overworld-set-palette-color --family <main|aux|anim> "
           "--palette <hex> [--copy-from <hex>] "
           "[--colors <i=RRGGBB,...> | --index <n> --color <RRGGBB> "
           "[--expect-color <RRGGBB>]] [--expect-sha256 <input-rom-sha256>] "
           "[--output <new-rom>] "
           "[--write|--dry-run] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--project-context <project.yaze>] [--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    if (auto status = parser.RequireArgs({"family", "palette"}); !status.ok()) {
      return status;
    }
    const bool has_index = parser.GetString("index").has_value();
    const bool has_color = parser.GetString("color").has_value();
    const bool has_colors = parser.GetString("colors").has_value();
    if (has_index != has_color) {
      return absl::InvalidArgumentError(
          "--index and --color must be passed together");
    }
    if (has_colors && has_index) {
      return absl::InvalidArgumentError(
          "Pass either --colors or --index/--color, not both");
    }
    if (parser.GetString("expect-color").has_value() && !has_index) {
      return absl::InvalidArgumentError("--expect-color requires --index");
    }
    if (!has_colors && !has_index &&
        !parser.GetString("copy-from").has_value()) {
      return absl::InvalidArgumentError(
          "Nothing to write: pass --copy-from, --colors or --index/--color");
    }
    return absl::OkStatus();
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Update ZSCustomOverworld or native overworld area properties
 * (area_palette, main_palette, area_graphics, animated_gfx, subscreen_overlay,
 * area_specific_bg_color) on one map via native zelda3::Overworld save paths.
 * Dry-run by default; --write persists (in-place with backup or to --output)
 * and verifies on cold reload.
 */
class OverworldSetAreaPropertiesCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "overworld-set-area-properties";
  }
  std::string GetDescription() const {
    return "Set ZSCustomOverworld or native overworld area properties "
           "(area_palette, main_palette, area_graphics, animated_gfx, "
           "subscreen_overlay, area_specific_bg_color, sprite_graphics, "
           "sprite_palette) on one map (dry-run by default). Persists via "
           "native Overworld save methods and verifies reload";
  }
  std::string GetUsage() const override {
    return "overworld-set-area-properties (--map <hex> | --screen <hex>) "
           "[--area-palette <hex>] [--main-palette <hex>] "
           "[--area-graphics <hex>] [--animated-gfx <hex>] "
           "[--subscreen-overlay <hex>] [--area-specific-bg-color <hex>] "
           "[--sprite-graphics <hex>] [--sprite-palette <hex>] "
           "[--phase <0|1|2|all>] "
           "[--sync-children] [--output <new-rom>] [--write] "
           "[--allow-project-rom] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--project-context <project.yaze>] [--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    if (!parser.GetString("map").has_value() &&
        !parser.GetString("screen").has_value()) {
      return absl::InvalidArgumentError("One of --map or --screen is required");
    }
    if (!parser.GetString("area-palette").has_value() &&
        !parser.GetString("main-palette").has_value() &&
        !parser.GetString("area-graphics").has_value() &&
        !parser.GetString("animated-gfx").has_value() &&
        !parser.GetString("subscreen-overlay").has_value() &&
        !parser.GetString("area-specific-bg-color").has_value() &&
        !parser.GetString("sprite-graphics").has_value() &&
        !parser.GetString("sprite-palette").has_value()) {
      return absl::InvalidArgumentError(
          "At least one property flag is required (--area-palette, "
          "--main-palette, --area-graphics, --animated-gfx, "
          "--subscreen-overlay, --area-specific-bg-color, --sprite-graphics, "
          "or --sprite-palette)");
    }
    return absl::OkStatus();
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
};

/**
 * @brief Move or update an overworld entrance via native Overworld::SaveEntrances.
 * Dry-run by default; --write persists (in-place with backup or to --output)
 * and verifies on cold reload.
 */
class OverworldSetEntranceCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-set-entrance"; }
  std::string GetDescription() const {
    return "Move or update an overworld entrance (map, x/y or tile-x/tile-y, "
           "entrance-id, hole, deleted) via native Overworld::SaveEntrances "
           "(dry-run by default)";
  }
  std::string GetUsage() const override {
    return "overworld-set-entrance (--entrance <id> | --index <row>) "
           "[--from-map <hex>] [--map <hex> | --screen <hex>] "
           "[--x <px> --y <px> | --tile-x <tx> --tile-y <ty>] "
           "[--entrance-id <hex>] [--hole <true|false>] "
           "[--deleted <true|false>] [--output <new-rom>] [--write] "
           "[--allow-project-rom] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--project-context <project.yaze>] [--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    if (!parser.GetString("entrance").has_value() &&
        !parser.GetString("index").has_value()) {
      return absl::InvalidArgumentError(
          "One of --entrance or --index is required");
    }
    if (!parser.GetString("map").has_value() &&
        !parser.GetString("screen").has_value() &&
        !parser.GetString("x").has_value() &&
        !parser.GetString("y").has_value() &&
        !parser.GetString("tile-x").has_value() &&
        !parser.GetString("tile-y").has_value() &&
        !parser.GetString("entrance-id").has_value() &&
        !parser.GetString("hole").has_value() &&
        !parser.GetString("deleted").has_value()) {
      return absl::InvalidArgumentError(
          "At least one field to update is required (--map/--screen, --x/--y, "
          "--tile-x/--tile-y, --entrance-id, --hole, or --deleted)");
    }
    return absl::OkStatus();
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
};

/**
 * @brief Move or update an overworld exit via native Overworld::SaveExits.
 * Dry-run by default; --write persists (in-place with backup or to --output)
 * and verifies on cold reload.
 */
class OverworldSetExitCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-set-exit"; }
  std::string GetDescription() const {
    return "Move or update an overworld exit (map, x/y or tile-x/tile-y, "
           "room-id, deleted) via native Overworld::SaveExits (dry-run by "
           "default)";
  }
  std::string GetUsage() const override {
    return "overworld-set-exit (--room <hex> | --index <row>) "
           "[--from-map <hex>] [--map <hex> | --screen <hex>] "
           "[--x <px> --y <px> | --tile-x <tx> --tile-y <ty>] "
           "[--room-id <hex>] [--deleted <true|false>] "
           "[--output <new-rom>] [--write] [--allow-project-rom] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--project-context <project.yaze>] [--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    if (!parser.GetString("room").has_value() &&
        !parser.GetString("index").has_value()) {
      return absl::InvalidArgumentError("One of --room or --index is required");
    }
    if (!parser.GetString("map").has_value() &&
        !parser.GetString("screen").has_value() &&
        !parser.GetString("x").has_value() &&
        !parser.GetString("y").has_value() &&
        !parser.GetString("tile-x").has_value() &&
        !parser.GetString("tile-y").has_value() &&
        !parser.GetString("room-id").has_value() &&
        !parser.GetString("deleted").has_value()) {
      return absl::InvalidArgumentError(
          "At least one field to update is required (--map/--screen, --x/--y, "
          "--tile-x/--tile-y, --room-id, or --deleted)");
    }
    return absl::OkStatus();
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_OVERWORLD_COMMANDS_H_
