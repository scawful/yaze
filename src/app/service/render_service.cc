#include "app/service/render_service.h"
#include "zelda3/overworld/quest_actor_preview.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "app/gfx/core/bitmap.h"
#include "app/platform/sdl_compat.h"
#include "app/service/headless_overlay_renderer.h"
#include "core/features.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/game_tilemap_comparison.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_art_trace.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/dungeon/room_default_entrance.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/dungeon/room_layer_manager.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_collision_audit.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_preview_export.h"

#ifdef YAZE_CLI_HAS_PNG
#include <png.h>
#endif

namespace yaze {
namespace app {
namespace service {

namespace {

absl::Status ValidateRenderScale(float scale) {
  if (!std::isfinite(scale) || scale < 0.25f || scale > 8.0f) {
    return absl::InvalidArgumentError(
        "Render scale must be finite and between 0.25 and 8.0");
  }
  return absl::OkStatus();
}

#ifdef YAZE_CLI_HAS_PNG
// PNG write helpers (mirrored from visual_diff_engine.cc).
struct PngCtx {
  std::vector<uint8_t>* buf;
};

void PngWrite(png_structp png, png_bytep data, png_size_t len) {
  auto* ctx = static_cast<PngCtx*>(png_get_io_ptr(png));
  ctx->buf->insert(ctx->buf->end(), data, data + len);
}

void PngFlush(png_structp /*png*/) {}
#endif

// Returns the overlay RGBA color for a custom-collision tile value.
// Returns alpha=0 for tiles we don't want to highlight.
struct TileColor {
  uint8_t r, g, b, a;
};

TileColor CollisionColor(uint8_t tile) {
  if (tile == 0)
    return {0, 0, 0, 0};
  if (tile == 0xB0 || tile == 0xB1)
    return {0, 210, 170, 150};  // straight — teal
  if (tile >= 0xB2 && tile <= 0xB5)
    return {0, 190, 255, 150};  // corner — cyan
  if (tile == 0xB6)
    return {255, 215, 0, 170};  // intersection — gold
  if (tile >= 0xB7 && tile <= 0xBA)
    return {255, 80, 0, 200};  // stop — orange-red
  if (tile >= 0xBB && tile <= 0xBE)
    return {80, 150, 255, 150};  // T-junction — blue
  if (tile >= 0xD0 && tile <= 0xD3)
    return {210, 0, 255, 170};  // switch corner — magenta
  return {140, 140, 140, 120};  // other non-zero — grey
}

// Color for one cell of a room state's effective collision. Water and pits get
// their own colors; everything else falls back to CollisionColor.
TileColor EffectiveCollisionColor(uint8_t tile) {
  switch (tile) {
    case 0x08:
      return {30, 80, 235, 150};  // deep water — blue
    case 0x09:
      return {90, 210, 255, 130};  // shallow water — light blue
    case 0x0A:
      return {160, 120, 255, 150};  // water hop / context — violet
    case 0x20:
      return {255, 0, 0, 150};  // pit — red
    default:
      return CollisionColor(tile);
  }
}

TileColor WaterClassColor(zelda3::WaterCellClass cell_class) {
  const zelda3::WaterCellClassRgba tint =
      zelda3::WaterCellClassTint(cell_class);
  return {tint.r, tint.g, tint.b, tint.a};
}

// Semi-transparent RGBA tint for one 8x8 overworld Tile8 collision byte from
// the ROM's OverworldTileTypes table. Walkable/open ground returns alpha=0 so
// underlying terrain stays completely untinted.
TileColor OverworldCollisionColor(uint8_t tile_type) {
  if (zelda3::ClassifyOverworldTileType(tile_type) ==
      zelda3::OverworldCollisionCategory::kWalkable) {
    return {0, 0, 0, 0};
  }
  // Doorway / entrance / warp triggers -> bright green.
  if (tile_type == 0x27 || tile_type == 0x43 || tile_type == 0x4B ||
      (tile_type >= 0x80 && tile_type <= 0x8F)) {
    return {20, 235, 80, 130};
  }
  // Pit / spike / hazard / damage -> magenta.
  if (tile_type == 0x20 || tile_type == 0x0D || tile_type == 0x44 ||
      tile_type == 0xDE || tile_type == 0xE8 || tile_type == 0xE9) {
    return {230, 40, 225, 130};
  }
  // Deep and swim-gated rough water -> blue.
  if (tile_type == 0x08 || (tile_type >= 0x68 && tile_type <= 0x6F)) {
    return {30, 95, 240, 120};
  }
  // Shallow water -> cyan.
  if (tile_type == 0x09) {
    return {0, 215, 240, 115};
  }
  // Ledge / jump -> yellow.
  if (tile_type >= 0x28 && tile_type <= 0x2F) {
    return {245, 215, 20, 125};
  }
  // Stairs -> mint/teal (passable elevation transition).
  if (tile_type == 0x22) {
    return {60, 220, 165, 105};
  }
  // Interactive (bushes, liftable rocks, signs) -> orange.
  if (tile_type >= 0x50 && tile_type <= 0x57) {
    return {255, 145, 20, 115};
  }
  // Solid / wall / slope -> red.
  return {230, 35, 35, 115};
}

// 3x5 glyphs for overlay labels; each row is 3 bits, MSB = left column.
const uint8_t* GlyphFor(char c) {
  static const uint8_t kDigits[16][5] = {
      {7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7},
      {5, 5, 7, 1, 1}, {7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 2, 2},
      {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7}, {2, 5, 7, 5, 5}, {6, 5, 6, 5, 6},
      {3, 4, 4, 4, 3}, {6, 5, 5, 5, 6}, {7, 4, 6, 4, 7}, {7, 4, 6, 4, 4}};
  // A-Z beyond hex A-F (hex digits above cover A-F already).
  static const uint8_t kLetters[26][5] = {
      {2, 5, 7, 5, 5}, {6, 5, 6, 5, 6}, {3, 4, 4, 4, 3}, {6, 5, 5, 5, 6},
      {7, 4, 6, 4, 7}, {7, 4, 6, 4, 4}, {3, 4, 5, 5, 3}, {5, 5, 7, 5, 5},
      {7, 2, 2, 2, 7}, {1, 1, 1, 5, 7}, {5, 6, 4, 6, 5}, {4, 4, 4, 4, 7},
      {5, 7, 5, 5, 5}, {5, 7, 7, 5, 5}, {2, 5, 5, 5, 2}, {6, 5, 6, 4, 4},
      {2, 5, 5, 7, 3}, {6, 5, 6, 6, 5}, {3, 4, 2, 1, 6}, {7, 2, 2, 2, 2},
      {5, 5, 5, 5, 7}, {5, 5, 5, 5, 2}, {5, 5, 5, 7, 5}, {5, 5, 2, 5, 5},
      {5, 5, 2, 2, 2}, {7, 1, 2, 4, 7},
  };
  static const uint8_t kSpace[5] = {0, 0, 0, 0, 0};
  static const uint8_t kColon[5] = {0, 2, 0, 2, 0};
  if (c >= 'a' && c <= 'z')
    c = static_cast<char>(c - 'a' + 'A');
  if (c >= '0' && c <= '9')
    return kDigits[c - '0'];
  if (c >= 'A' && c <= 'Z')
    return kLetters[c - 'A'];
  if (c == ' ')
    return kSpace;
  if (c == ':')
    return kColon;
  return nullptr;
}

// Draw a label with a dark backing box; font pixels are 2x2 area pixels.
void DrawLabel(HeadlessOverlayRenderer& draw, float x, float y,
               const std::string& text, uint8_t r, uint8_t g, uint8_t b) {
  constexpr float kPx = 2.0f;
  const float w = static_cast<float>(text.size()) * 4 * kPx + kPx;
  const float h = 7 * kPx;
  draw.DrawFilledRect(x, y, w, h, 0, 0, 0, 200);
  for (size_t i = 0; i < text.size(); ++i) {
    const uint8_t* glyph = GlyphFor(text[i]);
    if (!glyph)
      continue;
    const float gx = x + kPx + static_cast<float>(i) * 4 * kPx;
    for (int row = 0; row < 5; ++row) {
      for (int col = 0; col < 3; ++col) {
        if (glyph[row] & (4 >> col)) {
          draw.DrawFilledRect(gx + col * kPx, y + kPx + row * kPx, kPx, kPx, r,
                              g, b, 255);
        }
      }
    }
  }
}

struct PhaseColor {
  uint8_t r, g, b;
};

PhaseColor SpritePhaseColor(int phase) {
  switch (phase) {
    case 0:
      return {80, 255, 120};  // beginning: green
    case 1:
      return {255, 80, 80};  // first part: red
    default:
      return {90, 170, 255};  // second part: blue
  }
}

// Match BitmapToRgba's sampling even for fractional scales and offscreen
// origins. Paint only the opaque pixels of the same pose used by the editor.
int PaintSpriteArt(const zelda3::SpritePreviewImage& image,
                   const zelda3::SpriteCgram& palette, int origin_x,
                   int origin_y, int room_w, int room_h, int out_w, int out_h,
                   std::vector<uint8_t>& rgba) {
  const int left = origin_x + image.offset_x;
  const int top = origin_y + image.offset_y;
  auto edge = [](int pixel, int source, int dest) {
    return (std::clamp(pixel, 0, source) * dest + source - 1) / source;
  };
  const int x0 = edge(left, room_w, out_w);
  const int y0 = edge(top, room_h, out_h);
  const int x1 = edge(left + image.width, room_w, out_w);
  const int y1 = edge(top + image.height, room_h, out_h);
  int painted = 0;
  for (int y = y0; y < y1; ++y) {
    const int sy = y * room_h / out_h - top;
    for (int x = x0; x < x1; ++x) {
      const int sx = x * room_w / out_w - left;
      const auto index = image.indices[sy * image.width + sx];
      if (index == 0)
        continue;
      const auto& color = palette[index];
      const size_t pixel = static_cast<size_t>(y * out_w + x) * 4;
      rgba[pixel] = color.r;
      rgba[pixel + 1] = color.g;
      rgba[pixel + 2] = color.b;
      rgba[pixel + 3] = 255;
      ++painted;
    }
  }
  return painted;
}

}  // namespace

absl::StatusOr<float> ParseRenderScale(absl::string_view value) {
  float scale = 0;
  if (!absl::SimpleAtof(value, &scale)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid scale value: %s", value));
  }
  if (const auto status = ValidateRenderScale(scale); !status.ok()) {
    return status;
  }
  return scale;
}

RenderService::RenderService(Rom* rom, zelda3::GameData* game_data)
    : rom_(rom), game_data_(game_data) {}

absl::StatusOr<RenderResult> RenderService::RenderDungeonRoom(
    const RenderRequest& req) {
  return RenderDungeonRoom(req, nullptr);
}

absl::StatusOr<RenderResult> RenderService::RenderDungeonRoom(
    const RenderRequest& req, zelda3::RoomArtTrace* art) {
  if (const auto status = ValidateRenderScale(req.scale); !status.ok()) {
    return status;
  }
  if (req.animated_frame < 0 || req.animated_frame >= 3) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Invalid animated_frame %d (expected 0, 1, or 2)", req.animated_frame));
  }
  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (!game_data_) {
    return absl::FailedPreconditionError("GameData not available");
  }
  const bool inspect_v2 =
      zelda3::Oosr2RoomInspection::HasDescriptor(rom_->vector());
  std::optional<zelda3::Oosr2RoomInspection> v2_inspection;
  if (inspect_v2) {
    ASSIGN_OR_RETURN(auto opened,
                     zelda3::Oosr2RoomInspection::Open(rom_->vector()));
    v2_inspection.emplace(std::move(opened));
  }
  const int room_count = zelda3::ResolveRoomCount(rom_->vector());
  if (req.room_id < 0 || req.room_id >= room_count) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid room_id 0x%02X", req.room_id));
  }
  if (v2_inspection.has_value() &&
      req.room_id >= zelda3::kLegacyDungeonRoomCount) {
    // Expanded rooms 0x128..0x14F: a null header slot means the room was never
    // staged, which is not renderable (the loader would silently return an
    // empty room).
    ASSIGN_OR_RETURN(const auto info, v2_inspection->Read(req.room_id));
    if (!info.staged) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "OOSR v2 expanded room 0x%03X is not staged (null header)",
          req.room_id));
    }
  }
  if (req.animated_sheet.has_value() &&
      req.sheet_overrides.count(*req.animated_sheet) == 0 &&
      game_data_
          ->GraphicsSheetPixels(*req.animated_sheet,
                                zelda3::GfxSheetWindowWorld::kDungeon)
          .empty()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Animated graphics sheet 0x%02X is outside the loaded graphics table",
        *req.animated_sheet));
  }

  std::lock_guard<std::mutex> lock(mu_);
  if (req.entrance_id.has_value() && req.graphics_entrance_id.has_value()) {
    return absl::InvalidArgumentError(
        "Direct and inherited graphics entrances are mutually exclusive");
  }

  auto& custom_objects = zelda3::CustomObjectManager::Get();
  const auto saved_custom_objects = custom_objects.SnapshotState();
  const bool had_legacy_tile_patterns =
      !saved_custom_objects.dungeon_tile_patterns.empty();
  const bool suppressed_legacy_tile_patterns =
      req.ignore_legacy_tile_patterns && had_legacy_tile_patterns;
  if (suppressed_legacy_tile_patterns) {
    custom_objects.SetTilePatternsSource("");
  }
  bool checked_compiled_object32 = false;
  if (saved_custom_objects.custom_file_map.contains(0x32) &&
      !core::FeatureFlags::get().kEnableObject32PrisonSlots) {
    checked_compiled_object32 = true;
    (void)custom_objects.AdmitCompiledObject32Slots(*rom_);
  }
  absl::Cleanup restore_custom_objects = [&]() {
    if (checked_compiled_object32 || suppressed_legacy_tile_patterns) {
      custom_objects.RestoreState(saved_custom_objects);
    }
  };

  std::optional<uint8_t> entrance_blockset;
  const auto context_entrance =
      req.entrance_id.has_value() ? req.entrance_id : req.graphics_entrance_id;
  if (context_entrance.has_value()) {
    const int entrance_id = *context_entrance;
    ASSIGN_OR_RETURN(
        const auto entrance_layout,
        zelda3::ResolveEntranceLayout(rom_->vector(),
                                      zelda3::EntranceLayoutAccess::kInspect));
    const int entrance_count =
        zelda3::ActiveRegularEntranceCount(entrance_layout);
    if (entrance_id < 0 || entrance_id >= entrance_count) {
      return absl::OutOfRangeError(
          "Regular dungeon entrance ID is out of range");
    }
    const zelda3::RoomEntrance entrance(rom_, static_cast<uint8_t>(entrance_id),
                                        false);
    RETURN_IF_ERROR(entrance.load_status());
    if (req.entrance_id.has_value() && entrance.room_ != req.room_id) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Entrance 0x%02X leads to room 0x%03X, not requested room 0x%03X",
          entrance_id, entrance.room_, req.room_id));
    }
    if (entrance.blockset_ >= game_data_->main_blockset_ids.size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Entrance 0x%02X main blockset 0x%02X is outside the loaded table",
          entrance_id, entrance.blockset_));
    }
    entrance_blockset = entrance.blockset_;
  }

  // Load room data from ROM (header, objects, pots, torches, blocks, pits).
  // A room state or object stream override replaces only the object stream;
  // nothing is written.
  if (req.room_state.has_value() && req.object_stream_override.has_value()) {
    return absl::InvalidArgumentError(
        "Room state and object stream override are mutually exclusive");
  }
  if (req.room_state.has_value() && req.room_state->room_id != req.room_id) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Room state '%s' belongs to room 0x%02X, not requested room 0x%02X",
        req.room_state->definition.name, req.room_state->room_id, req.room_id));
  }
  zelda3::Room room =
      req.room_state.has_value()
          ? zelda3::LoadRoomForState(rom_, *req.room_state,
                                     req.expanded_catalog,
                                     req.expanded_object_records)
          : (req.object_stream_override.has_value()
                 ? zelda3::LoadRoomFromRomWithObjectStream(
                       rom_, req.room_id, *req.object_stream_override,
                       req.expanded_catalog, req.expanded_object_records)
                 : zelda3::LoadRoomFromRom(rom_, req.room_id,
                                           req.expanded_catalog,
                                           req.expanded_object_records));
  RETURN_IF_ERROR(room.object_load_status());
  for (const auto& placement : req.authored_placements) {
    if (!placement.object.is_expanded_ || !req.expanded_catalog ||
        placement.object.GetLayerValue() != 2 || req.room_state ||
        req.object_stream_override)
      return absl::InvalidArgumentError("Invalid compiled placement context");
    room.GetTileObjects().push_back(placement.object);
    for (const auto& [offset, tile] : placement.upper_stamps) {
      if (offset < 0 || offset >= 4096)
        return absl::OutOfRangeError("Authored stamp outside room");
      room.custom_collision().SetOverride(offset, tile);
    }
  }
  if (req.preview_door) {
    const auto [index, pos, face, original, replacement] = *req.preview_door;
    auto& doors = room.GetDoors();
    if (index < 0 || static_cast<size_t>(index) >= doors.size() ||
        replacement < 0 || replacement > 254)
      return absl::InvalidArgumentError("Door preview outside room");
    auto& door = doors[index];
    if (door.position != pos || static_cast<int>(door.direction) != face ||
        static_cast<int>(door.type) != original ||
        zelda3::IsNonvisualDoorMarker(door.type, door.direction))
      return absl::FailedPreconditionError("Door preview identity changed");
    door.type = zelda3::DoorTypeFromRaw(static_cast<uint8_t>(replacement));
    door.byte2 = static_cast<uint8_t>(replacement);
  }
  room.SetAbyssWorldPreview(req.abyss_world_preview);
  if (req.abyss_style_preview != nullptr) {
    room.SetAbyssStylePreview(req.abyss_style_preview);
  }
  room.SetGameData(game_data_);
  if (req.preview_header) {
    entrance_blockset = req.preview_header->main_blockset;
    room.SetBlockset(req.preview_header->secondary_blockset);
    room.SetPalette(req.preview_header->palette);
  }
  if (entrance_blockset.has_value()) {
    room.SetRenderEntranceBlockset(*entrance_blockset);
  }
  room.SetAnimatedFrame(req.animated_frame);
  if (req.animated_sheet.has_value()) {
    room.SetRenderAnimatedSheet(*req.animated_sheet);
  }
  if (!req.sheet_overrides.empty()) {
    room.SetGraphicsSheetOverrides(req.sheet_overrides);
  }
  if (req.dungeon_palette_override.has_value()) {
    room.SetDungeonPaletteOverride(req.dungeon_palette_override);
  }
  if (req.expanded_catalog != nullptr) {
    room.SetExpandedEntityCatalog(req.expanded_catalog);
  }
  bool compiled_wall_kit_present = false;
  if (req.project_wall_profile_fallback.has_value()) {
    auto compiled_meta = zelda3::LoadWallKitMetadata(*rom_);
    if (!compiled_meta.ok()) {
      return compiled_meta.status();
    }
    compiled_wall_kit_present = compiled_meta->has_value();
    room.SetProjectWallProfileFallback(req.project_wall_profile_fallback);
  }
  if (req.wall_kit_preview_mode.has_value()) {
    room.SetWallKitPreviewMode(*req.wall_kit_preview_mode);
  }
  room.SetDrawItemIndicators((req.overlay_flags & RenderOverlay::kItems) != 0);

  // Load sprites (requires ROM, game_data not needed here).
  room.LoadSprites();

  // Load graphics sheets and render tiles to BackgroundBuffers (CPU only).
  room.LoadRoomGraphics();
  RETURN_IF_ERROR(room.compiled_wall_profile_status());
  std::vector<std::string> wall_kit_notes;
  if (!req.wall_kit_pages.empty()) {
    // Same mapping as the dungeon editor's "Try on this room": the loaded
    // blocks say which sheet each kit page replaces.
    auto preview_res = zelda3::ApplyWallKitPreviewToRoom(
        room, zelda3::WallKitRoomPreviewRequest{
                  .pages = req.wall_kit_pages,
                  .base_sheet_overrides = req.sheet_overrides,
                  .class_words_override = req.wall_kit_class_words,
                  .render = false,
              });
    wall_kit_notes = std::move(preview_res.notes);
    RETURN_IF_ERROR(preview_res.graphics_status);
  }
  const auto draw_status = room.RenderRoomGraphicsChecked(art);
  if (req.require_drawn_objects || !req.authored_placements.empty()) {
    RETURN_IF_ERROR(draw_status);
  }

  // Composite all layers to a single Bitmap (CPU, SDL surface with palette).
  zelda3::RoomLayerManager layer_mgr;
  layer_mgr.ApplyLayerMerging(room.layer_merging());
  layer_mgr.ApplyRoomEffect(room.effect());
  layer_mgr.ApplyGameLayerRegisters(room.GameLayerRegisters());
  auto& composite = room.GetCompositeBitmap(layer_mgr);

  if (art && draw_status.ok() && req.scale == 1) {
    using L = zelda3::LayerType;
    const auto registers = room.GameLayerRegisters();
    const bool covers = layer_mgr.UpperTilemapCoversLower(room.layer2_mode());
    art->merge = (covers ? 1 : 0) | (layer_mgr.LowerTilemapWinsTies() ? 2 : 0) |
                 (registers.UpperTilemapBlended() ? 4 : 0) |
                 (registers.cgadsub & 0xe0);
    auto active = [&](L l) {
      return layer_mgr.IsLayerVisible(l) && !layer_mgr.IsHiddenByGame(l) &&
             layer_mgr.GetLayerBlendMode(l) != zelda3::LayerBlendMode::Off &&
             layer_mgr.GetLayerBuffer(room, l).bitmap().is_active();
    };
    // A transparent object write still replaces layout. Reject mixed cells
    // rather than invent a tile source for masks or special pixel effects.
    auto word = [&](int x, int y, L layout, L objects) -> int {
      auto& obj = layer_mgr.GetLayerBuffer(room, objects);
      const bool enabled = active(objects);
      if (enabled &&
          (obj.bitmap().width() != 512 || obj.bitmap().height() != 512))
        return 0xfffe;
      int result = -1;
      for (int j = 0; j < 8; ++j) {
        for (int i = 0; i < 8; ++i) {
          const int k = (y * 8 + j) * 512 + x * 8 + i;
          const bool wrote =
              enabled &&
              (obj.bitmap().data()[k] != 255 ||
               (k < obj.coverage_data().size() && obj.coverage_data()[k]));
          const auto layer = wrote ? objects : layout;
          if (!wrote && !active(layout))
            return 0xffff;
          auto& buffer = layer_mgr.GetLayerBuffer(room, layer);
          const auto& mask = buffer.bg1_reveal_mask_data();
          if (!covers && !registers.UpperTilemapBlended() &&
              layout == L::BG1_Layout && k < mask.size() && mask[k])
            return 0xfffe;
          if (!covers && layer_mgr.GetLayerBlendMode(layer) ==
                             zelda3::LayerBlendMode::Translucent)
            art->merge |= 8;
          int value = buffer.GetTileAt(x, y);
          if (value & 512)
            return 0xfffe;
          const auto& pri = buffer.priority_data();
          if (k < pri.size() && pri[k] != 255)
            value = (value & ~0x2000) | (pri[k] ? 0x2000 : 0);
          if (result != -1 && value != result)
            return 0xfffe;
          result = value;
        }
      }
      return result;
    };
    art->final_words.clear();
    for (int y = 0; y < 64; ++y) {
      for (int x = 0; x < 64; ++x) {
        for (int w : {word(x, y, L::BG1_Layout, L::BG1_Objects),
                      word(x, y, L::BG2_Layout, L::BG2_Objects)}) {
          art->final_words.push_back(w & 255);
          art->final_words.push_back(w >> 8);
        }
      }
    }
  }

  if (!composite.is_active() || composite.width() <= 0 ||
      composite.height() <= 0) {
    return absl::InternalError("Composite bitmap is empty after render");
  }

  const int out_w = static_cast<int>(composite.width() * req.scale);
  const int out_h = static_cast<int>(composite.height() * req.scale);

  // Convert indexed+palette bitmap to RGBA bytes.
  auto rgba_or = BitmapToRgba(composite, out_w, out_h);
  if (!rgba_or.ok())
    return rgba_or.status();
  auto rgba = std::move(rgba_or).value();

  // The collision the game ends up with: drawn room, custom collision, then
  // the state's run list. Needed for a room state and for the water tint.
  std::optional<zelda3::RoomStateCollision> effective;
  if (req.room_state.has_value() ||
      (req.overlay_flags & RenderOverlay::kWater) != 0) {
    static const std::vector<zelda3::RoomStateCollisionRun> kNoRuns;
    effective = zelda3::ComputeRoomStateCollision(
        *rom_, room,
        req.room_state.has_value() ? req.room_state->collision_runs : kNoRuns);
  }

  RenderResult result;
  if ((req.overlay_flags & RenderOverlay::kSpriteArt) != 0) {
    const auto& context = req.sprite_art;
    zelda3::SpritePreviewResourceCache resources;
    resources.SetContext(context.project_path, context.assets_path,
                         context.hack_name, context.code_path);
    const auto colors =
        zelda3::BuildDungeonSpriteRenderPalette(room, game_data_);
    for (const auto& sprite : room.GetSprites()) {
      const auto* layout = zelda3::SpriteOamRegistry::ResolvePreviewLayout(
          sprite.id(), context.hack_name,
          {zelda3::SpritePreviewScope::kDungeon, sprite.subtype(),
           static_cast<uint16_t>(room.id()),
           std::pair{int{sprite.nx()}, int{sprite.ny()}}});
      const auto image = zelda3::RenderSpritePreview(
          sprite, room.get_gfx_buffer(), layout,
          resources.GetGraphics(layout, game_data_));
      RoomSpriteArt pose{sprite.id(),
                         sprite.nx() * 16,
                         sprite.ny() * 16,
                         image.source,
                         zelda3::SpritePreviewStatusName(image.status),
                         image.reason};
      if (image.status == zelda3::SpritePreviewStatus::kOk) {
        pose.painted_pixels = PaintSpriteArt(
            image, colors, pose.origin_x, pose.origin_y, composite.width(),
            composite.height(), out_w, out_h, rgba);
      }
      result.sprite_art.push_back(std::move(pose));
    }
  }

  // Paint diagnostic overlays last so an actor cannot hide a sampled tile.
  if (req.overlay_flags != RenderOverlay::kNone) {
    ApplyOverlays(rgba, out_w, out_h, room, req.overlay_flags, req.scale,
                  effective.has_value() ? &*effective : nullptr,
                  req.room_state.has_value(), req.annotation_lines);
    if (req.overlay_flags & RenderOverlay::kCollision) {
      HeadlessOverlayRenderer draw(rgba, out_w, out_h, req.scale);
      for (int cell : req.authored_stamp_outlines) {
        if (cell < 0 || cell >= 4096)
          return absl::OutOfRangeError("Authored outline outside room");
        draw.DrawRect((cell % 64) * 8, (cell / 64) * 8, 8, 8, 255, 72, 210,
                      255);
      }
    }
  }

  // Encode to PNG.
  auto png_or = EncodePng(rgba, out_w, out_h);
  if (!png_or.ok())
    return png_or.status();

  result.png_data = std::move(png_or).value();
  result.project_objects_without_data =
      zelda3::CountProjectObjectsWithoutData(room.GetTileObjects());
  result.width = out_w;
  result.height = out_h;
  result.main_blockset = room.resolved_main_blockset();
  const bool used_abyss_header =
      req.abyss_world_preview && req.abyss_style_preview != nullptr &&
      req.abyss_style_preview->header.has_value() &&
      req.wall_kit_preview_mode.value_or(
          zelda3::Room::WallKitPreviewMode::kAuto) ==
          zelda3::Room::WallKitPreviewMode::kAuto &&
      room.compiled_wall_profile().has_value() &&
      room.compiled_wall_profile()->profile_id == 4 &&
      req.abyss_style_preview->header->main_blockset != 0xFF &&
      req.abyss_style_preview->header->main_blockset <
          game_data_->main_blockset_ids.size();
  if (used_abyss_header) {
    result.main_blockset_source = "abyss_header";
  } else {
    const auto resolution = zelda3::ResolveRoomMainBlockset(
        room.id(), room.blockset(), entrance_blockset.value_or(0xFF),
        *game_data_);
    switch (resolution.source) {
      case zelda3::RoomMainBlocksetSource::kExplicitPreview:
        result.main_blockset_source =
            req.preview_header ? "preview_header" : "explicit_entrance";
        break;
      case zelda3::RoomMainBlocksetSource::kDirectDefault:
        result.main_blockset_source = "direct_default";
        break;
      case zelda3::RoomMainBlocksetSource::kInferredDefault:
        result.main_blockset_source = "inferred_default";
        break;
      case zelda3::RoomMainBlocksetSource::kHeaderFallback:
        result.main_blockset_source = "header_fallback";
        break;
      case zelda3::RoomMainBlocksetSource::kZeroFallback:
        result.main_blockset_source = "zero_fallback";
        break;
    }
  }
  result.effective_blockset = room.EffectiveBlockset();
  result.resolved_palette_id = room.ResolveDungeonPaletteId();
  if (const auto animated_sheet = room.resolved_animated_sheet();
      animated_sheet.has_value()) {
    result.resolved_animated_sheet = *animated_sheet;
  }
  result.animated_frame = req.animated_frame;
  result.wall_kit_profile = room.compiled_wall_profile();
  result.wall_kit_from_project =
      req.project_wall_profile_fallback.has_value() &&
      !compiled_wall_kit_present && req.wall_kit_pages.empty() &&
      result.wall_kit_profile.has_value();
  result.legacy_tile_patterns_configured = had_legacy_tile_patterns;
  result.legacy_tile_patterns_active =
      had_legacy_tile_patterns && !req.ignore_legacy_tile_patterns;
  result.legacy_tile_patterns_ignored = req.ignore_legacy_tile_patterns;
  result.wall_kit_notes = std::move(wall_kit_notes);
  const auto blocks = room.blocks();
  std::copy_n(blocks.begin(), result.graphics_sheets.size(),
              result.graphics_sheets.begin());
  if (effective.has_value()) {
    result.has_water_classes = true;
    result.water_cells = zelda3::ClassifyRoomWater(effective->maps).counts;
    result.state_collision_cells =
        static_cast<int>(effective->state_written.count());
  }
  return result;
}

