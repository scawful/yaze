#include "app/editor/graphics/graphics_edit_context.h"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/str_format.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/sheet_role_palette_table.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/object_parser.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::editor {

namespace {

auto ObjectIdentity(const zelda3::RoomObject& object) {
  return std::make_tuple(object.id_, object.x_, object.y_, object.size_,
                         object.GetLayerValue(), object.all_bgs_, object.lit_,
                         object.options(), object.block_behavior_layer(),
                         object.torch_reserved_bit());
}

absl::StatusOr<std::vector<zelda3::ObjectDrawer::TileTrace>> TraceObjectPattern(
    const zelda3::Room& room, const zelda3::RoomObject& object,
    std::string& limitation) {
  const auto& objects = room.GetTileObjects();
  const auto identity = ObjectIdentity(object);
  std::optional<size_t> selected;
  for (size_t i = 0; i < objects.size(); ++i) {
    if (ObjectIdentity(objects[i]) != identity) {
      continue;
    }
    if (selected) {
      return absl::FailedPreconditionError(
          "Object pattern geometry requires an unambiguous placement");
    }
    selected = i;
  }

  zelda3::ObjectDrawer drawer(room.rom(), room.id(),
                              room.get_gfx_buffer().data());
  drawer.SetRoomTag2(static_cast<int>(room.tag2()));
  drawer.SetRoomFloorGraphics(room.floor1(), room.floor2());
  drawer.SetAbyssWorldPreview(room.abyss_world_preview());
  drawer.SetBG1RevealMaskSource(gfx::BG1RevealMaskSource::kBG2Objects);
  std::vector<zelda3::ObjectDrawer::TileTrace> trace;
  gfx::PaletteGroup palette;
  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512);
  if (!selected) {
    limitation =
        "Unplaced catalog pattern uses standalone geometry; room "
        "layout and preceding objects are not part of that pattern.";
    auto rendered = object;
    rendered.SetRom(room.rom());
    rendered.layer_ = zelda3::MapRoomObjectListIndexToDrawLayer(
        std::min<uint8_t>(object.GetLayerValue(), 2));
    drawer.SetTraceCollector(&trace, /*trace_only=*/true);
    const auto status =
        drawer.DrawObject(rendered, bg1, bg2, palette, room.GetDungeonState());
    if (!status.ok()) {
      return status;
    }
    return trace;
  }
  if (!zelda3::UsesRoomObjectStream(objects[*selected])) {
    return absl::UnimplementedError(
        "Special-table object pattern geometry uses a separate room pass");
  }

  // Match BuildObjectTraceReport: layout words plus the primary -> BG2 -> BG1
  // stream prefix determine conditional caps and edges. Rendering the prefix
  // records object coverage, even when a prior glyph is visually transparent.
  gfx::BackgroundBuffer layout_bg1(512, 512), layout_bg2(512, 512);
  const absl::Cleanup retire = [&] {
    for (auto* buffer : {&bg1, &bg2, &layout_bg1, &layout_bg2}) {
      gfx::Arena::Get().RetireBitmap(buffer->bitmap());
    }
  };
  for (auto* buffer : {&bg1, &bg2}) {
    buffer->EnsureBitmapInitialized();
    buffer->bitmap().Fill(255);
    buffer->ClearBuffer();
  }
  layout_bg1.buffer() = room.bg1_buffer().buffer();
  layout_bg2.buffer() = room.bg2_buffer().buffer();
  for (uint8_t pass = 0; pass < 3; ++pass) {
    for (size_t i = 0; i < objects.size(); ++i) {
      const auto& stored = objects[i];
      const auto list = std::min<uint8_t>(stored.GetLayerValue(), 2);
      if (!zelda3::UsesRoomObjectStream(stored) || list != pass) {
        continue;
      }
      auto rendered = stored;
      rendered.SetRom(room.rom());
      rendered.layer_ = zelda3::MapRoomObjectListIndexToDrawLayer(list);
      if (i == *selected) {
        drawer.SetTraceCollector(&trace, /*trace_only=*/false);
      }
      const auto status =
          drawer.DrawObject(rendered, bg1, bg2, palette, room.GetDungeonState(),
                            &layout_bg1, &layout_bg2);
      if (!status.ok()) {
        return status;
      }
      if (i == *selected) {
        drawer.ClearTraceCollector();
        return trace;
      }
    }
  }
  return absl::FailedPreconditionError("Selected object was not replayed");
}

}  // namespace

