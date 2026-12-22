#include "cli/handlers/command_handlers.h"

#include <memory>

#include "cli/handlers/game/annotation_commands.h"
#include "cli/handlers/game/atlas_commands.h"
#include "cli/handlers/game/dialogue_commands.h"
#include "cli/handlers/game/dungeon_abyss_gbc_commands.h"
#include "cli/handlers/game/dungeon_action_review.h"
#include "cli/handlers/game/dungeon_census_commands.h"
#include "cli/handlers/game/dungeon_collision_commands.h"
#include "cli/handlers/game/dungeon_commands.h"
#include "cli/handlers/game/dungeon_compose_walls.h"
#include "cli/handlers/game/dungeon_design_audit_commands.h"
#include "cli/handlers/game/dungeon_door_stamp_audit_commands.h"
#include "cli/handlers/game/dungeon_edit_commands.h"
#include "cli/handlers/game/dungeon_expanded_commands.h"
#include "cli/handlers/game/dungeon_find_commands.h"
#include "cli/handlers/game/dungeon_fun_metrics_commands.h"
#include "cli/handlers/game/dungeon_graph_commands.h"
#include "cli/handlers/game/dungeon_group_commands.h"
#include "cli/handlers/game/dungeon_map_commands.h"
#include "cli/handlers/game/dungeon_render_commands.h"
#include "cli/handlers/game/dungeon_room_diff_commands.h"
#include "cli/handlers/game/dungeon_room_patterns.h"
#include "cli/handlers/game/dungeon_room_states_commands.h"
#include "cli/handlers/game/dungeon_sprite_audits.h"
#include "cli/handlers/game/dungeon_stream_plan_commands.h"
#include "cli/handlers/game/dungeon_tile8_catalog.h"
#include "cli/handlers/game/dungeon_tile_type_commands.h"
#include "cli/handlers/game/dungeon_wall_profile_commands.h"
#include "cli/handlers/game/gameplay_regression.h"
#include "cli/handlers/game/message_commands.h"
#include "cli/handlers/game/minecart_commands.h"
#include "cli/handlers/game/music_commands.h"
#include "cli/handlers/game/oracle_alloc_commands.h"
#include "cli/handlers/game/oracle_doctor_commands.h"
#include "cli/handlers/game/oracle_menu_commands.h"
#include "cli/handlers/game/oracle_smoke_check_commands.h"
#include "cli/handlers/game/overworld_area_split_commands.h"
#include "cli/handlers/game/overworld_board_commands.h"
#include "cli/handlers/game/overworld_commands.h"
#include "cli/handlers/game/overworld_copy_writer_commands.h"
#include "cli/handlers/game/overworld_expanded_table_audit_commands.h"
#include "cli/handlers/game/overworld_graph_commands.h"
#include "cli/handlers/game/overworld_map_diff_commands.h"
#include "cli/handlers/game/overworld_overlap_commands.h"
#include "cli/handlers/game/overworld_preview_pack_commands.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "cli/handlers/game/overworld_scratch_commands.h"
#include "cli/handlers/game/overworld_sprite_edit_commands.h"
#include "cli/handlers/game/overworld_structure_audits.h"
#include "cli/handlers/game/overworld_tile16_catalog_commands.h"
#include "cli/handlers/game/overworld_tile16_inventory_commands.h"
#include "cli/handlers/game/overworld_tile16_refs.h"
#include "cli/handlers/game/overworld_tile16_reuse_audit.h"
#include "cli/handlers/game/overworld_tile_catalog_commands.h"
#include "cli/handlers/game/overworld_tile_reference.h"
#include "cli/handlers/game/overworld_walk_commands.h"
#include "cli/handlers/game/playtest_report_commands.h"
#include "cli/handlers/game/progression_commands.h"
#include "cli/handlers/game/sprite_frame_ownership.h"
#include "cli/handlers/game/sprite_render_commands.h"
#include "cli/handlers/game/terrain_catalog_commands.h"
#include "cli/handlers/graphics/game_primitive_commands.h"
#include "cli/handlers/graphics/gfx_catalog_search.h"
#include "cli/handlers/graphics/gfx_sheet_inventory_commands.h"
#include "cli/handlers/graphics/gfx_sheet_png_commands.h"
#include "cli/handlers/graphics/gfx_sheet_window_commands.h"
#include "cli/handlers/graphics/gfx_source_import_commands.h"
#include "cli/handlers/graphics/gfx_tilemap_render_command.h"
#include "cli/handlers/graphics/graphics_context_commands.h"
#include "cli/handlers/graphics/hex_commands.h"
#include "cli/handlers/graphics/kit_page_import_commands.h"
#include "cli/handlers/graphics/palette_commands.h"
#include "cli/handlers/graphics/sprite_commands.h"
#include "cli/handlers/mesen_handlers.h"
#include "cli/handlers/rom/project_bundle_archive_commands.h"
#include "cli/handlers/rom/project_bundle_verify_commands.h"
#include "cli/handlers/rom/project_commands.h"
#include "cli/handlers/rom/project_plan_commands.h"
#include "cli/handlers/rom/proposal_preview_commands.h"
#include "cli/handlers/rom/review_proposal_commands.h"
#include "cli/handlers/rom/rom_commands.h"
#include "cli/handlers/tools/dungeon_doctor_commands.h"
#include "cli/handlers/tools/dungeon_object_validate_commands.h"
#ifdef YAZE_WITH_GRPC
#include "cli/handlers/tools/emulator_commands.h"
#endif
#include "cli/handlers/tools/graphics_doctor_commands.h"
#include "cli/handlers/tools/gui_commands.h"
#include "cli/handlers/tools/hex_inspector_commands.h"
#include "cli/handlers/tools/message_doctor_commands.h"
#include "cli/handlers/tools/overworld_allocation_commands.h"
#include "cli/handlers/tools/overworld_doctor_commands.h"
#include "cli/handlers/tools/overworld_exit_camera_audit_commands.h"
#include "cli/handlers/tools/overworld_grouping_preflight_commands.h"
#include "cli/handlers/tools/overworld_validate_commands.h"
#include "cli/handlers/tools/resource_commands.h"
#include "cli/handlers/tools/rom_compare_commands.h"
#include "cli/handlers/tools/rom_doctor_commands.h"
#include "cli/handlers/tools/sprite_doctor_commands.h"
#include "cli/handlers/tools/test_cli_commands.h"
#include "cli/handlers/tools/test_helpers_commands.h"