absl::StatusOr<OverworldRenderResult> RenderService::RenderOverworldArea(
    const OverworldRenderRequest& req) {
  return RenderOverworldAreaWithQuests(req, {}, {});
}
absl::StatusOr<OverworldRenderResult>
RenderService::RenderOverworldAreaWithQuests(const OverworldRenderRequest& req,
                                             const std::string& placements,
                                             const std::string& art) {
  if (const auto status = ValidateRenderScale(req.scale); !status.ok()) {
    return status;
  }
  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (!game_data_) {
    return absl::FailedPreconditionError("GameData not available");
  }
  if (req.screen_id < 0 || req.screen_id >= zelda3::kExpandedMapCount) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid overworld screen 0x%02X", req.screen_id));
  }
  if (req.phase < -1 || req.phase > 2) {
    return absl::InvalidArgumentError("Sprite phase must be 0, 1, or 2");
  }

  std::lock_guard<std::mutex> lock(mu_);

  zelda3::Overworld overworld(rom_, game_data_);
  RETURN_IF_ERROR(overworld.Load(rom_));
  if (req.screen_id >= overworld.materialized_map_count()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid overworld screen 0x%02X", req.screen_id));
  }
  if (!req.graphics_preview.empty()) {
    overworld.SetGraphicsPreview(req.graphics_preview);
  }
  if (!req.graphics_display_overrides.empty()) {
    RETURN_IF_ERROR(
        overworld.SetGraphicsDisplayOverrides(req.graphics_display_overrides));
  }

  const auto* requested = overworld.overworld_map(req.screen_id);
  if (requested == nullptr) {
    return absl::InternalError("Overworld map missing after load");
  }
  const int parent = requested->parent();
  const auto* parent_map = overworld.overworld_map(parent);
  if (parent_map == nullptr) {
    return absl::InternalError("Overworld parent map missing after load");
  }

  int cols = 1;
  int rows = 1;
  std::string area_name = "small";
  switch (parent_map->area_size()) {
    case zelda3::AreaSizeEnum::LargeArea:
      cols = rows = 2;
      area_name = "large";
      break;
    case zelda3::AreaSizeEnum::WideArea:
      cols = 2;
      area_name = "wide";
      break;
    case zelda3::AreaSizeEnum::TallArea:
      rows = 2;
      area_name = "tall";
      break;
    case zelda3::AreaSizeEnum::SmallArea:
      break;
  }
  if (area_name == "small" && parent_map->is_large_map()) {
    cols = rows = 2;
    area_name = "large";
  }

  const bool native_layout =
      rom_->InspectLyraLayout().presence != rom::LyraLayoutPresence::kAbsent;
  if (native_layout) {
    const int dx = req.screen_id % 8 - parent % 8;
    const int dy = req.screen_id / 8 - parent / 8;
    if (dx < 0 || dx >= cols || dy < 0 || dy >= rows || parent % 8 + cols > 8) {
      return absl::FailedPreconditionError(
          "Requested page is outside its parent footprint");
    }
  }

  constexpr int kScreen = 512;
  const int width = cols * kScreen;
  const int height = rows * kScreen;
  std::vector<uint8_t> native(static_cast<size_t>(width) * height * 4, 0);

  OverworldRenderResult result;
  result.requested_screen = req.screen_id;
  result.parent_screen = parent;
  result.area_size = area_name;
  result.graphics_preview = req.graphics_preview.contains(parent) ||
                            req.graphics_display_overrides.contains(parent);

  auto palette_rgb = [](const gfx::SnesPalette& palette, uint8_t idx,
                        uint8_t& r, uint8_t& g, uint8_t& b) {
    r = g = b = 0;
    if (idx < palette.size()) {
      const auto rgb = palette[idx].rgb();
      r = static_cast<uint8_t>(rgb.x);
      g = static_cast<uint8_t>(rgb.y);
      b = static_cast<uint8_t>(rgb.z);
    }
  };

  for (int dy = 0; dy < rows; ++dy) {
    for (int dx = 0; dx < cols; ++dx) {
      const int screen = parent + dx + dy * 8;
      if (screen < 0 || screen >= overworld.materialized_map_count()) {
        return absl::InternalError("Overworld child map outside loaded range");
      }
      // Subscreen overlay layer (sky, fog, lava, canopy, rain): drawn with
      // this screen's graphics and palette, like the game's BG1.
      std::vector<uint8_t> overlay_pixels;
      bool overlay_is_background = false;
      std::vector<uint8_t> light_pixels;
      int overlay_source = screen;
      if (req.area_overlay) {
        ASSIGN_OR_RETURN(auto layer,
                         overworld.BuildSubscreenOverlayLayer(screen));
        if (layer.overlay_screen >= 0) {
          overlay_is_background = layer.background;
          if (layer.graphics_source >= 0)
            overlay_source = layer.graphics_source;
          if (layer.additive) {
            light_pixels =
                layer.AdditivePixels(*overworld.overworld_map(screen),
                                     *overworld.overworld_map(overlay_source));
          } else {
            overlay_pixels = std::move(layer.pixels);
          }
          result.subscreen_overlay = layer.overlay_screen;
        }
      }
      RETURN_IF_ERROR(overworld.EnsureMapBuilt(screen));
      const auto* map = overworld.overworld_map(screen);
      if (map == nullptr) {
        return absl::InternalError("Overworld child map missing");
      }
      if (native_layout && map->parent() != parent) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Page 0x%02X disagrees with parent 0x%02X", screen, parent));
      }
      const auto& pixels = map->bitmap_data();
      const auto& palette = map->current_palette();
      const auto& overlay_palette =
          overworld.overworld_map(overlay_source)->current_palette();
      if (!map->sprite_palette_warning().empty()) {
        result.warnings.push_back(absl::StrFormat(
            "Map 0x%02X: %s", screen, map->sprite_palette_warning()));
      }
      if (!map->graphics_warning().empty()) {
        result.warnings.push_back(
            absl::StrFormat("Map 0x%02X: %s", screen, map->graphics_warning()));
      }
      if (native_layout && !result.warnings.empty()) {
        return absl::FailedPreconditionError(result.warnings.front());
      }
      if (pixels.size() < static_cast<size_t>(kScreen) * kScreen) {
        return absl::InternalError(
            absl::StrFormat("Map 0x%02X has no bitmap after build", screen));
      }
      result.screens.push_back(screen);
      for (int y = 0; y < kScreen; ++y) {
        for (int x = 0; x < kScreen; ++x) {
          const uint8_t idx = pixels[y * kScreen + x];
          uint8_t r = 0, g = 0, b = 0;
          palette_rgb(palette, idx, r, g, b);
          const size_t lit = (y * kScreen + x) * 4;
          if (lit + 3 < light_pixels.size() && light_pixels[lit + 3]) {
            r = light_pixels[lit];
            g = light_pixels[lit + 1];
            b = light_pixels[lit + 2];
          } else if (!overlay_pixels.empty()) {
            const uint8_t oidx = overlay_pixels[y * kScreen + x];
            if (oidx != 0) {
              uint8_t orr = 0, og = 0, ob = 0;
              palette_rgb(overlay_palette, oidx, orr, og, ob);
              if (overlay_is_background) {
                // The layer only covers backdrop pixels.
                r = orr;
                g = og;
                b = ob;
              } else {
                // Front overlays (fog, rain, canopy) blend at half strength.
                r = static_cast<uint8_t>((r + orr) / 2);
                g = static_cast<uint8_t>((g + og) / 2);
                b = static_cast<uint8_t>((b + ob) / 2);
              }
            }
          }
          const size_t base = (static_cast<size_t>(dy * kScreen + y) * width +
                               dx * kScreen + x) *
                              4;
          native[base + 0] = r;
          native[base + 1] = g;
          native[base + 2] = b;
          native[base + 3] = 255;
        }
      }
    }
  }

  const int out_w = static_cast<int>(width * req.scale);
  const int out_h = static_cast<int>(height * req.scale);
  std::vector<uint8_t> rgba(static_cast<size_t>(out_w) * out_h * 4, 255);
  for (int oy = 0; oy < out_h; ++oy) {
    const int sy = oy * height / out_h;
    for (int ox = 0; ox < out_w; ++ox) {
      const int sx = ox * width / out_w;
      std::copy_n(native.begin() + (static_cast<size_t>(sy) * width + sx) * 4,
                  4, rgba.begin() + (static_cast<size_t>(oy) * out_w + ox) * 4);
    }
  }

  HeadlessOverlayRenderer draw(rgba, out_w, out_h, req.scale);
  const uint32_t flags = req.overlay_flags;
  const int origin_x = (parent % 8) * kScreen;
  const int origin_y = ((parent % 64) / 8) * kScreen;
  auto owned = [&](int map_id) {
    const auto* map = overworld.overworld_map(map_id);
    return map != nullptr && map->parent() == parent;
  };
  auto in_area = [&](int lx, int ly) {
    return lx >= 0 && ly >= 0 && lx < width && ly < height;
  };

  if (flags & OverworldOverlay::kCollision) {
    // Semi-transparent color coding per 8x8 quadrant from the ROM's
    // OverworldTileTypes table (per-map via GetTile8CollisionTypes when
    // available, falling back to all_tiles_types()). Drawn before priority,
    // grid, and entity markers so outlines and labels stay legible.
    for (int dy = 0; dy < rows; ++dy) {
      for (int dx = 0; dx < cols; ++dx) {
        const int screen = parent + dx + dy * 8;
        const int world = zelda3::WorldForOverworldMap(screen);
        const int local_index = screen - (world * zelda3::kNumMapsPerWorld);
        if (local_index < 0)
          continue;
        std::array<uint8_t, zelda3::kNumTileTypes> tile_types{};
        if (auto resolved = overworld.GetTile8CollisionTypes(screen);
            resolved.ok()) {
          tile_types = *resolved;
        } else {
          tile_types = overworld.all_tiles_types();
        }
        const auto& world_blockset = overworld.GetMapTiles(world);
        const auto tiles16 = overworld.Tiles16ForMap(screen);
        const int super_y = local_index / 8;
        const int super_x = local_index % 8;

        for (int ty = 0; ty < 32; ++ty) {
          for (int tx = 0; tx < 32; ++tx) {
            const int xt = tx + super_x * 32;
            const int yt = ty + super_y * 32;
            if (xt < 0 || yt < 0 ||
                xt >= static_cast<int>(world_blockset.size()) ||
                yt >= static_cast<int>(world_blockset[xt].size())) {
              continue;
            }
            const uint16_t tile16_id = world_blockset[xt][yt];
            if (tile16_id >= tiles16.size()) {
              continue;
            }
            const float base_x = static_cast<float>(dx * kScreen + tx * 16);
            const float base_y = static_cast<float>(dy * kScreen + ty * 16);
            for (int q = 0; q < 4; ++q) {
              const uint16_t tile8_id = tiles16[tile16_id].tiles_info[q].id_;
              const uint8_t tile_type = tile_types[tile8_id & 0x1FFu];
              const TileColor c = OverworldCollisionColor(tile_type);
              if (c.a == 0)
                continue;
              const float qx = base_x + static_cast<float>((q & 1) * 8);
              const float qy = base_y + static_cast<float>((q >> 1) * 8);
              draw.DrawFilledRect(qx, qy, 8.0f, 8.0f, c.r, c.g, c.b, c.a);
            }
          }
        }
      }
    }
  }

  if (flags & OverworldOverlay::kPriority) {
    // Highlight every 8x8 BG quadrant whose Tile16 SNES priority bit (0x2000)
    // is set. Drawn before grid/entity markers so labels stay legible.
    constexpr uint8_t kTintR = 0;
    constexpr uint8_t kTintG = 225;
    constexpr uint8_t kTintB = 225;
    constexpr uint8_t kTintA = 110;
    constexpr uint8_t kBorderR = 0;
    constexpr uint8_t kBorderG = 255;
    constexpr uint8_t kBorderB = 255;
    constexpr uint8_t kBorderA = 210;

    for (int dy = 0; dy < rows; ++dy) {
      for (int dx = 0; dx < cols; ++dx) {
        const int screen = parent + dx + dy * 8;
        // Use the resolved drawing for this physical page, including its
        // inherited and per-page words, just as the bitmap builder did.
        const auto* page = overworld.overworld_map(screen);
        if (!page) {
          return absl::InternalError("Overworld child map missing");
        }
        const auto& display_words =
            page->graphics_display_override().display_words;
        const int world = zelda3::WorldForOverworldMap(screen);
        const int local_index = screen - (world * zelda3::kNumMapsPerWorld);
        if (local_index < 0)
          continue;
        const auto& world_blockset = overworld.GetMapTiles(world);
        const auto tiles16 = overworld.Tiles16ForMap(screen);
        const int super_y = local_index / 8;
        const int super_x = local_index % 8;

        for (int ty = 0; ty < 32; ++ty) {
          for (int tx = 0; tx < 32; ++tx) {
            const int xt = tx + super_x * 32;
            const int yt = ty + super_y * 32;
            if (xt < 0 || yt < 0 ||
                xt >= static_cast<int>(world_blockset.size()) ||
                yt >= static_cast<int>(world_blockset[xt].size())) {
              continue;
            }
            const uint16_t tile16_id = world_blockset[xt][yt];
            const std::array<uint16_t, 4>* override_words = nullptr;
            if (auto ov = display_words.find(tile16_id);
                ov != display_words.end()) {
              override_words = &ov->second;
            }
            if (override_words == nullptr && tile16_id >= tiles16.size()) {
              continue;
            }
            const float base_x = static_cast<float>(dx * kScreen + tx * 16);
            const float base_y = static_cast<float>(dy * kScreen + ty * 16);
            for (int q = 0; q < 4; ++q) {
              const bool priority =
                  override_words != nullptr
                      ? gfx::WordToTileInfo((*override_words)[q]).over_
                      : tiles16[tile16_id].tiles_info[q].over_;
              if (!priority)
                continue;
              const float qx = base_x + static_cast<float>((q & 1) * 8);
              const float qy = base_y + static_cast<float>((q >> 1) * 8);
              draw.DrawFilledRect(qx, qy, 8.0f, 8.0f, kTintR, kTintG, kTintB,
                                  kTintA);
              draw.DrawRect(qx, qy, 8.0f, 8.0f, kBorderR, kBorderG, kBorderB,
                            kBorderA);
            }
          }
        }
      }
    }
  }

  if (flags & OverworldOverlay::kGrid) {
    for (int x = 0; x <= width; x += 16) {
      const bool edge = x % kScreen == 0;
      draw.DrawLine(static_cast<float>(x), 0, static_cast<float>(x),
                    static_cast<float>(height - 1), 255, 255, 255,
                    edge ? 180 : 40);
    }
    for (int y = 0; y <= height; y += 16) {
      const bool edge = y % kScreen == 0;
      draw.DrawLine(0, static_cast<float>(y), static_cast<float>(width - 1),
                    static_cast<float>(y), 255, 255, 255, edge ? 180 : 40);
    }
  }

  auto mark = [&](const std::string& kind, int id, int lx, int ly,
                  const std::string& label, uint8_t r, uint8_t g, uint8_t b,
                  int phase = -1, int list_index = -1) {
    draw.DrawFilledRect(static_cast<float>(lx), static_cast<float>(ly), 16, 16,
                        r, g, b, 90);
    draw.DrawRect(static_cast<float>(lx), static_cast<float>(ly), 16, 16, r, g,
                  b, 255);
    draw.DrawLabel(static_cast<float>(lx), static_cast<float>(ly + 17), label,
                   r, g, b);
    result.markers.push_back({kind, id, phase, list_index, lx, ly});
  };

  if (flags & OverworldOverlay::kItems) {
    for (const auto& item : overworld.all_items()) {
      if (item.deleted || !owned(item.room_map_id_))
        continue;
      const int lx = item.x_ - origin_x;
      const int ly = item.y_ - origin_y;
      if (!in_area(lx, ly))
        continue;
      mark("item", item.id_, lx, ly, absl::StrFormat("I%02X", item.id_), 255,
           230, 60);
    }
  }
  if (flags & OverworldOverlay::kEntrances) {
    for (const auto& entrance : overworld.entrances()) {
      if (entrance.deleted || !owned(entrance.map_id_))
        continue;
      const int lx = entrance.x_ - origin_x;
      const int ly = entrance.y_ - origin_y;
      if (!in_area(lx, ly))
        continue;
      mark("entrance", entrance.entrance_id_, lx, ly,
           absl::StrFormat("E%02X", entrance.entrance_id_), 255, 255, 255);
    }
  }
  if (flags & OverworldOverlay::kHoles) {
    for (const auto& hole : overworld.holes()) {
      if (hole.deleted || !owned(hole.map_id_))
        continue;
      const int lx = hole.x_ - origin_x;
      const int ly = hole.y_ - origin_y;
      if (!in_area(lx, ly))
        continue;
      mark("hole", hole.entrance_id_, lx, ly,
           absl::StrFormat("H%02X", hole.entrance_id_), 255, 150, 40);
    }
  }
  if (flags & OverworldOverlay::kExits) {
    for (const auto& exit : *overworld.exits()) {
      if (exit.deleted_ || !owned(exit.map_id_))
        continue;
      const int lx = exit.x_ - origin_x;
      const int ly = exit.y_ - origin_y;
      if (!in_area(lx, ly))
        continue;
      mark("exit", exit.room_id_, lx, ly,
           absl::StrFormat("X%02X", exit.room_id_), 200, 120, 255);
    }
  }
  if (flags & OverworldOverlay::kSprites) {
    for (int phase = 0; phase < 3; ++phase) {
      if (req.phase >= 0 && req.phase != phase)
        continue;
      const auto color = SpritePhaseColor(phase);
      int list_index = 0;
      for (const auto& sprite : overworld.sprites(phase)) {
        if (sprite.map_id() != parent)
          continue;
        const int index = list_index++;
        if (sprite.deleted())
          continue;
        // Offset phases slightly so identical entries in two lists stay
        // visible when every phase is drawn.
        const int nudge = req.phase < 0 ? phase * 2 : 0;
        const int lx = sprite.x() - origin_x + nudge;
        const int ly = sprite.y() - origin_y + nudge;
        if (!in_area(lx, ly))
          continue;
        const std::string label =
            req.phase < 0 ? absl::StrFormat("%d:%02X", phase, sprite.id())
                          : absl::StrFormat("%02X", sprite.id());
        mark("sprite", sprite.id(), lx, ly, label, color.r, color.g, color.b,
             phase, index);
      }
    }
  }

  if (flags & OverworldOverlay::kQuests) {
    zelda3::QuestPlacements doc;
    if (!doc.Parse(placements))
      return absl::FailedPreconditionError(
          "Missing or invalid Lyra placements");
    for (const auto& group : doc.groups) {
      if (!owned(group.area))
        continue;
      for (const auto& point : group.points) {
        const int x = point.x - origin_x, y = point.y - origin_y;
        if (!in_area(x, y))
          return absl::OutOfRangeError("Quest placement outside area");
        result.markers.push_back({"quest", group.area, -1, -1, x, y});
        if (point.chr < 0) {
          draw.DrawRect(x + std::min(0, point.w), y + std::min(0, point.h),
                        point.w < 0 ? -2 * point.w : point.w,
                        point.h < 0 ? -2 * point.h : point.h, 255, 218, 88,
                        220);
          continue;
        }
        const auto image = zelda3::PreviewQuestActor(
            point, art, *overworld.overworld_map(group.area));
        if (image.pixels.empty())
          return absl::FailedPreconditionError(
              "Missing or invalid choir sheet");
        for (int v = 0; v < 16; ++v)
          for (int u = 0; u < 16; ++u) {
            auto index = image.pixels[v * 16 + u];
            if (!index)
              continue;
            auto c = image.colors[index];
            draw.DrawFilledRect(x + u, y + v, 1, 1, c.r, c.g, c.b, 255);
          }
      }
    }
  }
  ASSIGN_OR_RETURN(result.png_data, EncodePng(rgba, out_w, out_h));
  result.width = out_w;
  result.height = out_h;
  return result;
}