std::string GraphicsEditTarget::FormatBadge() const {
  if (is_4bpp_preview) {
    return "[4BPP · 0-15 · Project Preview]";
  }
  return absl::StrFormat("[3BPP · 0-7 %s · Sheet $%02X]",
                         IsHighHalf3bpp() ? "Hi" : "Lo", sheet_id);
}

std::string GraphicsEditTarget::SourceOrientationLabel() const {
  constexpr const char* kLabels[] = {"Unflipped", "Horizontal", "Vertical",
                                     "Horizontal + vertical"};
  std::string label;
  for (int orientation = 0; orientation < 4; ++orientation) {
    if ((source_orientation_mask & (1 << orientation)) == 0) {
      continue;
    }
    if (!label.empty()) {
      label += ", ";
    }
    label += kLabels[orientation];
  }
  return label;
}

absl::Status ValidateGraphicsPaletteAddressing(const GraphicsEditTarget& target,
                                               const zelda3::GameData* owner) {
  if (!target.writable_palette)
    return absl::UnimplementedError(target.palette_address_limitation);
  const auto& binding = *target.writable_palette;
  if (!owner || binding.owner != owner)
    return absl::FailedPreconditionError("Palette address session mismatch");
  if (binding.colors[0] || target.palette.size() != 8 || binding.row < 2 ||
      binding.row >= 8 ||
      (binding.half_offset != 0 && binding.half_offset != 8)) {
    return absl::FailedPreconditionError("Invalid raw palette address mapping");
  }
  for (int raw = 1; raw < 8; ++raw) {
    if (!binding.colors[raw])
      return absl::FailedPreconditionError("Nonzero palette index is unmapped");
    auto color = zelda3::ReadPaletteColor(*owner, *binding.colors[raw]);
    if (!color.ok())
      return color.status();
    const auto expected = color->rom_color();
    const auto displayed = target.palette[raw].rom_color();
    if (expected.red != displayed.red || expected.green != displayed.green ||
        expected.blue != displayed.blue) {
      return absl::FailedPreconditionError(
          "Displayed palette differs from its writable source; refresh the "
          "source");
    }
  }
  return absl::OkStatus();
}

void ResolveGraphicsPaletteAddressing(
    GraphicsEditTarget& target, const zelda3::GameData* owner,
    const zelda3::PaletteAddressMap& addresses, int row, int half_offset) {
  target.writable_palette.reset();
  target.palette_address_limitation =
      row < 2 ? "HUD palette addressing is unavailable for this operation."
              : "Animated, overridden or unresolved palette source has no "
                "writable mapping.";
  if (!owner || row < 0 || row >= 8 || (half_offset != 0 && half_offset != 8))
    return;
  GraphicsPaletteAddressing binding;
  binding.owner = owner;
  binding.row = static_cast<uint8_t>(row);
  binding.half_offset = static_cast<uint8_t>(half_offset);
  for (int raw = 1; raw < 8; ++raw) {
    binding.colors[raw] = addresses[row * 16 + half_offset + raw];
    if (!binding.colors[raw])
      return;
  }
  target.writable_palette = std::move(binding);
  const auto status = ValidateGraphicsPaletteAddressing(target, owner);
  if (!status.ok()) {
    target.writable_palette.reset();
    target.palette_address_limitation = std::string(status.message());
    return;
  }
  target.palette_address_limitation.clear();
}

