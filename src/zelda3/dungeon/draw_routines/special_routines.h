#ifndef YAZE_ZELDA3_DUNGEON_DRAW_ROUTINES_SPECIAL_ROUTINES_H
#define YAZE_ZELDA3_DUNGEON_DRAW_ROUTINES_SPECIAL_ROUTINES_H

#include "draw_routine_types.h"

namespace yaze {
namespace zelda3 {
namespace draw_routines {

/**
 * @brief Draw a small chest with open/closed state support
 *
 * USDASM: RoomDraw_Chest (F99) selects between two 2x2 blocks;
 * RoomDraw_OpenChest (F9A) draws its fixed open 2x2 block. The registry also
 * preserves its legacy subtype-1 4x4 family; subtype-3 big chests use the
 * separate 4x3 routine.
 *
 * @param ctx Draw context containing object, tiles, state, and target buffer
 * @param chest_index Index of this chest in the room (0-based)
 */
void DrawChest(const DrawContext& ctx, int chest_index);

/**
 * @brief Draw nothing - represents invisible logic objects or placeholders
 *
 * Pattern: Logic/invisible objects that have no visual representation
 * ASM: RoomDraw_Nothing_A ($0190F2), RoomDraw_Nothing_B ($01932E), etc.
 * These routines typically just RTS (return from subroutine).
 *
 * @param ctx Draw context containing object information
 */
void DrawNothing(const DrawContext& ctx);

/**
 * @brief Custom draw routine for special objects
 *
 * Pattern: Custom draw routine (objects 0x31-0x32)
 * For now, falls back to simple 1x1 tile placement.
 *
 * @param ctx Draw context containing object, tiles, and target buffer
 */
void CustomDraw(const DrawContext& ctx);

/**
 * @brief Draw door switcher object with state-based graphics
 *
 * Pattern: Door switcher (object 0x35)
 * Special door logic that checks dungeon state to decide which graphic to use.
 * Uses active tile (2nd tile) if door switch is active, otherwise uses default.
 *
 * @param ctx Draw context containing object, tiles, state, and target buffer
 */
void DrawDoorSwitcherer(const DrawContext& ctx);

/**
 * @brief Draw one Somaria path tile at the object anchor
 *
 * Pattern: ASM objects 0x203-0x20C, 0x20E, and 0x20F (decoded by yaze as
 * 0xF83-0xF8C, 0xF8E, and 0xF8F). Each object-data pointer selects one tile
 * word, and RoomDraw_SomariaLine writes that word once. Size bits do not
 * extend an individual path piece.
 *
 * @param ctx Draw context containing object, tiles, and target buffer
 */
void DrawSomariaLine(const DrawContext& ctx);

/**
 * @brief Draw a generic 2x2 water-face helper pattern.
 *
 * Used as a compact fallback shape in shared corner routines.
 * The stateful Type-3 water-face variants (routines 94-96) are implemented in
 * DrawEmptyWaterFace / DrawSpittingWaterFace / DrawDrenchingWaterFace.
 *
 * @param ctx Draw context containing object, tiles, and target buffer
 */
void DrawWaterFace(const DrawContext& ctx);

/**
 * @brief Draw large canvas object with arbitrary dimensions
 *
 * Generic large object drawer for custom-sized objects.
 * Draws tiles in row-major order (left-to-right, top-to-bottom).
 *
 * @param ctx Draw context containing object, tiles, and target buffer
 * @param width Width in tiles
 * @param height Height in tiles
 */
void DrawLargeCanvasObject(const DrawContext& ctx, int width, int height);

/**
 * @brief Draw a 4x5 bed pattern (row-major)
 *
 * ASM: RoomDraw_Bed4x5 ($019AEE)
 */
void DrawBed4x5(const DrawContext& ctx);

/**
 * @brief Draw a 6x3 pattern via RoomDraw_1x3N_rightwards semantics
 *
 * ASM: RoomDraw_DrawRightwards3x6 ($019B50)
 */
void DrawRightwards3x6(const DrawContext& ctx);

/**
 * @brief Draw utility 6x3 pattern via RoomDraw_1x3N_rightwards
 *
 * ASM: RoomDraw_Utility6x3 ($019A0C)
 */
void DrawUtility6x3(const DrawContext& ctx);

/**
 * @brief Draw fixed 8x3 big wall decor in column-major order
 *
 * ASM: RoomDraw_BigWallDecor ($019A06)
 */
void DrawBigWallDecor(const DrawContext& ctx);

/**
 * @brief Draw a fixed 4x2 table bowl in row-major order
 *
 * ASM: RoomDraw_TableBowl ($019D6C -> RoomDraw_WaterHoldingObject)
 */
void DrawTableBowl(const DrawContext& ctx);

/**
 * @brief Draw the fixed 6x8 smithy furnace in row-major order
 *
 * ASM: RoomDraw_SmithyFurnace ($019A66 -> RoomDraw_SomeBigDecors)
 */
void DrawSmithyFurnace(const DrawContext& ctx);

/**
 * @brief Draw the fixed 4x4 big gray rock as two column-major 4x2 bands
 *
 * ASM: RoomDraw_BigGrayRock ($01B310 -> DrawBigGraySegment)
 */
void DrawBigGrayRock(const DrawContext& ctx);

/**
 * @brief Draw the fixed 14x14 Agahnim altar with mirrored right half
 *
 * ASM: RoomDraw_AgahnimsAltar ($019E30)
 */
void DrawAgahnimsAltar(const DrawContext& ctx);

/**
 * @brief Draw the fixed 14x14 fortune teller room on BG1
 *
 * ASM: RoomDraw_FortuneTellerRoom ($01A095)
 */
void DrawFortuneTellerRoom(const DrawContext& ctx);

/**
 * @brief Draw the fixed 8x7 Magic Bat altar in column-major order
 *
 * ASM: subtype-2 object 0x13F, RoomDraw_MagicBatAltar ($019A12)
 */
void DrawMagicBatAltar(const DrawContext& ctx);

/**
 * @brief Draw utility 3x5 pattern (special row pattern)
 *
 * ASM: RoomDraw_Utility3x5 ($01A194)
 */
void DrawUtility3x5(const DrawContext& ctx);

/**
 * @brief Draw vertical Turtle Rock pipe (two stacked 4x3 sections)
 *
 * ASM: RoomDraw_VerticalTurtleRockPipe ($019A90)
 */
void DrawVerticalTurtleRockPipe(const DrawContext& ctx);

/**
 * @brief Draw horizontal Turtle Rock pipe (6x4)
 *
 * ASM: RoomDraw_HorizontalTurtleRockPipe ($019AA3)
 */
void DrawHorizontalTurtleRockPipe(const DrawContext& ctx);

/**
 * @brief Draw floor light beam composed of three 4x4 blocks
 *
 * ASM: RoomDraw_LightBeamOnFloor ($01A7B6)
 */
void DrawLightBeamOnFloor(const DrawContext& ctx);

/**
 * @brief Draw state-gated big floor light beam active variant (8x8 footprint)
 *
 * ASM: RoomDraw_BigLightBeamOnFloor ($01A7D3)
 */
void DrawBigLightBeamOnFloor(const DrawContext& ctx);

/**
 * @brief Draw unconditional floor light (8x8 footprint)
 *
 * ASM: RoomDraw_FloorLight ($01A7DC)
 */
void DrawFloorLight(const DrawContext& ctx);

/**
 * @brief Draw boss shell 4x4
 *
 * ASM: object group routed to RoomDraw_4x4
 */
void DrawBossShell4x4(const DrawContext& ctx);

/**
 * @brief Draw the fixed 5x2 grid of repeated 4x4 Vitreous goo stamps
 *
 * ASM: subtype-3 object 0x27B, RoomDraw_VitreousGooDamage ($01A809)
 */
void DrawVitreousGooDamage(const DrawContext& ctx);

/**
 * @brief Draw solid wall decor 3x4
 *
 * ASM: RoomDraw_SolidWallDecor3x4 ($0199EC)
 */
void DrawSolidWallDecor3x4(const DrawContext& ctx);

/**
 * @brief Draw archery game target door (two 3x3 sections)
 *
 * ASM: RoomDraw_ArcheryGameTargetDoor ($01A7A3)
 */
void DrawArcheryGameTargetDoor(const DrawContext& ctx);

/**
 * @brief Draw Ganon triforce floor decor (three 4x4 sections)
 *
 * ASM: RoomDraw_GanonTriforceFloorDecor ($01A7F0)
 */
void DrawGanonTriforceFloorDecor(const DrawContext& ctx);

/**
 * @brief Draw a single 2x2 block (column-major order)
 *
 * ASM: RoomDraw_Single2x2 ($019A8D -> RoomDraw_Downwards2x2)
 */
void DrawSingle2x2(const DrawContext& ctx);

/**
 * @brief Draw a single 3x2 block (row-major order)
 *
 * ASM: RoomDraw_ChestPlatformVerticalWall ($019BD9, bank_01.asm:5256-5275)
 */
void DrawSingle3x2(const DrawContext& ctx);

/**
 * @brief Draw a single 4x4 block (column-major order)
 *
 * ASM: RoomDraw_4x4 ($0197ED)
 */
void DrawSingle4x4(const DrawContext& ctx);

/**
 * @brief Draw a single 4x3 block (column-major order)
 *
 * ASM: RoomDraw_TableRock4x3 ($0199E6)
 */
void DrawSingle4x3(const DrawContext& ctx);

/**
 * @brief Draw the blue rupee floor pattern (5x8 bounds with gaps)
 *
 * ASM: RoomDraw_RupeeFloor ($019AA9)
 */
void DrawRupeeFloor(const DrawContext& ctx);

/**
 * @brief Draw an actual 4x4 tile8 pattern (column-major order)
 *
 * ASM: RoomDraw_4x4 ($0197ED)
 */
void DrawActual4x4(const DrawContext& ctx);

/**
 * @brief Draw waterfall object 0x47 pattern
 *
 * ASM: RoomDraw_Waterfall47 ($019466)
 */
void DrawWaterfall47(const DrawContext& ctx);

/**
 * @brief Draw waterfall object 0x48 pattern
 *
 * ASM: RoomDraw_Waterfall48 ($019488)
 */
void DrawWaterfall48(const DrawContext& ctx);

// ============================================================================
// SuperSquare Routines (Phase 4)
// ============================================================================

/**
 * @brief Draw 4x4 solid blocks in a super square grid
 *
 * ASM: RoomDraw_4x4BlocksIn4x4SuperSquare ($018B94)
 * Objects: 0xC0, 0xC2
 * Draws solid 4x4 blocks using a single tile, repeated in a grid pattern.
 *
 * @param ctx Draw context containing object, tiles, and target buffer
 */
void Draw4x4BlocksIn4x4SuperSquare(const DrawContext& ctx);

/**
 * @brief Draw 3x3 floor pattern in super square units
 *
 * ASM: RoomDraw_3x3FloorIn4x4SuperSquare ($018D8A)
 * Objects: 0xC3, 0xD7
 *
 * @param ctx Draw context containing object, tiles, and target buffer
 */
void Draw3x3FloorIn4x4SuperSquare(const DrawContext& ctx);

/**
 * @brief Draw 4x4 floor pattern in super square units
 *
 * ASM: RoomDraw_4x4FloorIn4x4SuperSquare ($018FA5)
 * Objects: 0xC5-0xCA, 0xD1-0xD2, 0xD9, 0xDF-0xE8
 * Most common floor pattern in dungeons.
 *
 * @param ctx Draw context containing object, tiles, and target buffer
 */
void Draw4x4FloorIn4x4SuperSquare(const DrawContext& ctx);

/**
 * @brief Draw single 4x4 floor pattern variant
 *
 * ASM: RoomDraw_4x4FloorOneIn4x4SuperSquare ($018FA2)
 * Object: 0xC4
 *
 * @param ctx Draw context containing object, tiles, and target buffer
 */
void Draw4x4FloorOneIn4x4SuperSquare(const DrawContext& ctx);

/**
 * @brief Draw two 4x4 floor pattern variant
 *
 * ASM: RoomDraw_4x4FloorTwoIn4x4SuperSquare ($018F9D)
 * Object: 0xDB
 *
 * @param ctx Draw context containing object, tiles, and target buffer
 */
void Draw4x4FloorTwoIn4x4SuperSquare(const DrawContext& ctx);

/**
 * @brief Draw 4x4 big hole pattern
 *
 * Object: 0xA4
 * Draws a 4x4 hole pattern that repeats based on size.
 *
 * @param ctx Draw context containing object, tiles, and target buffer
 */
void DrawBigHole4x4_1to16(const DrawContext& ctx);

/**
 * @brief Draw 2x2 spike pattern in super square units
 *
 * ASM: RoomDraw_Spike2x2In4x4SuperSquare ($019708)
 * Object: 0xDE
 *
 * @param ctx Draw context containing object, tiles, and target buffer
 */
void DrawSpike2x2In4x4SuperSquare(const DrawContext& ctx);

/**
 * @brief Draw 4x4 table rock pattern
 *
 * Object: 0xDD
 * Draws a 4x4 rock pattern that repeats horizontally.
 *
 * @param ctx Draw context containing object, tiles, and target buffer
 */
void DrawTableRock4x4_1to16(const DrawContext& ctx);

/**
 * @brief Draw water overlay 8x8 pattern
 *
 * ASM: RoomDraw_WaterOverlayA8x8_1to16 ($0195D6)
 * Objects: 0xD8, 0xDA
 * Semi-transparent water overlay.
 *
 * @param ctx Draw context containing object, tiles, and target buffer
 */
void DrawWaterOverlay8x8_1to16(const DrawContext& ctx);

// ============================================================================
// Stair Routines (matching assembly)
// ============================================================================

/**
 * @brief Draw inter-room fat stairs going up (Type 2 object 0x12D)
 *
 * ASM: RoomDraw_InterRoomFatStairsUp ($01A41B)
 * Registers stair position in game state $06B0.
 * Draws 4x4 stair pattern.
 *
 * @param ctx Draw context
 */
void DrawInterRoomFatStairsUp(const DrawContext& ctx);

/**
 * @brief Draw inter-room fat stairs going down A (Type 2 object 0x12E)
 *
 * ASM: RoomDraw_InterRoomFatStairsDownA ($01A458)
 * Registers stair position and draws 4x4 pattern.
 *
 * @param ctx Draw context
 */
void DrawInterRoomFatStairsDownA(const DrawContext& ctx);

/**
 * @brief Draw inter-room fat stairs going down B (Type 2 object 0x12F)
 *
 * ASM: RoomDraw_InterRoomFatStairsDownB ($01A486)
 *
 * @param ctx Draw context
 */
void DrawInterRoomFatStairsDownB(const DrawContext& ctx);

/**
 * @brief Draw spiral stairs (Type 2 objects 0x138-0x13B)
 *
 * ASM: RoomDraw_SpiralStairs* routines
 * Handles upper/lower variants for going up/down.
 *
 * @param ctx Draw context
 * @param going_up True if stairs go up, false if down
 * @param is_upper True if upper portion, false if lower
 */
void DrawSpiralStairs(const DrawContext& ctx, bool going_up, bool is_upper);

/**
 * @brief Draw auto stairs (Type 2/3 objects 0x130-0x133, 0x21B-0x21D, 0x233)
 *
 * ASM: RoomDraw_AutoStairs* routines
 * Multi-layer or merged layer variants.
 *
 * @param ctx Draw context
 */
void DrawAutoStairs(const DrawContext& ctx);

/**
 * @brief Draw straight inter-room stairs (Type 3 objects 0x21E-0x229)
 *
 * ASM: RoomDraw_StraightInterroomStairs* routines
 * North/South, Up/Down, Upper/Lower variants.
 *
 * @param ctx Draw context
 */
void DrawStraightInterRoomStairs(const DrawContext& ctx);

// ============================================================================
// Interactive Object Routines
// ============================================================================

/**
 * @brief Draw prison cell with bars (Type 3 objects 0x20D, 0x217)
 *
 * ASM: RoomDraw_PrisonCell ($019C44)
 * Draws a sparse 16x4 pattern on the current object-stream tilemap. Mirrored
 * side bars leave the two center columns open below the top row.
 *
 * @param ctx Draw context containing the target background and six tiles
 */
void DrawPrisonCell(const DrawContext& ctx);

/**
 * @brief Draw a closed big key lock (Yaze 0xF98 / ASM object 0x218)
 *
 * ASM: RoomDraw_BigKeyLock ($0198AE)
 * Draws the four obj1494 words as one column-major 2x2 block. ObjectDrawer
 * owns the shared chest/lock event-slot check; an opened lock emits no tiles.
 *
 * @param ctx Draw context
 */
void DrawBigKeyLock(const DrawContext& ctx);

/**
 * @brief Draw bombable floor (Type 3 object 0xFC7 / ASM object 0x247)
 *
 * ASM: RoomDraw_BombableFloor ($01:B3E1)
 * Draws one of two 4x4 states using the current room's floor-open preview.
 *
 * @param ctx Draw context
 */
void DrawBombableFloor(const DrawContext& ctx);

/**
 * @brief Draw the west-moving wall (Type 1 object 0xCD)
 *
 * ASM: RoomDraw_MovingWallWest ($01:9190). The low two size bits select the
 * horizontal fill count, the next two bits select the vertical direction
 * count, and an already-moved wall draws nothing.
 *
 * @param ctx Draw context
 */
void DrawMovingWallWest(const DrawContext& ctx);

/**
 * @brief Draw the east-moving wall (Type 1 object 0xCE)
 *
 * ASM: RoomDraw_MovingWallEast ($01:921C). Uses the same split size selectors
 * as the west wall and grows its horizontal fill to the right.
 *
 * @param ctx Draw context
 */
void DrawMovingWallEast(const DrawContext& ctx);

// ============================================================================
// Water Face Variants (based on room state)
// ============================================================================

/**
 * @brief Draw empty water face (Type 3 object 0x200)
 *
 * ASM: RoomDraw_EmptyWaterFace ($019D29)
 *
 * @param ctx Draw context
 */
void DrawEmptyWaterFace(const DrawContext& ctx);

/**
 * @brief Draw spitting water face (Type 3 object 0x201)
 *
 * ASM: RoomDraw_SpittingWaterFace ($019D64)
 *
 * @param ctx Draw context
 */
void DrawSpittingWaterFace(const DrawContext& ctx);

/**
 * @brief Draw drenching water face (Type 3 object 0x202)
 *
 * ASM: RoomDraw_DrenchingWaterFace ($019D83)
 *
 * @param ctx Draw context
 */
void DrawDrenchingWaterFace(const DrawContext& ctx);

// ============================================================================
// Chest Platform Multi-Part Routines
// ============================================================================

/**
 * @brief Draw closed chest platform (Type 1 object 0xC1)
 *
 * ASM: RoomDraw_ClosedChestPlatform ($018CC7)
 * Complex multi-part structure with horizontal wall, vertical walls, corners.
 *
 * @param ctx Draw context
 */
void DrawClosedChestPlatform(const DrawContext& ctx);

/**
 * @brief Draw open chest platform (Type 1 object 0xDC)
 *
 * ASM: RoomDraw_OpenChestPlatform ($019733)
 *
 * @param ctx Draw context
 */
void DrawOpenChestPlatform(const DrawContext& ctx);

/**
 * @brief Draw chest platform horizontal wall section
 *
 * ASM: RoomDraw_ChestPlatformHorizontalWallWithCorners ($018D0D)
 *
 * @param ctx Draw context
 */
void DrawChestPlatformHorizontalWall(const DrawContext& ctx);

/**
 * @brief Draw chest platform vertical wall section
 *
 * ASM: RoomDraw_ChestPlatformVerticalWall ($019E70)
 *
 * @param ctx Draw context
 */
void DrawChestPlatformVerticalWall(const DrawContext& ctx);

/**
 * @brief Register all special/miscellaneous draw routines to the registry
 *
 * @param registry Vector of DrawRoutineInfo to register routines into
 */
void RegisterSpecialRoutines(std::vector<DrawRoutineInfo>& registry);

}  // namespace draw_routines
}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_DUNGEON_DRAW_ROUTINES_SPECIAL_ROUTINES_H