absl::StatusOr<RoomMetadata> RenderService::GetDungeonRoomMetadata(
    int room_id) {
  const int room_count = (rom_ && rom_->is_loaded())
                             ? zelda3::ResolveRoomCount(rom_->vector())
                             : zelda3::kNumberOfRooms;
  if (room_id < 0 || room_id >= room_count) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid room_id 0x%02X", room_id));
  }

  std::lock_guard<std::mutex> lock(mu_);

  zelda3::Room room = zelda3::LoadRoomFromRom(rom_, room_id);
  room.SetGameData(game_data_);
  room.LoadSprites();

  RoomMetadata meta;
  meta.room_id = room_id;
  meta.blockset = room.blockset();
  meta.spriteset = room.spriteset();
  meta.palette = room.palette();
  meta.layout_id = room.layout_id();
  meta.effect = static_cast<int>(room.effect());
  meta.collision = static_cast<int>(room.collision());
  meta.tag1 = static_cast<int>(room.tag1());
  meta.tag2 = static_cast<int>(room.tag2());
  meta.message_id = room.message_id();
  meta.has_custom_collision = room.has_custom_collision();
  meta.object_count = static_cast<int>(room.GetTileObjects().size());
  meta.sprite_count = static_cast<int>(room.GetSprites().size());
  return meta;
}