absl::Status UpdateGraphicsContextPalettes(GraphicsEditContext& context,
                                           GraphicsEditContext refreshed) {
  if (context.owner != refreshed.owner ||
      context.targets.size() != refreshed.targets.size()) {
    return absl::FailedPreconditionError(
        "Graphics source changed; reopen Edit Graphics from the source.");
  }
  for (size_t i = 0; i < context.targets.size(); ++i) {
    const auto& old = context.targets[i];
    const auto& next = refreshed.targets[i];
    if (old.sheet_id != next.sheet_id || old.tile_index != next.tile_index ||
        old.label != next.label ||
        old.is_4bpp_preview != next.is_4bpp_preview ||
        old.preview_character_id != next.preview_character_id ||
        old.source_orientation_mask != next.source_orientation_mask ||
        (next.palette.size() != 8 && next.palette.size() != 16)) {
      return absl::FailedPreconditionError(
          "Graphics source changed; reopen Edit Graphics from the source.");
    }
    if (next.writable_palette) {
      const auto status =
          ValidateGraphicsPaletteAddressing(next, refreshed.owner);
      if (!status.ok())
        return status;
    }
  }
  for (size_t i = 0; i < context.targets.size(); ++i) {
    context.targets[i].writable_palette =
        std::move(refreshed.targets[i].writable_palette);
    context.targets[i].palette_address_limitation =
        std::move(refreshed.targets[i].palette_address_limitation);
    context.targets[i].palette = std::move(refreshed.targets[i].palette);
  }
  context.resolved = std::move(refreshed.resolved);
  return absl::OkStatus();
}

