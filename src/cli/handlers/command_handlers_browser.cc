#include "cli/handlers/command_handlers.h"

#include <memory>
#include <vector>

#include "cli/handlers/game/dungeon_collision_commands.h"
#include "cli/handlers/game/dungeon_commands.h"
#include "cli/handlers/game/dungeon_design_audit_commands.h"
#include "cli/handlers/game/dungeon_edit_commands.h"
#include "cli/handlers/game/dungeon_expanded_commands.h"
#include "cli/handlers/game/dungeon_fun_metrics_commands.h"
#include "cli/handlers/game/minecart_commands.h"
#include "cli/handlers/game/overworld_commands.h"
#include "cli/handlers/game/overworld_graph_commands.h"
#include "cli/handlers/graphics/hex_commands.h"
#include "cli/handlers/graphics/palette_commands.h"
#include "cli/handlers/rom/rom_commands.h"
#include "cli/handlers/tools/resource_commands.h"

namespace yaze {
namespace cli {
namespace handlers {

std::vector<std::unique_ptr<resources::CommandHandler>>
CreateCliCommandHandlers() {
  std::vector<std::unique_ptr<resources::CommandHandler>> handlers;

  // Graphics commands (supported in browser)
  handlers.push_back(std::make_unique<HexReadCommandHandler>());
  handlers.push_back(std::make_unique<HexWriteCommandHandler>());
  handlers.push_back(std::make_unique<HexSearchCommandHandler>());

  // Palette commands (supported in browser)
  handlers.push_back(std::make_unique<PaletteGetColorsCommandHandler>());
  handlers.push_back(std::make_unique<PaletteSetColorCommandHandler>());
  handlers.push_back(std::make_unique<PaletteAnalyzeCommandHandler>());

  // Dungeon commands
  handlers.push_back(std::make_unique<DungeonListSpritesCommandHandler>());
  handlers.push_back(std::make_unique<DungeonDescribeRoomCommandHandler>());
  handlers.push_back(std::make_unique<DungeonListChestsCommandHandler>());
  handlers.push_back(std::make_unique<DungeonGetEntranceCommandHandler>());
  handlers.push_back(std::make_unique<DungeonExportRoomCommandHandler>());
  handlers.push_back(std::make_unique<DungeonListObjectsCommandHandler>());
  handlers.push_back(std::make_unique<DungeonObjectExtentsCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonListCustomCollisionCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonExportCustomCollisionJsonCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonImportCustomCollisionJsonCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonExportWaterFillJsonCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonImportWaterFillJsonCommandHandler>());
  handlers.push_back(std::make_unique<DungeonGetRoomTilesCommandHandler>());
  handlers.push_back(std::make_unique<DungeonSetRoomPropertyCommandHandler>());
  // Read-only palette resolution is safe in the browser terminal. The
  // mutating setter is intentionally omitted because Emscripten cannot
  // guarantee durable IDBFS synchronization after an in-session save.
  handlers.push_back(std::make_unique<DungeonGetPaletteCommandHandler>());
  handlers.push_back(std::make_unique<DungeonMinecartAuditCommandHandler>());
  handlers.push_back(std::make_unique<DungeonMinecartMapCommandHandler>());
  handlers.push_back(std::make_unique<DungeonMinecartRouteCommandHandler>());
  handlers.push_back(std::make_unique<DungeonPathAuditCommandHandler>());
  handlers.push_back(std::make_unique<DungeonDesignAuditCommandHandler>());
  handlers.push_back(std::make_unique<DungeonFunScoreCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonListExpandedObjectsCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonListExpandedDoorsCommandHandler>());

  // Overworld commands
  handlers.push_back(std::make_unique<OverworldGetTileCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldInspectSpecialEntrancesCommandHandler>());
  handlers.push_back(std::make_unique<OverworldSetTileCommandHandler>());
  handlers.push_back(std::make_unique<OverworldSetTilesCommandHandler>());
  handlers.push_back(std::make_unique<OverworldSetMosaicCommandHandler>());
  handlers.push_back(std::make_unique<OverworldSetGfxSlotCommandHandler>());
  handlers.push_back(std::make_unique<OverworldSetAreaPaletteCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldSetAreaPropertiesCommandHandler>());
  handlers.push_back(std::make_unique<OverworldSetEntranceCommandHandler>());
  handlers.push_back(std::make_unique<OverworldSetExitCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldSetPaletteGroupCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldSetPaletteColorCommandHandler>());
  handlers.push_back(std::make_unique<OverworldFindTileCommandHandler>());
  handlers.push_back(std::make_unique<OverworldDescribeMapCommandHandler>());
  handlers.push_back(std::make_unique<OverworldListWarpsCommandHandler>());
  handlers.push_back(std::make_unique<OverworldListSpritesCommandHandler>());
  handlers.push_back(std::make_unique<OverworldListItemsCommandHandler>());
  handlers.push_back(std::make_unique<OverworldGetEntranceCommandHandler>());
  handlers.push_back(std::make_unique<OverworldTileStatsCommandHandler>());
  handlers.push_back(std::make_unique<OverworldExportGraphCommandHandler>());

  // Resource commands
  handlers.push_back(std::make_unique<ResourceListCommandHandler>());
  handlers.push_back(std::make_unique<ResourceSearchCommandHandler>());

  // ROM commands
  handlers.push_back(std::make_unique<RomInfoCommandHandler>());
  handlers.push_back(std::make_unique<RomValidateCommandHandler>());
  handlers.push_back(std::make_unique<RomDiffCommandHandler>());

  return handlers;
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