// ---------------------------------------------------------------------------
// Private helpers
// ---------------------------------------------------------------------------

absl::StatusOr<std::vector<uint8_t>> RenderService::BitmapToRgba(
    const gfx::Bitmap& bitmap, int out_w, int out_h) {
  SDL_Surface* surface = bitmap.surface();
  if (!surface) {
    return absl::InternalError("Bitmap has no SDL surface");
  }

  const int src_w = bitmap.width();
  const int src_h = bitmap.height();

  // Allocate RGBA output at target size.
  std::vector<uint8_t> rgba(static_cast<size_t>(out_w) * out_h * 4, 0xFF);

  // Nearest-neighbour scale: for each output pixel, sample the source.
  for (int oy = 0; oy < out_h; ++oy) {
    const int sy = oy * src_h / out_h;
    for (int ox = 0; ox < out_w; ++ox) {
      const int sx = ox * src_w / out_w;
      if (sx >= src_w || sy >= src_h)
        continue;
      const SDL_Color color = bitmap.ReadColor(sx, sy);

      const size_t base = static_cast<size_t>((oy * out_w + ox) * 4);
      rgba[base + 0] = color.r;
      rgba[base + 1] = color.g;
      rgba[base + 2] = color.b;
      rgba[base + 3] = color.a;
    }
  }

  return rgba;
}