namespace {

absl::Status PopulateDungeonTargetsAndCells(
    GraphicsEditContext& context, const zelda3::Room& room,
    const zelda3::GameData* owner, std::span<const gfx::TileInfo> tiles,
    const std::vector<zelda3::ObjectDrawer::TileTrace>* traced) {
  const auto& colors = room.rendered_palette();
  const auto blocks = room.blocks();
  std::map<std::pair<uint16_t, uint8_t>, size_t> target_indices;
  for (const auto& tile : tiles) {
    if (tile.id_ >= 512 || tile.palette_ >= 8 ||
        (tile.id_ >= 0x1B0 && tile.id_ < 0x1D0)) {
      if (!context.limitation.empty()) {
        context.limitation += " ";
      }
      context.limitation +=
          "Animated or unmapped tiles are omitted from pixel editing.";
      continue;
    }
    const uint8_t orientation =
        (tile.horizontal_mirror_ ? 1 : 0) | (tile.vertical_mirror_ ? 2 : 0);
    const uint8_t orientation_bit = 1 << orientation;
    const auto [entry, inserted] = target_indices.emplace(
        std::make_pair(tile.id_, tile.palette_), context.targets.size());
    if (!inserted) {
      context.targets[entry->second].source_orientation_mask |= orientation_bit;
      continue;
    }
    const int slot = tile.id_ / 64;
    const int offset = tile.palette_ * 16;
    if (colors.size() < static_cast<size_t>(offset + 16)) {
      return absl::FailedPreconditionError("Room palette is not rendered");
    }
    const int half = room.BackgroundPaletteOffset(slot);
    std::vector<gfx::SnesColor> palette;
    for (int index = 0; index < 8; ++index) {
      const auto& color = colors[offset + (index == 0 ? 0 : half + index)];
      palette.emplace_back(color.r, color.g, color.b);
    }
    context.targets.push_back({
        .sheet_id = blocks[slot],
        .tile_index = static_cast<uint16_t>(tile.id_ % 64),
        .label = absl::StrFormat("Tile %03X / slot %d / sheet %02X / row %d %s",
                                 tile.id_, slot, blocks[slot], tile.palette_,
                                 half == 8 ? "right" : "left"),
        .palette = gfx::SnesPalette(palette),
        .source_orientation_mask = orientation_bit,
    });
    ResolveGraphicsPaletteAddressing(context.targets.back(), owner,
                                     room.rendered_palette_addresses(),
                                     tile.palette_, half);
  }
  if (context.targets.empty()) {
    return absl::UnimplementedError(
        "This object's tiles do not yet have an editable graphics source");
  }
  if (traced != nullptr && !traced->empty()) {
    int min_x = std::numeric_limits<int>::max();
    int min_y = min_x;
    int max_x = std::numeric_limits<int>::min();
    int max_y = max_x;
    for (const auto& cell : *traced) {
      min_x = std::min(min_x, static_cast<int>(cell.x_tile));
      min_y = std::min(min_y, static_cast<int>(cell.y_tile));
      max_x = std::max(max_x, static_cast<int>(cell.x_tile));
      max_y = std::max(max_y, static_cast<int>(cell.y_tile));
    }
    context.pattern_width = (max_x - min_x + 1) * 8;
    context.pattern_height = (max_y - min_y + 1) * 8;
    std::set<std::tuple<int, int, size_t, bool, bool>> seen;
    for (const auto& cell : *traced) {
      const uint8_t palette = (cell.flags >> 3) & 7;
      const auto target = target_indices.find({cell.tile_id, palette});
      if (target == target_indices.end()) {
        continue;
      }
      const int x = cell.x_tile - min_x;
      const int y = cell.y_tile - min_y;
      const bool h = (cell.flags & 1) != 0;
      const bool v = (cell.flags & 2) != 0;
      if (seen.emplace(x, y, target->second, h, v).second) {
        context.pattern_cells.push_back({x, y, target->second, h, v});
      }
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<GraphicsEditContext> MakeDungeonGraphicsEditContext(
    const zelda3::Room& room, const zelda3::RoomObject& object,
    const zelda3::GameData* owner) {
  if (!owner || room.game_data() != owner) {
    return absl::FailedPreconditionError("Dungeon graphics session mismatch");
  }
  auto tiles = object.GetTiles();
  if (!tiles.ok()) {
    return tiles.status();
  }
  const auto patterns = zelda3::CustomObjectManager::Get().GetTilePatterns();
  if (!patterns.ok())
    return patterns.status();
  std::vector<gfx::TileInfo> source_tiles;
  if (*patterns && !zelda3::HasActiveCustomObjectOverride(object)) {
    auto parsed = zelda3::ObjectParser(room.rom(), patterns->get())
                      .ParseObject(object.id_);
    if (!parsed.ok())
      return parsed.status();
    source_tiles = std::move(*parsed);
    tiles = std::span<const gfx::TileInfo>(source_tiles);
  }
  GraphicsEditContext context;
  context.owner = owner;
  context.label =
      absl::StrFormat("Room %03X / Object %03X / Main %02X", room.id(),
                      object.id_, room.resolved_main_blockset());
  context.resolved = zelda3::DescribeDungeonGraphicsContext(room);
  context.drawing_description = zelda3::ObjectRenderRoutingDisplayLabel(
      zelda3::GetEffectiveObjectLayerSemantics(object));
  auto traced = TraceObjectPattern(room, object, context.limitation);
  if (!traced.ok()) {
    context.limitation = std::string(traced.status().message());
  }
  // Actual writes can select room-floor or state-dependent payloads that are
  // absent from the object's generic recipe. Attribute targets from the trace
  // so imported art never falls back to a different physical source glyph.
  std::vector<gfx::TileInfo> drawn_tiles;
  if (traced.ok() && !traced->empty()) {
    for (const auto& cell : *traced) {
      gfx::TileInfo tile;
      tile.id_ = cell.tile_id;
      tile.palette_ = (cell.flags >> 3) & 7;
      tile.horizontal_mirror_ = (cell.flags & 1) != 0;
      tile.vertical_mirror_ = (cell.flags & 2) != 0;
      tile.over_ = (cell.flags & 4) != 0;
      drawn_tiles.push_back(tile);
    }
    tiles = std::span<const gfx::TileInfo>(drawn_tiles);
  }
  const std::vector<zelda3::ObjectDrawer::TileTrace>* trace_ptr =
      traced.ok() ? &(*traced) : nullptr;
  auto status =
      PopulateDungeonTargetsAndCells(context, room, owner, *tiles, trace_ptr);
  if (!status.ok()) {
    return status;
  }
  return context;
}

absl::StatusOr<GraphicsEditContext> MakeDungeonDoorGraphicsEditContext(
    const zelda3::Room& room, const zelda3::Room::Door& door,
    const void* owner) {
  const auto* gd = static_cast<const zelda3::GameData*>(owner);
  if (!gd || room.game_data() != gd) {
    return absl::FailedPreconditionError("Dungeon graphics session mismatch");
  }
  if (!room.rom() || !room.rom()->is_loaded()) {
    return absl::FailedPreconditionError(
        "ROM must be loaded to resolve dungeon door tiles");
  }

  int door_index = 0;
  const auto& doors = room.GetDoors();
  for (size_t i = 0; i < doors.size(); ++i) {
    if (doors[i].position == door.position && doors[i].type == door.type &&
        doors[i].direction == door.direction) {
      door_index = static_cast<int>(i);
      break;
    }
  }

  zelda3::ObjectDrawer drawer(room.rom(), room.id(),
                              room.get_gfx_buffer().data());
  drawer.SetRoomTag2(static_cast<int>(room.tag2()));
  drawer.SetRoomFloorGraphics(room.floor1(), room.floor2());
  zelda3::ObjectDrawer::DoorDef def{door.type, door.direction, door.position};
  const auto traced =
      drawer.TraceDoorTiles(def, door_index, room.GetDungeonState());
  if (traced.empty()) {
    return absl::UnimplementedError(
        "This door does not yet have an editable graphics source");
  }

  std::vector<gfx::TileInfo> drawn_tiles;
  drawn_tiles.reserve(traced.size());
  for (const auto& cell : traced) {
    gfx::TileInfo tile;
    tile.id_ = cell.tile_id;
    tile.palette_ = (cell.flags >> 3) & 7;
    tile.horizontal_mirror_ = (cell.flags & 1) != 0;
    tile.vertical_mirror_ = (cell.flags & 2) != 0;
    tile.over_ = (cell.flags & 4) != 0;
    drawn_tiles.push_back(tile);
  }

  GraphicsEditContext context;
  context.owner = gd;
  context.label = absl::StrFormat(
      "Room %03X / Door %s (%s) / Main %02X", room.id(), door.GetTypeName(),
      door.GetDirectionName(), room.resolved_main_blockset());
  context.resolved = zelda3::DescribeDungeonGraphicsContext(room);
  context.drawing_description = absl::StrFormat(
      "%s Door (%s)", door.GetDirectionName(), door.GetTypeName());
  auto status =
      PopulateDungeonTargetsAndCells(context, room, gd, drawn_tiles, &traced);
  if (!status.ok()) {
    return status;
  }
  return context;
}

namespace {

const char* OverworldSlotRoleLabel(int slot) {
  switch (gfx::RoleForBlocksetSlot(slot)) {
    case gfx::SheetRole::kOverworldMain:
      return "Main";
    case gfx::SheetRole::kOverworldGfx:
      return "Ground";
    case gfx::SheetRole::kOverworldAreaAux1:
      return "Aux 1";
    case gfx::SheetRole::kOverworldAreaAux2:
      return "Aux 2";
    case gfx::SheetRole::kOverworldAnimated:
      return "Animated";
    default:
      return "Static";
  }
}

const char* DungeonSlotRoleLabel(int slot) {
  if (slot < 3) {
    return "Main";
  }
  if (slot < 7) {
    return "Room";
  }
  if (slot == 7) {
    return "Main/anim";
  }
  if (slot < 12) {
    return "Fixed sprite";
  }
  return "Spriteset";
}

bool ValidateEditable3bppSheet(const zelda3::GameData* owner,
                               uint16_t sheet_id) {
  return owner != nullptr && sheet_id != 0xFF &&
         sheet_id < zelda3::kNumGfxSheets &&
         zelda3::GetGfxSheetStorageKind(sheet_id) !=
             zelda3::GfxSheetStorageKind::kCompressed2bpp &&
         owner->sheet_store.HasSheet(sheet_id);
}

}  // namespace

absl::StatusOr<GraphicsEditContext> MakeOverworldSlotGraphicsEditContext(
    const zelda3::OverworldMap& map, int slot, const zelda3::GameData* owner,
    std::optional<int> palette_row_override) {
  if (owner == nullptr || (map.game_data() && map.game_data() != owner)) {
    return absl::FailedPreconditionError("Overworld graphics session mismatch");
  }
  if (slot < 0 || slot >= 8) {
    return absl::InvalidArgumentError(
        "Overworld graphics slot must be between 0 and 7");
  }
  const uint16_t sheet_id = map.static_graphics(slot);
  if (!map.GraphicsSlotHasSource(slot) ||
      !ValidateEditable3bppSheet(owner, sheet_id)) {
    return absl::UnimplementedError(
        "This overworld slot has no loaded editable 3bpp sheet");
  }

  const gfx::SheetRole role = gfx::RoleForBlocksetSlot(slot);
  const int default_row =
      static_cast<int>(gfx::DefaultBindingFor(role).cgram_base_row);
  const int row = palette_row_override.value_or(default_row);
  if (row < 0 || row >= 8) {
    return absl::InvalidArgumentError(
        "Overworld palette row must be between 0 and 7");
  }

  const int half_offset =
      zelda3::OverworldMap::SlotUsesHighPaletteHalf(slot) ? 8 : 0;
  const auto& colors = map.current_palette();
  const size_t row_base = static_cast<size_t>(row) * 16;
  if (colors.size() < row_base + 16) {
    return absl::FailedPreconditionError(
        "Selected overworld map palette is not resolved");
  }

  std::vector<gfx::SnesColor> display_colors;
  display_colors.reserve(8);
  gfx::SnesColor transparent = colors[row_base];
  transparent.set_transparent(true);
  display_colors.push_back(transparent);
  for (int i = 1; i < 8; ++i) {
    gfx::SnesColor color =
        colors[row_base + static_cast<size_t>(half_offset + i)];
    color.set_transparent(false);
    display_colors.push_back(color);
  }

  const char* role_name = OverworldSlotRoleLabel(slot);
  GraphicsEditTarget target{
      .sheet_id = sheet_id,
      .tile_index = 0,
      .label = absl::StrFormat("Slot %d (%s) / Sheet %02X / row %d %s", slot,
                               role_name, sheet_id, row,
                               half_offset == 8 ? "right" : "left"),
      .palette = gfx::SnesPalette(std::move(display_colors)),
  };
  if (map.game_data() == owner) {
    ResolveGraphicsPaletteAddressing(target, owner, map.palette_addresses(),
                                     row, half_offset);
  }

  GraphicsEditContext context;
  context.owner = owner;
  context.label = absl::StrFormat(
      "Map %02X (area %02X) / Slot %d (%s) / Sheet %02X", map.index(),
      map.area_graphics(), slot, role_name, sheet_id);
  context.resolved = zelda3::DescribeOverworldGraphicsContext(map);
  if (slot == 7) {
    context.limitation =
        "Slot 7 upper tiles (00-1F) use animated frames in-game; edits modify "
        "the assigned sheet directly.";
  }
  context.drawing_description =
      absl::StrFormat("Map %02X Slot %d (%s)", map.index(), slot, role_name);
  context.targets.push_back(std::move(target));
  return context;
}

absl::StatusOr<GraphicsEditContext> MakeDungeonSlotGraphicsEditContext(
    const zelda3::Room& room, int slot, const zelda3::GameData* owner,
    std::optional<int> palette_row_override) {
  if (owner == nullptr || (room.game_data() && room.game_data() != owner)) {
    return absl::FailedPreconditionError("Dungeon graphics session mismatch");
  }
  if (slot < 0 || slot >= 16) {
    return absl::InvalidArgumentError(
        "Dungeon graphics slot must be between 0 and 15");
  }
  const uint16_t sheet_id = room.blocks()[static_cast<size_t>(slot)];
  if (!ValidateEditable3bppSheet(owner, sheet_id)) {
    return absl::UnimplementedError(
        "This room slot has no loaded editable 3bpp sheet");
  }

  const char* role_name = DungeonSlotRoleLabel(slot);
  GraphicsEditTarget target;
  target.sheet_id = sheet_id;
  target.tile_index = 0;

  if (slot < 8) {
    const int row = palette_row_override.value_or(2);
    if (row < 0 || row >= 8) {
      return absl::InvalidArgumentError(
          "Dungeon BG palette row must be between 0 and 7");
    }
    const int half_offset = room.BackgroundPaletteOffset(slot);
    std::vector<gfx::SnesColor> display_colors;
    display_colors.reserve(8);
    const auto& rendered = room.rendered_palette();
    const size_t row_base = static_cast<size_t>(row) * 16;
    if (rendered.size() >= row_base + 16) {
      gfx::SnesColor transparent(rendered[row_base].r, rendered[row_base].g,
                                 rendered[row_base].b);
      transparent.set_transparent(true);
      display_colors.push_back(transparent);
      for (int i = 1; i < 8; ++i) {
        const auto& c =
            rendered[row_base + static_cast<size_t>(half_offset + i)];
        gfx::SnesColor color(c.r, c.g, c.b);
        color.set_transparent(false);
        display_colors.push_back(color);
      }
    } else {
      const gfx::SnesPalette fallback = room.ResolveActiveDungeonPalette();
      if (row < 2 || fallback.size() < static_cast<size_t>((row - 1) * 15)) {
        return absl::FailedPreconditionError("Room palette is not resolved");
      }
      gfx::SnesColor transparent(uint16_t{0});
      transparent.set_transparent(true);
      display_colors.push_back(transparent);
      const size_t base = static_cast<size_t>(row - 2) * 15;
      for (int i = 1; i < 8; ++i) {
        gfx::SnesColor color =
            fallback[base + static_cast<size_t>(half_offset + i - 1)];
        color.set_transparent(false);
        display_colors.push_back(color);
      }
    }

    target.label = absl::StrFormat("Slot %02d (%s) / Sheet %02X / row %d %s",
                                   slot, role_name, sheet_id, row,
                                   half_offset == 8 ? "right" : "left");
    target.palette = gfx::SnesPalette(std::move(display_colors));
    if (room.game_data() == owner) {
      ResolveGraphicsPaletteAddressing(
          target, owner, room.rendered_palette_addresses(), row, half_offset);
    }
  } else {
    const int default_row = slot < 12    ? 9
                            : slot == 12 ? 8
                            : slot == 13 ? 13
                                         : 14;
    const int row = palette_row_override.value_or(default_row);
    if (row < 8 || row >= 16) {
      return absl::InvalidArgumentError(
          "Dungeon sprite palette row must be between 8 and 15");
    }
    const int half_offset = 0;
    const auto sprite_cgram =
        zelda3::BuildDungeonSpriteRenderPalette(room, owner);
    const size_t row_base = static_cast<size_t>(row) * 16;
    std::vector<gfx::SnesColor> display_colors;
    display_colors.reserve(8);
    gfx::SnesColor transparent(sprite_cgram[row_base].r,
                               sprite_cgram[row_base].g,
                               sprite_cgram[row_base].b);
    transparent.set_transparent(true);
    display_colors.push_back(transparent);
    for (int i = 1; i < 8; ++i) {
      const auto& c =
          sprite_cgram[row_base + static_cast<size_t>(half_offset + i)];
      gfx::SnesColor color(c.r, c.g, c.b);
      color.set_transparent(false);
      display_colors.push_back(color);
    }

    target.label =
        absl::StrFormat("Slot %02d (%s) / Sheet %02X / sprite row %d", slot,
                        role_name, sheet_id, row - 8);
    target.palette = gfx::SnesPalette(std::move(display_colors));
    target.palette_address_limitation =
        "Sprite slot palettes come from the room paletteset/global sprite "
        "groups and are read-only from pixel context.";
  }

  GraphicsEditContext context;
  context.owner = owner;
  context.label = absl::StrFormat("Room %03X / Slot %02d (%s) / Sheet %02X",
                                  room.id(), slot, role_name, sheet_id);
  context.resolved = zelda3::DescribeDungeonGraphicsContext(room);
  context.drawing_description =
      absl::StrFormat("Room %03X Slot %02d (%s)", room.id(), slot, role_name);
  context.targets.push_back(std::move(target));
  return context;
}

}  // namespace yaze::editor