namespace yaze {
namespace cli {
namespace handlers {

std::vector<std::unique_ptr<resources::CommandHandler>>
CreateCliCommandHandlers() {
  std::vector<std::unique_ptr<resources::CommandHandler>> handlers;

  // Graphics commands
  handlers.push_back(std::make_unique<HexReadCommandHandler>());
  handlers.push_back(std::make_unique<HexWriteCommandHandler>());
  handlers.push_back(std::make_unique<HexSearchCommandHandler>());

  // Palette commands
  handlers.push_back(std::make_unique<PaletteGetColorsCommandHandler>());
  handlers.push_back(std::make_unique<PaletteSetColorCommandHandler>());
  handlers.push_back(std::make_unique<PaletteAnalyzeCommandHandler>());

  // Sprite commands
  handlers.push_back(std::make_unique<SpriteListCommandHandler>());
  handlers.push_back(std::make_unique<SpritePropertiesCommandHandler>());
  handlers.push_back(std::make_unique<SpritePaletteCommandHandler>());

  // Music commands
  handlers.push_back(std::make_unique<MusicListCommandHandler>());
  handlers.push_back(std::make_unique<MusicInfoCommandHandler>());
  handlers.push_back(std::make_unique<MusicTracksCommandHandler>());

  // Oracle menu tooling
  handlers.push_back(std::make_unique<OracleAllocStatusCommandHandler>());
  handlers.push_back(std::make_unique<OracleAllocNextCommandHandler>());
  handlers.push_back(std::make_unique<OracleMenuIndexCommandHandler>());
  handlers.push_back(std::make_unique<OracleMenuSetOffsetCommandHandler>());
  handlers.push_back(std::make_unique<OracleMenuValidateCommandHandler>());
  handlers.push_back(std::make_unique<DungeonOraclePreflightCommandHandler>());
  handlers.push_back(std::make_unique<OracleSmokeCheckCommandHandler>());

  // Dialogue commands
  handlers.push_back(std::make_unique<DialogueListCommandHandler>());
  handlers.push_back(std::make_unique<DialogueReadCommandHandler>());
  handlers.push_back(std::make_unique<DialogueSearchCommandHandler>());

  // Message commands
  handlers.push_back(std::make_unique<MessageListCommandHandler>());
  handlers.push_back(std::make_unique<MessageReadCommandHandler>());
  handlers.push_back(std::make_unique<MessageSearchCommandHandler>());
  handlers.push_back(std::make_unique<MessageEncodeCommandHandler>());
  handlers.push_back(std::make_unique<MessageDecodeCommandHandler>());
  handlers.push_back(std::make_unique<MessageImportOrgCommandHandler>());
  handlers.push_back(std::make_unique<MessageExportOrgCommandHandler>());
  handlers.push_back(std::make_unique<MessageExportBundleCommandHandler>());
  handlers.push_back(std::make_unique<MessageImportBundleCommandHandler>());
  handlers.push_back(std::make_unique<MessageWriteCommandHandler>());
  handlers.push_back(std::make_unique<MessageExportBinCommandHandler>());
  handlers.push_back(std::make_unique<MessageExportAsmCommandHandler>());
  handlers.push_back(std::make_unique<MessageSourceSyncCommandHandler>());

  // Project bundle management
  handlers.push_back(std::make_unique<ProjectBundleVerifyCommandHandler>());
  handlers.push_back(std::make_unique<ProjectAdoptRomCommandHandler>());
  handlers.push_back(
      std::make_unique<ProjectAdoptNativeOverworldCommandHandler>());
  handlers.push_back(std::make_unique<ProjectBundlePackCommandHandler>());
  handlers.push_back(std::make_unique<ProjectBundleUnpackCommandHandler>());

  // Project plan, review boards, and proposals
  handlers.push_back(std::make_unique<PlanReadCommandHandler>());
  handlers.push_back(std::make_unique<PlanAgentApplyCommandHandler>());
  handlers.push_back(std::make_unique<PlanStatusCommandHandler>());
  handlers.push_back(std::make_unique<PlanQueueCommandHandler>());
  handlers.push_back(std::make_unique<PlanDecisionsCommandHandler>());
  handlers.push_back(std::make_unique<PlanRouteCommandHandler>());
  handlers.push_back(std::make_unique<PlanValidateCommandHandler>());
  handlers.push_back(std::make_unique<ReviewListCommandHandler>());
  handlers.push_back(std::make_unique<ReviewShowCommandHandler>());
  handlers.push_back(std::make_unique<EditorRoomReadCommandHandler>());
  handlers.push_back(std::make_unique<ReviewCollectCommandHandler>());
  handlers.push_back(std::make_unique<ProposalListCommandHandler>());
  handlers.push_back(std::make_unique<ProposalOfferCommandHandler>());
  handlers.push_back(std::make_unique<ProposalStateCommandHandler>());
  handlers.push_back(std::make_unique<ProposalPreviewCommandHandler>());

  // ROM commands
  handlers.push_back(std::make_unique<RomReadCommandHandler>());
  handlers.push_back(std::make_unique<RomWriteCommandHandler>());
  handlers.push_back(std::make_unique<RomInfoCommandHandler>());
  handlers.push_back(std::make_unique<RomValidateCommandHandler>());
  handlers.push_back(std::make_unique<RomDiffCommandHandler>());
  handlers.push_back(std::make_unique<RomGenerateGoldenCommandHandler>());
  handlers.push_back(std::make_unique<RomResolveAddressCommandHandler>());
  handlers.push_back(std::make_unique<RomFindSymbolCommandHandler>());

  // Resource inspection tools
  handlers.push_back(std::make_unique<ResourceListCommandHandler>());
  handlers.push_back(std::make_unique<ResourceSearchCommandHandler>());

  // Dungeon inspection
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
  handlers.push_back(std::make_unique<DungeonTileTypesCommandHandler>());
  handlers.push_back(std::make_unique<DungeonSetRoomPropertyCommandHandler>());
  handlers.push_back(std::make_unique<DungeonRoomHeaderCommandHandler>());
  handlers.push_back(std::make_unique<DungeonFindCommandHandler>());
  handlers.push_back(std::make_unique<DungeonRoomDiffCommandHandler>());
  handlers.push_back(std::make_unique<DungeonListEntrancesCommandHandler>());
  handlers.push_back(std::make_unique<DungeonKeyBalanceCommandHandler>());
  handlers.push_back(std::make_unique<ProgressionAuditCommandHandler>());
  handlers.push_back(std::make_unique<DungeonEncounterCensusCommandHandler>());
  handlers.push_back(std::make_unique<SpriteSheetCatalogCommandHandler>());
  handlers.push_back(std::make_unique<DungeonSpriteLoadAuditCommandHandler>());
  handlers.push_back(std::make_unique<SpritesetSlotCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldSpriteLoadAuditCommandHandler>());
  handlers.push_back(std::make_unique<DungeonGraphCommandHandler>());
  handlers.push_back(std::make_unique<DungeonRoomGraphCommandHandler>());
  handlers.push_back(std::make_unique<DungeonRoomCensusCommandHandler>());
  handlers.push_back(std::make_unique<AtlasRenderCommandHandler>());
  handlers.push_back(std::make_unique<PlaytestReportCommandHandler>());
  handlers.push_back(std::make_unique<GameplayRegressionCommandHandler>());
  handlers.push_back(std::make_unique<DungeonGroupCommandHandler>());
  handlers.push_back(std::make_unique<DungeonMapCommandHandler>());
  handlers.push_back(std::make_unique<DungeonPauseMapExportCommandHandler>());
  handlers.push_back(std::make_unique<DungeonPauseMapApplyCommandHandler>());
  handlers.push_back(std::make_unique<DungeonMinecartAuditCommandHandler>());
  handlers.push_back(std::make_unique<DungeonMinecartMapCommandHandler>());
  handlers.push_back(std::make_unique<DungeonMinecartRouteCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonMinecartAttachDockCommandHandler>());
  handlers.push_back(std::make_unique<DungeonMinecartDrawRailCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonMinecartLinkSwitchCommandHandler>());
  handlers.push_back(std::make_unique<DungeonPathAuditCommandHandler>());
  handlers.push_back(std::make_unique<DungeonDesignAuditCommandHandler>());
  handlers.push_back(std::make_unique<DungeonDoorStampAuditCommandHandler>());
  handlers.push_back(std::make_unique<DungeonFunScoreCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonListExpandedObjectsCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonListExpandedDoorsCommandHandler>());
  handlers.push_back(std::make_unique<DungeonRenderCommandHandler>());
  handlers.push_back(std::make_unique<DungeonActionReviewCommandHandler>());
  handlers.push_back(std::make_unique<DungeonTile8CatalogCommandHandler>());
  handlers.push_back(std::make_unique<DungeonRoomStatesCommandHandler>());
  handlers.push_back(std::make_unique<DungeonRoomStatesDeriveCommandHandler>());
  handlers.push_back(std::make_unique<AnnotationListCommandHandler>());
  handlers.push_back(std::make_unique<AnnotationReplyCommandHandler>());
  handlers.push_back(std::make_unique<DungeonAbyssStyleCommandHandler>());
  handlers.push_back(std::make_unique<DungeonApplyObjectPlanCommandHandler>());
  handlers.push_back(std::make_unique<DungeonPitPlatformCommandHandler>());
  handlers.push_back(std::make_unique<DungeonWallProfileCommandHandler>());
  handlers.push_back(std::make_unique<DungeonComposeWalls>());
  handlers.push_back(std::make_unique<DungeonRoomPatterns>());
  handlers.push_back(std::make_unique<DungeonStreamPlanCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonGenerateTrackCollisionCommandHandler>());
  handlers.push_back(std::make_unique<DungeonSetTrackCellCommandHandler>());
  handlers.push_back(std::make_unique<EntranceInfoCommandHandler>());
  handlers.push_back(std::make_unique<DungeonDiscoverCommandHandler>());

  // Dungeon editing (write commands)
  handlers.push_back(std::make_unique<DungeonPlaceSpriteCommandHandler>());
  handlers.push_back(std::make_unique<DungeonRemoveSpriteCommandHandler>());
  handlers.push_back(std::make_unique<DungeonMoveSpriteCommandHandler>());
  handlers.push_back(std::make_unique<DungeonCreateRoomHeaderCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonImportRoomObjectsCommandHandler>());
  handlers.push_back(std::make_unique<DungeonPlaceObjectCommandHandler>());
  handlers.push_back(std::make_unique<DungeonRemoveObjectCommandHandler>());
  handlers.push_back(std::make_unique<DungeonSetChestItemCommandHandler>());
  handlers.push_back(std::make_unique<DungeonPruneChestRowsCommandHandler>());
  handlers.push_back(std::make_unique<DungeonGetPaletteCommandHandler>());
  handlers.push_back(std::make_unique<DungeonSetPaletteColorCommandHandler>());
  handlers.push_back(std::make_unique<DungeonSetDoorTypeCommandHandler>());
  handlers.push_back(std::make_unique<DungeonRemoveDoorCommandHandler>());
  handlers.push_back(std::make_unique<DungeonPlaceDoorCommandHandler>());
  handlers.push_back(
      std::make_unique<DungeonWriteCompiledRoomDoorsCommandHandler>());
  handlers.push_back(std::make_unique<DungeonListPotItemsCommandHandler>());
  handlers.push_back(std::make_unique<DungeonSetPotItemCommandHandler>());
  handlers.push_back(std::make_unique<DungeonAppendPotItemCommandHandler>());
  handlers.push_back(std::make_unique<DungeonSetCollisionTileCommandHandler>());
  handlers.push_back(std::make_unique<DungeonSetEntranceCommandHandler>());
  handlers.push_back(std::make_unique<DungeonMoveTorchCommandHandler>());
  handlers.push_back(std::make_unique<DungeonPlaceTorchCommandHandler>());

  handlers.push_back(std::make_unique<OverworldTerrainCatalogCommandHandler>());

  // Overworld inspection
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
  handlers.push_back(std::make_unique<OverworldImportMapsCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldApplyEndpointPlanCommandHandler>());
  handlers.push_back(std::make_unique<OverworldSplitLargeAreaCommandHandler>());
  handlers.push_back(std::make_unique<OverworldFindTileCommandHandler>());
  handlers.push_back(std::make_unique<OverworldDescribeMapCommandHandler>());
  handlers.push_back(std::make_unique<OverworldMapDiffCommandHandler>());
  handlers.push_back(std::make_unique<OverworldListWarpsCommandHandler>());
  handlers.push_back(std::make_unique<OverworldListSpritesCommandHandler>());
  handlers.push_back(std::make_unique<OverworldListItemsCommandHandler>());
  handlers.push_back(std::make_unique<OverworldGetEntranceCommandHandler>());
  handlers.push_back(std::make_unique<OverworldTileStatsCommandHandler>());
  handlers.push_back(std::make_unique<OverworldTile16RefsCommandHandler>());
  handlers.push_back(std::make_unique<OverworldTile16StatsCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldTile16WorkspaceCommandHandler>());
  handlers.push_back(std::make_unique<OverworldTile16SwapCommandHandler>());
  handlers.push_back(std::make_unique<OverworldTile16CatalogCommandHandler>());
  handlers.push_back(std::make_unique<OverworldScratchListCommandHandler>());
  handlers.push_back(std::make_unique<OverworldScratchImportCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldScratchValidateCommandHandler>());
  handlers.push_back(std::make_unique<OverworldScratchRenderCommandHandler>());
  handlers.push_back(std::make_unique<OverworldTileCatalogCommandHandler>());
  handlers.push_back(std::make_unique<OverworldTileConnectCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldTile16ReuseAuditCommandHandler>());
  handlers.push_back(std::make_unique<OverworldLyraTableAuditCommandHandler>());
  handlers.push_back(std::make_unique<OverworldSkyCliffRimCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldWaterfallAnatomyCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldWaterEdgeSilhouetteCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldSheetContextLeakCommandHandler>());
  handlers.push_back(std::make_unique<OverworldPlacementAuditCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldTileReferenceInspectCommandHandler>());
  handlers.push_back(std::make_unique<OverworldExportGraphCommandHandler>());
  handlers.push_back(std::make_unique<OverworldRenderCommandHandler>());
  handlers.push_back(std::make_unique<SpriteRenderCommandHandler>());
  handlers.push_back(std::make_unique<SpriteFrameOwnershipCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldExportNativeSourceCommandHandler>());
  handlers.push_back(std::make_unique<OverworldInitPageTile16CommandHandler>());
  handlers.push_back(std::make_unique<LyraVerifyProjectCommandHandler>());
  handlers.push_back(std::make_unique<LyraInspectProjectCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldPlanNativeImportCommandHandler>());
  handlers.push_back(std::make_unique<OverworldTile16RemapCommandHandler>());
  handlers.push_back(std::make_unique<OverworldTile16DefineCommandHandler>());
  handlers.push_back(std::make_unique<OverworldOverlayGridCommandHandler>());
  handlers.push_back(std::make_unique<OverworldWalkCommandHandler>());
  handlers.push_back(std::make_unique<OverworldOverlapCommandHandler>());
  handlers.push_back(std::make_unique<OverworldBoardCommandHandler>());
  handlers.push_back(std::make_unique<LyraCrcCheckCommandHandler>());
  handlers.push_back(std::make_unique<LyraCrcRefreshCommandHandler>());

  // Overworld editing (dry-run by default; --write commits)
  handlers.push_back(std::make_unique<OverworldAddSpriteCommandHandler>());
  handlers.push_back(std::make_unique<OverworldMoveSpriteCommandHandler>());
  handlers.push_back(std::make_unique<OverworldRemoveSpriteCommandHandler>());
  handlers.push_back(std::make_unique<OverworldAddItemCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldPreviewPackExportCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldPreviewPackEditCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldPreviewPackImportFormationCommandHandler>());
  handlers.push_back(std::make_unique<KitPageImportCommandHandler>());
  handlers.push_back(std::make_unique<GfxSourceImportCommandHandler>());

  // GUI automation tools
  handlers.push_back(std::make_unique<GuiPlaceTileCommandHandler>());
  handlers.push_back(std::make_unique<GuiClickCommandHandler>());
  handlers.push_back(std::make_unique<GuiTypeCommandHandler>());
  handlers.push_back(std::make_unique<GuiWaitCommandHandler>());
  handlers.push_back(std::make_unique<GuiAssertCommandHandler>());
  handlers.push_back(std::make_unique<GuiDiscoverToolCommandHandler>());
  handlers.push_back(std::make_unique<GuiScreenshotCommandHandler>());

  // Emulator & debugger commands
#ifdef YAZE_WITH_GRPC
  handlers.push_back(std::make_unique<EmulatorStepCommandHandler>());
  handlers.push_back(std::make_unique<EmulatorRunCommandHandler>());
  handlers.push_back(std::make_unique<EmulatorPauseCommandHandler>());
  handlers.push_back(std::make_unique<EmulatorResetCommandHandler>());
  handlers.push_back(std::make_unique<EmulatorGetStateCommandHandler>());
  handlers.push_back(std::make_unique<EmulatorSetBreakpointCommandHandler>());
  handlers.push_back(std::make_unique<EmulatorClearBreakpointCommandHandler>());
  handlers.push_back(std::make_unique<EmulatorListBreakpointsCommandHandler>());
  handlers.push_back(std::make_unique<EmulatorReadMemoryCommandHandler>());
  handlers.push_back(std::make_unique<EmulatorWriteMemoryCommandHandler>());
  handlers.push_back(std::make_unique<EmulatorGetRegistersCommandHandler>());
  handlers.push_back(std::make_unique<EmulatorGetMetricsCommandHandler>());
#endif

  // Mesen2 command handlers (socket-based)
  for (auto& handler : CreateMesenCommandHandlers()) {
    handlers.push_back(std::move(handler));
  }

  // Test helper tools
  handlers.push_back(std::make_unique<ToolsListCommandHandler>());
  handlers.push_back(std::make_unique<ToolsHarnessStateCommandHandler>());
  handlers.push_back(std::make_unique<ToolsExtractValuesCommandHandler>());
  handlers.push_back(std::make_unique<ToolsExtractGoldenCommandHandler>());
  handlers.push_back(std::make_unique<ToolsPatchV3CommandHandler>());

  // Hex Inspector
  handlers.push_back(std::make_unique<HexDumpCommandHandler>());
  handlers.push_back(std::make_unique<HexCompareCommandHandler>());
  handlers.push_back(std::make_unique<HexAnnotateCommandHandler>());

  // Test CLI commands
  handlers.push_back(std::make_unique<TestListCommandHandler>());
  handlers.push_back(std::make_unique<TestRunCommandHandler>());
  handlers.push_back(std::make_unique<TestStatusCommandHandler>());

  // Validation and repair tools (doctor suite)
  handlers.push_back(std::make_unique<OverworldValidateCommandHandler>());
  handlers.push_back(std::make_unique<OverworldDoctorCommandHandler>());
  handlers.push_back(std::make_unique<OverworldAllocationCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldExitCameraAuditCommandHandler>());
  handlers.push_back(
      std::make_unique<OverworldGroupingPreflightCommandHandler>());
  handlers.push_back(std::make_unique<DungeonDoctorCommandHandler>());
  handlers.push_back(std::make_unique<DungeonObjectValidateCommandHandler>());
  handlers.push_back(std::make_unique<RomDoctorCommandHandler>());
  handlers.push_back(std::make_unique<MessageDoctorCommandHandler>());
  handlers.push_back(std::make_unique<OracleDoctorCommandHandler>());
  handlers.push_back(std::make_unique<SpriteDoctorCommandHandler>());
  handlers.push_back(std::make_unique<GraphicsDoctorCommandHandler>());
  handlers.push_back(std::make_unique<GfxCatalogSearchCommandHandler>());
  handlers.push_back(std::make_unique<GfxCatalogPlaceCommandHandler>());
  handlers.push_back(std::make_unique<GfxSheetInventoryCommandHandler>());
  handlers.push_back(std::make_unique<GfxSheetWorkspaceCommandHandler>());
  handlers.push_back(std::make_unique<GamePrimitiveCommandHandler>());
  handlers.push_back(std::make_unique<GfxSheetWindowUpgradeCommandHandler>());
  handlers.push_back(std::make_unique<GfxSheetWindowSetWorldCommandHandler>());
  handlers.push_back(std::make_unique<GraphicsContextCommandHandler>());
  handlers.push_back(std::make_unique<GfxExportCommandHandler>());
  handlers.push_back(std::make_unique<GfxImportCommandHandler>());
  handlers.push_back(std::make_unique<GfxSheetSourceImportCommandHandler>());
  handlers.push_back(std::make_unique<GfxRoomExportCommandHandler>());
  handlers.push_back(std::make_unique<GfxRoomImportCommandHandler>());
  handlers.push_back(std::make_unique<GfxCopyCharsCommandHandler>());
  handlers.push_back(std::make_unique<GfxTilemapRenderCommandHandler>());
  handlers.push_back(std::make_unique<RomCompareCommandHandler>());

  return handlers;
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
