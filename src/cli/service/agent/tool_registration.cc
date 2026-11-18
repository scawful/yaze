#include "cli/service/agent/tool_registration.h"
#include "cli/service/agent/tool_registry.h"

#include "cli/handlers/game/dialogue_commands.h"
#include "cli/handlers/game/dungeon_collision_commands.h"
#include "cli/handlers/game/dungeon_commands.h"
#include "cli/handlers/game/dungeon_edit_commands.h"
#include "cli/handlers/game/dungeon_find_commands.h"
#include "cli/handlers/game/dungeon_map_commands.h"
#include "cli/handlers/game/dungeon_sprite_audits.h"
#include "cli/handlers/game/dungeon_tile_type_commands.h"
#include "cli/handlers/game/message_commands.h"
#include "cli/handlers/game/minecart_commands.h"
#include "cli/handlers/game/music_commands.h"
#include "cli/handlers/game/overworld_commands.h"
#include "cli/handlers/game/overworld_structure_audits.h"
#include "cli/handlers/game/overworld_tile16_refs.h"
#include "cli/handlers/game/overworld_tile16_reuse_audit.h"
#include "cli/handlers/game/overworld_tile_catalog_commands.h"
#include "cli/handlers/game/progression_commands.h"
#include "cli/handlers/graphics/sprite_commands.h"
#include "cli/handlers/tools/test_helpers_commands.h"
#include "cli/service/resources/command_context.h"
#ifdef YAZE_WITH_GRPC
#include "cli/handlers/tools/emulator_commands.h"
#endif
#include "cli/handlers/tools/gui_commands.h"
#include "cli/handlers/tools/resource_commands.h"
#include "cli/service/agent/tools/build_tool.h"
#include "cli/service/agent/tools/code_gen_tool.h"
#include "cli/service/agent/tools/filesystem_tool.h"
#include "cli/service/agent/tools/memory_inspector_tool.h"
#include "cli/service/agent/tools/project_graph_tool.h"  // New tool
#include "cli/service/agent/tools/project_tool.h"
#include "cli/service/agent/tools/visual_analysis_tool.h"

namespace yaze {
namespace cli {
namespace agent {

using namespace yaze::cli::handlers;
using namespace yaze::cli::agent::tools;

namespace {

template <typename HandlerClass>
void RegisterBuiltinTool(ToolRegistry& registry, ToolDefinition definition) {
  // A bare-name usage carries no flags; the handler's usage is the contract
  // that required/flag argument inference and tools-describe rely on.
  if (definition.usage == definition.name) {
    definition.usage = HandlerClass().GetUsage();
  }
  registry.RegisterTool(std::move(definition),
                        []() { return std::make_unique<HandlerClass>(); });
}

#define REGISTER_BUILTIN_AGENT_TOOL(Name, Category, Desc, Usage, Examples, \
                                    ReqRom, ReqProject, HandlerClass)      \
  RegisterBuiltinTool<HandlerClass>(registry, {Name,                       \
                                               Category,                   \
                                               Desc,                       \
                                               Usage,                      \
                                               Examples,                   \
                                               ReqRom,                     \
                                               ReqProject,                 \
                                               ToolAccess::kReadOnly,      \
                                               {},                         \
                                               {}});

}  // namespace

// Placeholder classes for meta-tools (they're handled specially in the
// dispatcher) but still need handlers for registry metadata.
class MetaToolsListHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "tools-list"; }
  std::string GetUsage() const override { return "tools-list"; }
  bool RequiresRom() const override { return false; }

 protected:
  absl::Status ValidateArgs(const resources::ArgumentParser&) override {
    return absl::OkStatus();
  }
  absl::Status Execute(Rom*, const resources::ArgumentParser&,
                       resources::OutputFormatter&) override {
    return absl::UnimplementedError(
        "Handled by ToolDispatcher meta-tool handler");
  }
};

class MetaToolsDescribeHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "tools-describe"; }
  std::string GetUsage() const override {
    return "tools-describe --name=<tool>";
  }
  bool RequiresRom() const override { return false; }

 protected:
  absl::Status ValidateArgs(const resources::ArgumentParser&) override {
    return absl::OkStatus();
  }
  absl::Status Execute(Rom*, const resources::ArgumentParser&,
                       resources::OutputFormatter&) override {
    return absl::UnimplementedError(
        "Handled by ToolDispatcher meta-tool handler");
  }
};

class MetaToolsSearchHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "tools-search"; }
  std::string GetUsage() const override {
    return "tools-search --query=<keyword>";
  }
  bool RequiresRom() const override { return false; }

 protected:
  absl::Status ValidateArgs(const resources::ArgumentParser&) override {
    return absl::OkStatus();
  }
  absl::Status Execute(Rom*, const resources::ArgumentParser&,
                       resources::OutputFormatter&) override {
    return absl::UnimplementedError(
        "Handled by ToolDispatcher meta-tool handler");
  }
};

void RegisterBuiltinAgentTools(ToolRegistry& registry) {
  // Meta-tools (handled specially but registered for discovery)
  REGISTER_BUILTIN_AGENT_TOOL("tools-list", "meta", "List all available tools",
                              "tools-list", {}, false, false,
                              MetaToolsListHandler)
  REGISTER_BUILTIN_AGENT_TOOL("tools-describe", "meta",
                              "Get detailed information about a tool",
                              "tools-describe --name=<tool>", {}, false, false,
                              MetaToolsDescribeHandler)
  REGISTER_BUILTIN_AGENT_TOOL("tools-search", "meta", "Search tools by keyword",
                              "tools-search --query=<keyword>", {}, false,
                              false, MetaToolsSearchHandler)

  // Resource commands
  REGISTER_BUILTIN_AGENT_TOOL(
      "resource-list", "resource", "List resource labels",
      "resource-list --type=<type>", {"resource-list --type=dungeon"}, true,
      false, ResourceListCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "resource-search", "resource", "Search resource labels",
      "resource-search --query=<query>", {"resource-search --query=castle"},
      true, false, ResourceSearchCommandHandler)

  // Dungeon commands
  REGISTER_BUILTIN_AGENT_TOOL("dungeon-list-sprites", "dungeon",
                              "List sprites in a dungeon room",
                              "dungeon-list-sprites --room=<id>", {}, true,
                              false, DungeonListSpritesCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "dungeon-encounter-census", "dungeon",
      "Census encounters with HP, damage, prize, and difficulty spikes",
      "dungeon-encounter-census [--room=<hex>] [--no-overworld]", {}, true,
      false, DungeonEncounterCensusCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "dungeon-sprite-load-audit", "dungeon",
      "Audit room sprite counts, spriteset sheets, OAM, and missing gfx",
      "dungeon-sprite-load-audit [--room=<hex>]", {}, true, false,
      DungeonSpriteLoadAuditCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("dungeon-describe-room", "dungeon",
                              "Describe a room",
                              "dungeon-describe-room --room=<id>", {}, true,
                              false, DungeonDescribeRoomCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("dungeon-export-room", "dungeon",
                              "Export room data",
                              "dungeon-export-room --room=<id>", {}, true,
                              false, DungeonExportRoomCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("dungeon-list-objects", "dungeon",
                              "List room objects",
                              "dungeon-list-objects --room=<id>", {}, true,
                              false, DungeonListObjectsCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "dungeon-object-extents", "dungeon",
      "List dungeon object tile footprints from draw routines",
      "dungeon-object-extents --room=<id>", {}, true, false,
      DungeonObjectExtentsCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("dungeon-list-custom-collision", "dungeon",
                              "List custom collision tiles for a room",
                              "dungeon-list-custom-collision --room=<id>", {},
                              true, false,
                              DungeonListCustomCollisionCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "dungeon-export-custom-collision-json", "dungeon",
      "Export custom collision maps to JSON",
      "dungeon-export-custom-collision-json --out=<path> "
      "[--room=<id>|--rooms=<ids>|--all] [--report=<path>]",
      {}, true, true, DungeonExportCustomCollisionJsonCommandHandler)
  RegisterBuiltinTool<DungeonImportCustomCollisionJsonCommandHandler>(
      registry,
      {"dungeon-import-custom-collision-json",
       "dungeon",
       "Import custom collision maps and immediately save unless --dry-run",
       "dungeon-import-custom-collision-json --in=<path> "
       "[--dry-run [--report=<path>]] [--sandbox | --mock-rom] "
       "[--replace-all --force]",
       {},
       true,
       true,
       ToolAccess::kMutating,
       {},
       {"dry-run", "sandbox", "mock-rom", "replace-all", "force"}});
  REGISTER_BUILTIN_AGENT_TOOL(
      "dungeon-export-water-fill-json", "dungeon",
      "Export water fill zones to JSON",
      "dungeon-export-water-fill-json --out=<path> "
      "[--room=<id>|--rooms=<ids>|--all] [--report=<path>]",
      {}, true, true, DungeonExportWaterFillJsonCommandHandler)
  RegisterBuiltinTool<DungeonImportWaterFillJsonCommandHandler>(
      registry,
      {"dungeon-import-water-fill-json",
       "dungeon",
       "Import water fill zones and immediately save unless --dry-run",
       "dungeon-import-water-fill-json --in=<path> "
       "[--dry-run [--report=<path>]] [--sandbox | --mock-rom] "
       "[--strict-masks]",
       {},
       true,
       true,
       ToolAccess::kMutating,
       {},
       {"dry-run", "sandbox", "mock-rom", "strict-masks"}});
  REGISTER_BUILTIN_AGENT_TOOL(
      "dungeon-minecart-audit", "dungeon",
      "Audit minecart-related room data (objects/sprites/collision)",
      "dungeon-minecart-audit --room=<id>", {}, true, false,
      DungeonMinecartAuditCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "dungeon-minecart-map", "dungeon",
      "Enumerate track tile positions/types with ASCII grid for "
      "spatial reasoning",
      "dungeon-minecart-map --room=<id>", {}, true, false,
      DungeonMinecartMapCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("dungeon-get-room-tiles", "dungeon",
                              "Get room tiles",
                              "dungeon-get-room-tiles --room=<id>", {}, true,
                              false, DungeonGetRoomTilesCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "dungeon-tile-types", "dungeon",
      "Vanilla collision tile types ($7F2000/$7F3000); pits are 0x20",
      "dungeon-tile-types --room=<id> [--layer=upper|lower|both] "
      "[--type=<hex>] [--no-rows]",
      {}, true, false, DungeonTileTypesCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "dungeon-set-room-property", "dungeon",
      "Set room property (palette, blockset, spriteset, effect, tag1, tag2, "
      "holewarp, dark=0|1, layout, floor1, floor2)",
      "dungeon-set-room-property --room=<id> --property=<property> "
      "--value=<val>",
      {}, true, false, DungeonSetRoomPropertyCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("dungeon-room-header", "dungeon",
                              "Debug room header bytes",
                              "dungeon-room-header --room=<id>", {}, true,
                              false, DungeonRoomHeaderCommandHandler)
  RegisterBuiltinTool<DungeonFindCommandHandler>(
      registry,
      {"dungeon-find",
       "dungeon",
       "Search all rooms for sprites, key drops, chest/pot items, tags, dark "
       "rooms or spritesets",
       "dungeon-find",
       {"dungeon-find --item=0x0C", "dungeon-find --dark",
        "dungeon-find --key-drop", "dungeon-find --sprite=Eyegore"},
       true,
       false,
       ToolAccess::kReadOnly,
       {},
       {"dark", "key-drop"}});
  RegisterBuiltinTool<DungeonListEntrancesCommandHandler>(
      registry,
      {"dungeon-list-entrances",
       "dungeon",
       "List regular dungeon entrances with room, dungeon and exit IDs",
       "dungeon-list-entrances",
       {"dungeon-list-entrances", "dungeon-list-entrances --dungeon=0x04"},
       true,
       false,
       ToolAccess::kReadOnly,
       {},
       {}});
  RegisterBuiltinTool<DungeonKeyBalanceCommandHandler>(
      registry,
      {"dungeon-key-balance",
       "dungeon",
       "Count small/big key sources and sinks per dungeon; non-zero exit when "
       "a dungeon is short of keys or lacks a big key",
       "dungeon-key-balance",
       {"dungeon-key-balance",
        "dungeon-key-balance --project=<folder> "
        "--dungeon=D1"},
       true,
       false,
       ToolAccess::kReadOnly,
       {},
       {}});
  RegisterBuiltinTool<ProgressionAuditCommandHandler>(
      registry,
      {"progression-audit",
       "dungeon",
       "Map room features to required items through a spec and check its "
       "rules; non-zero exit on a failed rule",
       "progression-audit --spec=<json>",
       {"progression-audit --spec=expectations.json --project=<folder>"},
       true,
       false,
       ToolAccess::kReadOnly,
       {},
       {"all-rooms"}});
  REGISTER_BUILTIN_AGENT_TOOL(
      "dungeon-get-palette", "dungeon",
      "Resolve a US/OOS room's shared dungeon palette and affected rooms",
      "dungeon-get-palette --room=<hex> [--index=<0..89>]", {}, true, false,
      DungeonGetPaletteCommandHandler)
  RegisterBuiltinTool<DungeonSetPaletteColorCommandHandler>(
      registry,
      {"dungeon-set-palette-color",
       "dungeon",
       "Dry-run or persist one US/OOS shared dungeon palette color with CAS, "
       "manifest, clean-file baseline, backup, atomic-save, and "
       "external-readback guards",
       "dungeon-set-palette-color --room=<hex> --index=<0..89> "
       "--expect-palette-set=<hex> --expect-palette-index=<0..19> "
       "--expect-color=<hex> --color=<hex> --manifest=<path> [--write]",
       {},
       true,
       false,
       ToolAccess::kMutating,
       {},
       {"write"}});
  RegisterBuiltinTool<DungeonPauseMapExportCommandHandler>(
      registry,
      {"dungeon-pause-map-export",
       "dungeon",
       "Export dungeon pause-map floor grids, templates, boss metadata, and "
       "chest markers to JSON (with optional preview PNG)",
       "dungeon-pause-map-export",
       {},
       true,
       false,
       ToolAccess::kReadOnly,
       {},
       {"include-templates", "include-chests"}});
  RegisterBuiltinTool<DungeonPauseMapApplyCommandHandler>(
      registry,
      {"dungeon-pause-map-apply",
       "dungeon",
       "Validate (dry-run by default) or apply (--write) dungeon pause-map "
       "JSON specs matching ScreenEditor serialization",
       "dungeon-pause-map-apply",
       {},
       true,
       false,
       ToolAccess::kMutating,
       {},
       {"write", "dry-run", "allow-template-overwrite",
        "allow-lyra-layout-writes", "experimental-page-tile16", "sandbox",
        "mock-rom"}});

  // Overworld commands
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-get-tile", "overworld",
      "Get the tile16 id at an overworld area position. map is a hex screen "
      "id; x/y are decimal tile16 coordinates relative to the parent area's "
      "top-left (0-31 small, 0-63 on doubled axes of large/wide/tall areas)",
      "overworld-get-tile --map=<hex> --x=<area_tile_x> --y=<area_tile_y>", {},
      true, false, OverworldGetTileCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-set-mosaic", "overworld",
      "Set one overworld map mosaic byte (....udlr), including Lyra tail "
      "maps $A0-$BF via directory table id 3 with CRC-safe seal. Dry-run "
      "unless write is set; output must be a new file",
      "overworld-set-mosaic --map=<hex> --value=<hex> --output=<new-rom> "
      "[--write]",
      {}, true, true, OverworldSetMosaicCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-set-tile", "overworld",
      "Set one tile16 id at an overworld area position (coordinates as "
      "overworld-get-tile). Dry-run unless write is set",
      "overworld-set-tile --map=<hex> --x=<area_tile_x> --y=<area_tile_y> "
      "--tile=<hex> [--write]",
      {}, true, true, OverworldSetTileCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-import-maps", "overworld",
      "Import selected physical map grids and ordinary graphics/palette "
      "dependencies from a donor, or selected special-page grids and page "
      "Tile16 definitions from a hash-bound native-source export (optionally "
      "applying their appearance profiles), into a native overworld; dry-run "
      "unless write is set; output must be a new file",
      "overworld-import-maps (--donor=<rom> | --native-source=<json>) "
      "[--native-source-sha256=<sha256>] "
      "[--allow-lyra-layout-writes|--experimental-page-tile16] "
      "[--apply-native-profiles] "
      "--maps=<hex,hex,...> --output=<new-rom> [--write]",
      {}, true, true, OverworldImportMapsCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-apply-endpoint-plan", "overworld",
      "Relocate existing native entrance/return rows using a complete "
      "hash-bound "
      "endpoint plan; normal model save and cold reopen; dry-run by default",
      "overworld-apply-endpoint-plan --plan=<json> --plan-sha256=<sha256> "
      "--output=<new-rom> "
      "[--allow-lyra-layout-writes|--experimental-page-tile16] [--write]",
      {}, true, true, OverworldApplyEndpointPlanCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-find-tile", "overworld",
      "Find every position of a tile16 id; x/y in each match feed "
      "overworld-get-tile",
      "overworld-find-tile --tile=<hex> [--map=<hex>] "
      "[--world=<light|dark|special>]",
      {}, true, false, OverworldFindTileCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("overworld-describe-map", "overworld",
                              "Describe a map",
                              "overworld-describe-map --screen=<hex>", {}, true,
                              false, OverworldDescribeMapCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("overworld-list-warps", "overworld", "List warps",
                              "overworld-list-warps [--screen=<hex>]", {}, true,
                              false, OverworldListWarpsCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-list-sprites", "overworld", "List sprites",
      "overworld-list-sprites --screen=<id> "
      "[--phase=0|1|2]",
      {}, true, false, OverworldListSpritesCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-get-entrance", "overworld", "Get entrance info",
      "overworld-get-entrance --entrance=<hex> "
      "[--allow-lyra-layout-writes|--experimental-page-tile16]",
      {}, true, false, OverworldGetEntranceCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-tile-stats", "overworld",
      "Count tile16 usage per screen, per world and per tile16 id",
      "overworld-tile-stats [--map=<hex>] [--world=<light|dark|special>] "
      "[--tile=<hex>] [--top=<n>]",
      {}, true, false, OverworldTileStatsCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-tile16-refs", "overworld",
      "List Tile16 IDs drawn by overlay streams, IDs free of maps and "
      "overlays, or overlay IDs whose definition changed vs a pin file",
      "overworld-tile16-refs [--overlay-asm=<file>] [--free] "
      "[--asm-root=<dir>] [--pins=<json>]",
      {}, true, false, OverworldTile16RefsCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-sky-cliff-rim-grammar", "overworld",
      "Flag sky-cliff rims broken by flat fill and leftover vanilla tiles",
      "overworld-sky-cliff-rim-grammar [--map=<hex>]", {}, true, false,
      OverworldSkyCliffRimCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-waterfall-anatomy", "overworld",
      "Flag crestless waterfall tops, dry stubs and dry-cliff splash",
      "overworld-waterfall-anatomy [--map=<hex>]", {}, true, false,
      OverworldWaterfallAnatomyCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-water-edge-silhouette", "overworld",
      "Flag diagonal water waves, speckles and cross-map water-edge seams",
      "overworld-water-edge-silhouette [--map=<hex>]", {}, true, false,
      OverworldWaterEdgeSilhouetteCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-sheet-context-tile-leak", "overworld",
      "Flag Tile16 cells whose sheet or palette disagrees with their home",
      "overworld-sheet-context-tile-leak [--map=<hex>]", {}, true, false,
      OverworldSheetContextLeakCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-tile-catalog", "overworld",
      "Inspect L0-L4 tile usage catalog (sheets, Tile8, Tile16, Tile32 pool, "
      "and formation presets)",
      "overworld-tile-catalog [--map=<hex>] [--world=<0|1|2>] "
      "[--sheet=<hex>] [--tile8=<id>] [--tile16=<hex>] [--tile32=<hex>] "
      "[--presets=<json>] [--unused-only] [--top=<n>]",
      {}, true, false, OverworldTileCatalogCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-tile-connect", "overworld",
      "Rank connecting Tile16 candidates from an anchor tile+dir or cell "
      "neighbors using resolved Tile8 seams",
      "overworld-tile-connect --map=<hex> [--tile=<hex> --dir=<n|e|s|w>] "
      "[--at=<x,y>] [--top=<n>]",
      {}, true, false, OverworldTileConnectCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "overworld-tile16-reuse-audit", "overworld",
      "Audit overworld Tile16 pixel duplicates, H/V mirrors, sheet "
      "compatibility, page_tile16_ overrides, and rank compatible reuse "
      "candidates for a map role",
      "overworld-tile16-reuse-audit [--map=<hex>] "
      "[--find-for-map=<hex> --role=<cliff|stair|water-edge>] "
      "[--reference-map=<hex>] [--pins=<json>] [--overlay-asm=<file>] "
      "[--limit=<n>] [--json]",
      {}, true, false, OverworldTile16ReuseAuditCommandHandler)

  // Message & Dialogue commands
  REGISTER_BUILTIN_AGENT_TOOL("message-list", "message", "List messages",
                              "message-list", {}, true, false,
                              MessageListCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("message-read", "message", "Read message",
                              "message-read --id=<id>", {}, true, false,
                              MessageReadCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("message-search", "message", "Search messages",
                              "message-search --query=<text>", {}, true, false,
                              MessageSearchCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "message-source-sync", "message",
      "Dry-run or publish canonical expanded-message source artifacts",
      "message-source-sync --project=<path> --file=<bundle.json> "
      "[--expected-source-sha256=<sha256>] [--write]",
      {}, false, false, MessageSourceSyncCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("dialogue-list", "dialogue", "List dialogues",
                              "dialogue-list", {}, true, false,
                              DialogueListCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("dialogue-read", "dialogue", "Read dialogue",
                              "dialogue-read --id=<id>", {}, true, false,
                              DialogueReadCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("dialogue-search", "dialogue", "Search dialogues",
                              "dialogue-search --query=<text>", {}, true, false,
                              DialogueSearchCommandHandler)

  // GUI Automation commands
  REGISTER_BUILTIN_AGENT_TOOL("gui-place-tile", "gui", "Place a tile on canvas",
                              "gui-place-tile --x=<x> --y=<y> --tile=<id>", {},
                              false, false, GuiPlaceTileCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "gui-click", "gui", "Click GUI element",
      "gui-click --target=<type:label> [--widget-key=<key>] "
      "[--click-type=<left|right|middle|double>]",
      {}, false, false, GuiClickCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("gui-type", "gui", "Type text into a GUI element",
                              "gui-type --target=<type:label> --text=<text> "
                              "[--widget-key=<key>] [--clear-first]",
                              {}, false, false, GuiTypeCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("gui-wait", "gui",
                              "Wait for GUI condition/widget",
                              "gui-wait --condition=<condition> "
                              "[--widget-key=<key>] [--timeout-ms=<ms>]",
                              {}, false, false, GuiWaitCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "gui-assert", "gui", "Assert GUI condition/widget",
      "gui-assert --condition=<condition> [--widget-key=<key>]", {}, false,
      false, GuiAssertCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("gui-discover-tool", "gui", "Discover GUI tools",
                              "gui-discover-tool", {}, false, false,
                              GuiDiscoverToolCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("gui-screenshot", "gui", "Take screenshot",
                              "gui-screenshot", {}, false, false,
                              GuiScreenshotCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("gui-summarize-widgets", "gui",
                              "Get a high-level summary of visible GUI widgets",
                              "gui-summarize-widgets", {}, false, false,
                              GuiSummarizeWidgetsCommandHandler)

  // Music commands
  REGISTER_BUILTIN_AGENT_TOOL("music-list", "music", "List music tracks",
                              "music-list", {}, true, false,
                              MusicListCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("music-info", "music", "Get music info",
                              "music-info --id=<id>", {}, true, false,
                              MusicInfoCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("music-tracks", "music", "List tracks",
                              "music-tracks", {}, true, false,
                              MusicTracksCommandHandler)

  // Sprite commands
  REGISTER_BUILTIN_AGENT_TOOL("sprite-list", "sprite", "List sprites",
                              "sprite-list", {}, true, false,
                              SpriteListCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("sprite-properties", "sprite",
                              "Get sprite properties",
                              "sprite-properties --id=<id>", {}, true, false,
                              SpritePropertiesCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("sprite-palette", "sprite", "Get sprite palette",
                              "sprite-palette --id=<id>", {}, true, false,
                              SpritePaletteCommandHandler)

  // Filesystem commands
  REGISTER_BUILTIN_AGENT_TOOL(
      "filesystem-list", "filesystem", "List directory contents",
      "filesystem-list --path=<path>", {}, false, false, FileSystemListTool)
  REGISTER_BUILTIN_AGENT_TOOL(
      "filesystem-read", "filesystem", "Read file contents",
      "filesystem-read --path=<path>", {}, false, false, FileSystemReadTool)
  REGISTER_BUILTIN_AGENT_TOOL(
      "filesystem-exists", "filesystem", "Check file existence",
      "filesystem-exists --path=<path>", {}, false, false, FileSystemExistsTool)
  REGISTER_BUILTIN_AGENT_TOOL("filesystem-info", "filesystem", "Get file info",
                              "filesystem-info --path=<path>", {}, false, false,
                              FileSystemInfoTool)

  // Build commands
  REGISTER_BUILTIN_AGENT_TOOL(
      "build-configure", "build",
      "Configure the build system with a CMake preset",
      "build-configure --preset <preset> [--build-dir <dir>] "
      "[--verbose]",
      {}, false, false, BuildConfigureCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "build-compile", "build", "Build a specific target or all targets",
      "build-compile [--target <target>] [--config <config>] "
      "[--build-dir <dir>] [--verbose]",
      {}, false, false, BuildCompileCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "build-test", "build", "Run tests with optional filter",
      "build-test [--filter <pattern>] [--rom-path <path>] "
      "[--build-dir <dir>] [--verbose]",
      {}, false, false, BuildTestCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("build-status", "build",
                              "Get current build operation status",
                              "build-status [--build-dir <dir>]", {}, false,
                              false, BuildStatusCommandHandler)

  // Memory inspector commands
  REGISTER_BUILTIN_AGENT_TOOL("memory-analyze", "memory",
                              "Analyze memory region",
                              "memory-analyze --address=<addr> --length=<len>",
                              {}, true, false, MemoryAnalyzeTool)
  REGISTER_BUILTIN_AGENT_TOOL(
      "memory-search", "memory", "Search for byte pattern",
      "memory-search --pattern=<hex>", {}, true, false, MemorySearchTool)
  REGISTER_BUILTIN_AGENT_TOOL("memory-compare", "memory",
                              "Compare memory regions", "memory-compare", {},
                              true, false, MemoryCompareTool)
  REGISTER_BUILTIN_AGENT_TOOL("memory-check", "memory", "Check memory",
                              "memory-check", {}, true, false, MemoryCheckTool)
  REGISTER_BUILTIN_AGENT_TOOL("memory-regions", "memory",
                              "List known memory regions", "memory-regions", {},
                              false, false, MemoryRegionsTool)

  // Test helper tools
  REGISTER_BUILTIN_AGENT_TOOL("tools-helper-list", "tools",
                              "List test helper tools", "tools-helper-list", {},
                              false, false, ToolsListCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("tools-harness-state", "tools",
                              "Generate WRAM state", "tools-harness-state", {},
                              false, false, ToolsHarnessStateCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL(
      "tools-extract-values", "tools", "Extract vanilla ROM values",
      "tools-extract-values", {}, true, false, ToolsExtractValuesCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("tools-extract-golden", "tools",
                              "Extract golden data", "tools-extract-golden", {},
                              true, false, ToolsExtractGoldenCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("tools-patch-v3", "tools",
                              "Create v3 patched ROM", "tools-patch-v3", {},
                              true, false, ToolsPatchV3CommandHandler)

  // Visual analysis tools
  REGISTER_BUILTIN_AGENT_TOOL(
      "visual-find-similar-tiles", "visual", "Find tiles with similar patterns",
      "visual-find-similar-tiles", {}, true, false, TileSimilarityTool)
  REGISTER_BUILTIN_AGENT_TOOL(
      "visual-analyze-spritesheet", "visual", "Identify unused regions",
      "visual-analyze-spritesheet", {}, true, false, SpritesheetAnalysisTool)
  REGISTER_BUILTIN_AGENT_TOOL("visual-palette-usage", "visual",
                              "Analyze palette usage", "visual-palette-usage",
                              {}, true, false, PaletteUsageTool)
  REGISTER_BUILTIN_AGENT_TOOL(
      "visual-tile-histogram", "visual", "Generate tile usage histogram",
      "visual-tile-histogram", {}, true, false, TileHistogramTool)

  // Code generation tools
  REGISTER_BUILTIN_AGENT_TOOL("codegen-asm-hook", "codegen",
                              "Generate ASM hook", "codegen-asm-hook", {}, true,
                              false, CodeGenAsmHookTool)
  REGISTER_BUILTIN_AGENT_TOOL("codegen-freespace-patch", "codegen",
                              "Generate patch", "codegen-freespace-patch", {},
                              true, false, CodeGenFreespacePatchTool)
  REGISTER_BUILTIN_AGENT_TOOL("codegen-sprite-template", "codegen",
                              "Generate sprite ASM", "codegen-sprite-template",
                              {}, false, false, CodeGenSpriteTemplateTool)
  REGISTER_BUILTIN_AGENT_TOOL("codegen-event-handler", "codegen",
                              "Generate event handler", "codegen-event-handler",
                              {}, false, false, CodeGenEventHandlerTool)

  // Project management tools
  REGISTER_BUILTIN_AGENT_TOOL("project-status", "project",
                              "Show current project state", "project-status",
                              {}, true, true, ProjectStatusTool)
  REGISTER_BUILTIN_AGENT_TOOL("project-snapshot", "project",
                              "Create named checkpoint", "project-snapshot", {},
                              true, true, ProjectSnapshotTool)
  REGISTER_BUILTIN_AGENT_TOOL("project-restore", "project",
                              "Restore ROM to checkpoint", "project-restore",
                              {}, true, true, ProjectRestoreTool)
  REGISTER_BUILTIN_AGENT_TOOL("project-export", "project", "Export project",
                              "project-export", {}, true, true,
                              ProjectExportTool)
  REGISTER_BUILTIN_AGENT_TOOL("project-import", "project", "Import project",
                              "project-import", {}, false, true,
                              ProjectImportTool)
  REGISTER_BUILTIN_AGENT_TOOL("project-diff", "project",
                              "Compare project states", "project-diff", {},
                              true, true, ProjectDiffTool)
  REGISTER_BUILTIN_AGENT_TOOL(
      "project-graph", "project",
      "Query project graph info (files, symbols, config)",
      "project-graph --query=<info|files|symbols|lookup|writes|bank> "
      "[--path=<folder>] [--symbol=<name>] [--address=<hex>] [--bank=<hex>]",
      {}, true, true, ProjectGraphTool)

#ifdef YAZE_WITH_GRPC
  REGISTER_BUILTIN_AGENT_TOOL("emulator-step", "emulator", "Step emulator",
                              "emulator-step", {}, true, false,
                              EmulatorStepCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("emulator-run", "emulator", "Run emulator",
                              "emulator-run", {}, true, false,
                              EmulatorRunCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("emulator-pause", "emulator", "Pause emulator",
                              "emulator-pause", {}, true, false,
                              EmulatorPauseCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("emulator-reset", "emulator", "Reset emulator",
                              "emulator-reset", {}, true, false,
                              EmulatorResetCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("emulator-get-state", "emulator",
                              "Get emulator state", "emulator-get-state", {},
                              true, false, EmulatorGetStateCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("emulator-set-breakpoint", "emulator",
                              "Set breakpoint", "emulator-set-breakpoint", {},
                              true, false, EmulatorSetBreakpointCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("emulator-clear-breakpoint", "emulator",
                              "Clear breakpoint", "emulator-clear-breakpoint",
                              {}, true, false,
                              EmulatorClearBreakpointCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("emulator-list-breakpoints", "emulator",
                              "List breakpoints", "emulator-list-breakpoints",
                              {}, true, false,
                              EmulatorListBreakpointsCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("emulator-read-memory", "emulator", "Read memory",
                              "emulator-read-memory", {}, true, false,
                              EmulatorReadMemoryCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("emulator-write-memory", "emulator",
                              "Write memory", "emulator-write-memory", {}, true,
                              false, EmulatorWriteMemoryCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("emulator-get-registers", "emulator",
                              "Get registers", "emulator-get-registers", {},
                              true, false, EmulatorGetRegistersCommandHandler)
  REGISTER_BUILTIN_AGENT_TOOL("emulator-get-metrics", "emulator", "Get metrics",
                              "emulator-get-metrics", {}, true, false,
                              EmulatorGetMetricsCommandHandler)
#endif
}

#undef REGISTER_BUILTIN_AGENT_TOOL

}  // namespace agent
}  // namespace cli
}  // namespace yaze