void RenderService::ApplyOverlays(
    std::vector<uint8_t>& rgba, int width, int height, const zelda3::Room& room,
    uint32_t flags, float scale, const zelda3::RoomStateCollision* effective,
    bool room_state_collision,
    const std::vector<RenderPolyline>& annotation_lines) {
  HeadlessOverlayRenderer draw(rgba, width, height, scale);

  // Tile grid — draw first so other overlays paint on top.
  if (flags & RenderOverlay::kGrid) {
    for (int tx = 0; tx < 64; ++tx) {
      draw.DrawLine(static_cast<float>(tx * 8), 0, static_cast<float>(tx * 8),
                    511, 60, 60, 60, 80);
    }
    for (int ty = 0; ty < 64; ++ty) {
      draw.DrawLine(0, static_cast<float>(ty * 8), 511,
                    static_cast<float>(ty * 8), 60, 60, 60, 80);
    }
  }

  // Water classes — tint under the other overlays so outlines stay readable.
  if ((flags & RenderOverlay::kWater) && effective != nullptr) {
    const auto water = zelda3::ClassifyRoomWater(effective->maps);
    for (int ty = 0; ty < 64; ++ty) {
      for (int tx = 0; tx < 64; ++tx) {
        const auto c = WaterClassColor(water.at(tx, ty));
        if (c.a == 0)
          continue;
        draw.DrawFilledRect(static_cast<float>(tx * 8),
                            static_cast<float>(ty * 8), 8.0f, 8.0f, c.r, c.g,
                            c.b, c.a);
      }
    }
  }

  // A room state shows the collision the game ends up with on both maps: the
  // upper map (COLMAPA) where it is non-zero, else the lower map (COLMAPB).
  // Cells the state's run list wrote are outlined, including cells it cleared.
  const bool state_collision = room_state_collision && effective != nullptr &&
                               (flags & RenderOverlay::kCollision) != 0;
  if (state_collision) {
    for (int ty = 0; ty < 64; ++ty) {
      for (int tx = 0; tx < 64; ++tx) {
        const uint8_t upper = effective->maps.upper(tx, ty);
        const uint8_t val = upper != 0 ? upper : effective->maps.lower(tx, ty);
        const auto c = EffectiveCollisionColor(val);
        const float px = static_cast<float>(tx * 8);
        const float py = static_cast<float>(ty * 8);
        if (c.a != 0) {
          draw.DrawFilledRect(px, py, 8.0f, 8.0f, c.r, c.g, c.b, c.a);
        }
        const size_t cell = static_cast<size_t>(ty) * 64 + tx;
        if (effective->state_written.test(cell) ||
            effective->state_written.test(cell + zelda3::kCollisionMapTiles)) {
          draw.DrawRect(px, py, 8.0f, 8.0f, 255, 235, 60, 230);
        }
      }
    }
  }

  // Custom collision uses presence, including explicit floor overrides.
  if (!state_collision && ((flags & RenderOverlay::kCollision) ||
                           (flags & RenderOverlay::kTrack))) {
    const auto& cc = room.custom_collision();
    if (cc.has_data) {
      for (int ty = 0; ty < 64; ++ty) {
        for (int tx = 0; tx < 64; ++tx) {
          const size_t cell = static_cast<size_t>(ty) * 64 + tx;
          if (!cc.HasOverride(cell))
            continue;

          const uint8_t val = cc.tiles[cell];
          const bool is_track =
              (val >= 0xB0 && val <= 0xBE) || (val >= 0xD0 && val <= 0xD3);
          if (!(flags & RenderOverlay::kCollision) && !is_track)
            continue;

          // Workbench shows authored floor in green at 28% opacity.
          // Zero in an effective room-state map still means no fill.
          const auto c =
              val == 0 ? TileColor{60, 200, 105, 72} : CollisionColor(val);
          draw.DrawFilledRect(static_cast<float>(tx * 8),
                              static_cast<float>(ty * 8), 8.0f, 8.0f, c.r, c.g,
                              c.b, c.a);
        }
      }
    }
  }

  // Vanilla tile types — pit cells (type 0x20) from the room's attribute
  // maps: red where the upper map (COLMAPA, BG1) has a pit, orange where only
  // the lower map (COLMAPB, BG2) does. See dungeon-tile-types.
  if ((flags & RenderOverlay::kTileTypes) && rom_ != nullptr) {
    const auto maps = zelda3::ComputeRoomCollisionMaps(
        *rom_, zelda3::MakeRoomCollisionInput(room));
    for (int ty = 0; ty < 64; ++ty) {
      for (int tx = 0; tx < 64; ++tx) {
        const bool upper = maps.upper(tx, ty) == 0x20;
        const bool lower = maps.lower(tx, ty) == 0x20;
        if (!upper && !lower)
          continue;
        draw.DrawFilledRect(static_cast<float>(tx * 8),
                            static_cast<float>(ty * 8), 8.0f, 8.0f, 255,
                            upper ? 0 : 140, 0, 150);
      }
    }
  }

  // Objects — draw outline of each tile object's bounding rect.
  if (flags & RenderOverlay::kObjects) {
    for (const auto& obj : room.GetTileObjects()) {
      const float px = static_cast<float>(obj.x() * 8);
      const float py = static_cast<float>(obj.y() * 8);
      const float pw =
          static_cast<float>(std::max(1, static_cast<int>(obj.width_)) * 8);
      const float ph =
          static_cast<float>(std::max(1, static_cast<int>(obj.height_)) * 8);
      draw.DrawRect(px, py, pw, ph, 255, 200, 0, 200);
    }
  }

  // Sprites — filled square at sprite tile position; optional ID+name labels.
  if ((flags & RenderOverlay::kSprites) ||
      (flags & RenderOverlay::kSpriteLabels)) {
    for (const auto& spr : room.GetSprites()) {
      // Sprite nx/ny are in 16px units (2 tiles per unit).
      const float px = static_cast<float>(spr.nx() * 16);
      const float py = static_cast<float>(spr.ny() * 16);
      draw.DrawFilledRect(px, py, 16.0f, 16.0f, 255, 60, 60, 120);
      draw.DrawRect(px, py, 16.0f, 16.0f, 255, 60, 60, 230);
      if (flags & RenderOverlay::kSpriteLabels) {
        std::string name = zelda3::GetSpriteLabel(spr.id());
        if (name.length() > 14) {
          name = name.substr(0, 12) + "..";
        }
        const std::string label =
            absl::StrFormat("%02X %s", spr.id() & 0xFF, name.c_str());
        draw.DrawLabel(px, std::max(0.0f, py - 16.0f), label, 255, 220, 220);
      }
    }
  }

  // Camera quadrant boundaries — two lines bisecting the room.
  if (flags & RenderOverlay::kCameraQuads) {
    draw.DrawLine(256, 0, 256, 511, 200, 200, 255, 120);
    draw.DrawLine(0, 256, 511, 256, 200, 200, 255, 120);
  }

  // Annotations — drawn last so a mark is never hidden by another overlay.
  // DrawLine is one output pixel wide, so each segment is drawn as a dark
  // band with a bright core that stays readable on any room palette. The
  // offsets are in output pixels, so the band has no gaps at any scale.
  if (flags & RenderOverlay::kAnnotations && scale > 0.0f) {
    const int core = std::max(1, static_cast<int>(std::lround(scale)));
    const float step = 1.0f / scale;
    const auto draw_band = [&draw, step](const RenderPolyline& line,
                                         int half_width, uint8_t r, uint8_t g,
                                         uint8_t b) {
      for (size_t i = 1; i < line.size(); ++i) {
        for (int dy = -half_width; dy <= half_width; ++dy) {
          for (int dx = -half_width; dx <= half_width; ++dx) {
            draw.DrawLine(line[i - 1].first + dx * step,
                          line[i - 1].second + dy * step,
                          line[i].first + dx * step, line[i].second + dy * step,
                          r, g, b, 255);
          }
        }
      }
    };
    for (const auto& line : annotation_lines) {
      draw_band(line, core + 1, 20, 20, 20);
    }
    for (const auto& line : annotation_lines) {
      draw_band(line, core, 255, 64, 200);
    }
  }
}

#ifdef YAZE_CLI_HAS_PNG
absl::StatusOr<std::vector<uint8_t>> RenderService::EncodePng(
    const std::vector<uint8_t>& rgba, int width, int height) {
  png_structp png =
      png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
  if (!png)
    return absl::InternalError("png_create_write_struct failed");

  png_infop info = png_create_info_struct(png);
  if (!info) {
    png_destroy_write_struct(&png, nullptr);
    return absl::InternalError("png_create_info_struct failed");
  }

  std::vector<uint8_t> output;
  PngCtx ctx{&output};

  if (setjmp(png_jmpbuf(png))) {
    png_destroy_write_struct(&png, &info);
    return absl::InternalError("PNG encoding error");
  }

  png_set_write_fn(png, &ctx, PngWrite, PngFlush);
  png_set_IHDR(png, info, static_cast<uint32_t>(width),
               static_cast<uint32_t>(height), 8, PNG_COLOR_TYPE_RGBA,
               PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
               PNG_FILTER_TYPE_DEFAULT);
  png_write_info(png, info);

  std::vector<png_bytep> rows(static_cast<size_t>(height));
  for (int row = 0; row < height; ++row) {
    rows[static_cast<size_t>(row)] = const_cast<png_bytep>(
        rgba.data() + static_cast<size_t>(row) * width * 4);
  }
  png_write_image(png, rows.data());
  png_write_end(png, nullptr);
  png_destroy_write_struct(&png, &info);

  return output;
}
#else
absl::StatusOr<std::vector<uint8_t>> RenderService::EncodePng(
    const std::vector<uint8_t>& rgba, int width, int height) {
  return util::EncodeRgbaPng(width, height, rgba);
}
#endif

}  // namespace service
}  // namespace app
}  // namespace yaze
