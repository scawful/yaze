#include "app/editor/overworld/painting/tile_painting_manager.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/painting/tile_brush_preview.h"
#include "app/editor/overworld/tile16/tile16_edit_types.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/canvas/canvas_usage_tracker.h"
#include "app/gui/core/color.h"
#include "app/gui/core/draw_sampling.h"
#include "app/gui/core/theme_manager.h"
#include "util/log.h"

namespace yaze::editor {
namespace {

constexpr int kTilesPerMap = kOverworldMapSize / kTile16Size;

bool SamePreviewPalette(const gfx::SnesPalette& left,
                        const gfx::SnesPalette& right) {
  if (left != right)
    return false;
  for (size_t i = 0; i < left.size(); ++i) {
    if (left[i].is_transparent() != right[i].is_transparent())
      return false;
  }
  return true;
}

// The map can rebuild a Tile16 in place between hover and mouse-down.
// Compare only painted pixels, using the padded preview's actual stride.
bool StampPixelsMatch(const TileBrush& stamp, const gfx::Bitmap& image,
                      const std::vector<uint8_t>& atlas) {
  const auto& pixels = image.vector();
  if (image.width() < stamp.width * 16 || image.height() < stamp.height * 16 ||
      pixels.size() < static_cast<size_t>(image.width()) * image.height())
    return false;
  for (int y = 0; y < stamp.height; ++y) {
    for (int x = 0; x < stamp.width; ++x) {
      const int tile = stamp.at(x, y);
      if (TileBrush::IsTransparent(tile))
        continue;
      const size_t src = static_cast<size_t>(tile / 8) * 2048 + (tile % 8) * 16;
      if (src + 15 * 128 + 16 > atlas.size())
        return false;
      for (int row = 0; row < 16; ++row) {
        const auto first = atlas.begin() + src + row * 128;
        const auto shown =
            pixels.begin() + (y * 16 + row) * image.width() + x * 16;
        if (!std::equal(first, first + 16, shown))
          return false;
      }
    }
  }
  return true;
}

bool PreviewUploadReady(const gfx::Bitmap& image) {
  using Command = gfx::Arena::TextureCommandType;
  const auto& arena = gfx::Arena::Get();
  return image.is_active() && image.texture() &&
         !arena.HasPendingTextureCommand(Command::CREATE, &image) &&
         !arena.HasPendingTextureCommand(Command::UPDATE, &image) &&
         !arena.HasPendingTextureCommand(Command::DESTROY, &image);
}

// Scratch may outlive the painting manager. Recreating the manager must not
// let an old stamp claim the first selection made by the new manager.
uint64_t NextBrushSelectionId() {
  static std::atomic<uint64_t> next{1};
  return next.fetch_add(1, std::memory_order_relaxed);
}

int AllocatedRowsForMapCount(int world, int map_count) {
  const int world_start = OverworldCanvasLayout::WorldStartMap(
      std::clamp(world, 0, kOverworldWorldCount - 1));
  return (std::clamp(map_count - world_start, 0, kOverworldMapsPerWorld) + 7) /
         8;
}

int MapIndexForGridPosition(int world, int map_x, int map_y) {
  return OverworldCanvasLayout::MapIdFromLocal(world, map_x, map_y);
}

}  // namespace

TilePaintingManager::TilePaintingManager(const TilePaintingDependencies& deps,
                                         const TilePaintingCallbacks& callbacks)
    : deps_(deps), callbacks_(callbacks) {}

void TilePaintingManager::SetTargetContext(gui::Canvas* canvas,
                                           int* current_world, int* current_map,
                                           bool transfer_selection) {
  if (canvas == nullptr || current_world == nullptr || current_map == nullptr) {
    return;
  }
  if (transfer_selection && deps_.ow_map_canvas != nullptr &&
      deps_.ow_map_canvas != canvas &&
      deps_.ow_map_canvas->select_rect_active() && brush_.valid()) {
    external_brush_active_ = true;
    deps_.ow_map_canvas->ClearSelection();
  }
  deps_.ow_map_canvas = canvas;
  deps_.current_world = current_world;
  deps_.current_map = current_map;
  ResetDragRepeat();
}

OverworldCanvasLayout TilePaintingManager::Layout() const {
  return callbacks_.canvas_layout ? callbacks_.canvas_layout()
                                  : OverworldCanvasLayout();
}

std::optional<TilePaintingManager::ResolvedCanvasTile>
TilePaintingManager::ResolveCanvasPoint(ImVec2 canvas_point) const {
  if (!std::isfinite(canvas_point.x) || !std::isfinite(canvas_point.y)) {
    return std::nullopt;
  }
  const OverworldCanvasLayout layout = Layout();
  const int displayed_maps = AllocatedRowsForWorld(2) == 8
                                 ? zelda3::kExpandedMapCount
                                 : deps_.overworld->materialized_map_count();
  const auto map_id =
      layout.MapAt(canvas_point, *deps_.current_world, displayed_maps);
  const auto world_point =
      layout.WorldLocalFromCanvas(canvas_point, *deps_.current_world);
  if (!map_id || !world_point) {
    return std::nullopt;
  }
  const TilePosition local_tile{
      static_cast<int>(std::floor(world_point->local_position.x / kTile16Size)),
      static_cast<int>(
          std::floor(world_point->local_position.y / kTile16Size))};
  if (!IsValidTileForWorld(world_point->world, local_tile)) {
    return std::nullopt;
  }
  return ResolvedCanvasTile{world_point->world, *map_id, local_tile};
}

std::optional<TilePaintingManager::ResolvedCanvasTile>
TilePaintingManager::ResolveHoveredCanvasTile() const {
  const auto& canvas = *deps_.ow_map_canvas;
  const float scale = canvas.global_scale() > 0 ? canvas.global_scale() : 1.0f;
  const ImVec2 origin(canvas.zero_point().x + canvas.scrolling().x,
                      canvas.zero_point().y + canvas.scrolling().y);
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  const float cx = (mouse.x - origin.x) / scale;
  const float cy = (mouse.y - origin.y) / scale;
  if (!ImGui::IsMousePosValid(&mouse) || !std::isfinite(cx) ||
      !std::isfinite(cy)) {
    return std::nullopt;
  }
  return ResolveCanvasPoint(ImVec2(cx, cy));
}

std::vector<std::vector<uint16_t>>& TilePaintingManager::WorldTiles() const {
  return deps_.overworld->GetMapTiles(*deps_.current_world);
}

TilePaintingManager::TilePosition TilePaintingManager::HoveredTile() const {
  const auto& canvas = *deps_.ow_map_canvas;
  const float scale = canvas.global_scale() > 0 ? canvas.global_scale() : 1.0f;
  const ImVec2 origin(canvas.zero_point().x + canvas.scrolling().x,
                      canvas.zero_point().y + canvas.scrolling().y);
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  const float x = (mouse.x - origin.x) / scale / kTile16Size;
  const float y = (mouse.y - origin.y) / scale / kTile16Size;
  if (!ImGui::IsMousePosValid(&mouse) || !std::isfinite(x) ||
      !std::isfinite(y)) {
    return {-256, -256};  // Outside even the largest valid brush footprint.
  }
  // Bound before converting to int; focus loss or extreme scrolling can supply
  // coordinates outside the integer range. Neither bound reaches a valid tile.
  return {static_cast<int>(std::floor(std::clamp(x, -256.0f, 512.0f))),
          static_cast<int>(std::floor(std::clamp(y, -256.0f, 512.0f)))};
}

int TilePaintingManager::AllocatedRowsForWorld(int world) const {
  return callbacks_.allocated_rows
             ? std::clamp(callbacks_.allocated_rows(world), 0, 8)
             : AllocatedRowsForMapCount(
                   world, deps_.overworld->materialized_map_count());
}

bool TilePaintingManager::IsValidMapGridPosition(int world, int map_x,
                                                 int map_y) const {
  return world >= 0 && world <= 2 && map_x >= 0 && map_x < 8 && map_y >= 0 &&
         map_y < AllocatedRowsForWorld(world);
}

bool TilePaintingManager::IsProjectTileForWorld(int world,
                                                TilePosition position) const {
  return callbacks_.is_project_tile &&
         callbacks_.is_project_tile(world, position.x, position.y);
}

bool TilePaintingManager::IsProjectTile(TilePosition position) const {
  return IsProjectTileForWorld(*deps_.current_world, position);
}

absl::StatusOr<uint16_t> TilePaintingManager::ReadWorldTile(
    int world, TilePosition position) const {
  if (position.x < 0 || position.y < 0 ||
      !IsValidMapGridPosition(world, position.x / kTilesPerMap,
                              position.y / kTilesPerMap)) {
    return absl::OutOfRangeError("Tile is outside the displayed world");
  }
  if (IsProjectTileForWorld(world, position)) {
    if (!callbacks_.read_project_tile)
      return absl::FailedPreconditionError("Project tile reader unavailable");
    return callbacks_.read_project_tile(world, position.x, position.y);
  }
  if (MapIndexForGridPosition(world, position.x / kTilesPerMap,
                              position.y / kTilesPerMap) >=
      deps_.overworld->materialized_map_count()) {
    return absl::OutOfRangeError("Tile is outside the ROM map model");
  }
  const auto& tiles = deps_.overworld->GetMapTiles(world);
  if (position.x >= static_cast<int>(tiles.size()) ||
      position.y >= static_cast<int>(tiles[position.x].size())) {
    return absl::OutOfRangeError("Tile is outside the loaded world");
  }
  return tiles[position.x][position.y];
}

std::optional<int> TilePaintingManager::MapIdAtGrid(int world, int gx,
                                                    int gy) const {
  if (gx < 0 || gy < 0 ||
      !IsValidMapGridPosition(world, gx / kTilesPerMap, gy / kTilesPerMap) ||
      IsProjectTileForWorld(world, {gx, gy})) {
    return std::nullopt;
  }
  const int id =
      MapIndexForGridPosition(world, gx / kTilesPerMap, gy / kTilesPerMap);
  if (id >= deps_.overworld->materialized_map_count())
    return std::nullopt;
  return id;
}

std::optional<int> TilePaintingManager::TileAtGrid(int world, int gx,
                                                   int gy) const {
  const auto tile = ReadWorldTile(world, {gx, gy});
  if (!tile.ok())
    return std::nullopt;
  return static_cast<int>(*tile);
}

absl::StatusOr<uint16_t> TilePaintingManager::ReadTile(
    TilePosition position) const {
  return ReadWorldTile(*deps_.current_world, position);
}

bool TilePaintingManager::IsValidTileForWorld(int world,
                                              TilePosition position) const {
  return ReadWorldTile(world, position).ok();
}

bool TilePaintingManager::IsValidTile(TilePosition position) const {
  return ReadTile(position).ok();
}

const TileBrush* TilePaintingManager::selection_brush() const {
  if (external_brush_active_ && brush_.valid()) {
    return &brush_;
  }
  return deps_.ow_map_canvas->select_rect_active() && brush_.valid() ? &brush_
                                                                     : nullptr;
}

void TilePaintingManager::SetSelectionBrush(TileBrush brush) {
  if (pending_stamp_map_)
    CancelActiveGesture();
  if (deps_.ow_map_canvas)
    deps_.ow_map_canvas->ClearSelection();
  by_destination_ = false;
  verified_eval_ = nullptr;  // raw/manual brush: never "verified"
  verified_preview_ = {};
  brush_ = std::move(brush);
  if (deps_.selected_tile16_ids) {
    *deps_.selected_tile16_ids = brush_.tile_ids;
  }
  external_brush_active_ = brush_.valid();
  selection_id_ = external_brush_active_ ? NextBrushSelectionId() : 0;
  if (selection_id_)
    last_selection_id_ = selection_id_;
  ResetDragRepeat();
}

void TilePaintingManager::SetVerifiedBrush(TileBrush brush,
                                           VerifiedEvaluator evaluator,
                                           bool by_destination) {
  if (!brush.valid() || !evaluator) {
    ClearSelectionBrush();
    return;
  }
  SetSelectionBrush(std::move(brush));
  by_destination_ = by_destination;
  verified_brush_ = brush_;
  verified_eval_ = std::move(evaluator);
  verified_last_denial_.clear();
  verified_last_headline_.clear();
}

bool TilePaintingManager::BrushIsVerified(const TileBrush& brush) const {
  return verified_eval_ && brush.width == verified_brush_.width &&
         brush.height == verified_brush_.height &&
         brush.tile_ids == verified_brush_.tile_ids;
}

// A reused pane can show the same grid cell at a new position after zoom,
// scroll or a layout switch. Only a visible, current preview arms a stamp.
std::array<float, 9> TilePaintingManager::DestinationViewport(int world) const {
  auto* canvas = deps_.ow_map_canvas;
  if (!canvas)
    return {};
  const auto origin = canvas->zero_point();
  const auto scroll = canvas->scrolling();
  const auto size = canvas->canvas_size();
  const auto block = Layout().BlockOrigin(world);
  return {origin.x,
          origin.y,
          scroll.x,
          scroll.y,
          size.x,
          size.y,
          canvas->global_scale(),
          block.x,
          block.y};
}

void TilePaintingManager::RecordVerifiedPreview(int world, TilePosition anchor,
                                                bool draw,
                                                ImVec2 block_origin_px) {
  if (!verified_eval_)
    return;
  const VerifiedVerdict v =
      verified_eval_(world, anchor, verified_brush_, verified_brush_.width,
                     verified_brush_.height, /*fresh=*/false);
  verified_preview_ = {true,
                       world,
                       anchor.x,
                       anchor.y,
                       v.fingerprint,
                       v.allowed,
                       ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : 0,
                       v.variant,
                       deps_.ow_map_canvas,
                       {},
                       std::nullopt,
                       {},
                       nullptr};
  if (by_destination_)
    verified_preview_.viewport = DestinationViewport(world);
  verified_last_headline_ = v.headline;
  if (!draw || deps_.ow_map_canvas == nullptr)
    return;
  auto& canvas = *deps_.ow_map_canvas;
  auto* dl = canvas.draw_list();
  if (dl == nullptr) {
    verified_preview_.valid = false;
    return;
  }
  if (by_destination_) {
    canvas.mutable_selected_points()->clear();
    // A verified stamp belongs to one physical page. A pinned atlas may
    // show different pixels for the same IDs and cannot authorize a click.
    bool clipped = false;
    const auto draw_destination = [&] {
      if (!v.variant || !v.variant->brush.valid())
        return false;
      const auto& stamp = v.variant->brush;
      const auto id = MapIdAtGrid(world, anchor.x, anchor.y);
      if (!id || *id != v.variant->destination || *id < 0 ||
          *id >= deps_.overworld->materialized_map_count() ||
          *id >= static_cast<int>(map_brush_previews_.size()) ||
          IsProjectTileForWorld(world, anchor) ||
          stamp.width > kTilesPerMap - anchor.x % kTilesPerMap ||
          stamp.height > kTilesPerMap - anchor.y % kTilesPerMap)
        return false;
      const auto* map = deps_.overworld->overworld_map(*id);
      if (!map || !map->is_built() || map->current_palette().size() == 0)
        return false;
      const auto& atlas = map->current_tile16_blockset();
      bool painted = false;
      for (int tile : stamp.tile_ids) {
        if (TileBrush::IsTransparent(tile))
          continue;
        if (tile < 0 || static_cast<size_t>(tile / 8) * 2048 + (tile % 8) * 16 +
                                15 * 128 + 16 >
                            atlas.size())
          return false;
        painted = true;
      }
      if (!painted)
        return false;
      const bool visible =
          DrawBrushPreview(stamp, anchor, true, 180, world, block_origin_px);
      const auto& preview = map_brush_previews_[*id];
      verified_preview_.texture_generation = preview.generation();
      verified_preview_.texture = preview.texture();
      const auto lo = dl->GetClipRectMin();
      const auto hi = dl->GetClipRectMax();
      verified_preview_.host_clip = {lo.x, lo.y, hi.x, hi.y};
      if (!PreviewUploadReady(preview) ||
          !SamePreviewPalette(preview.palette(), map->current_palette()) ||
          preview.width() < stamp.width * 16 ||
          preview.height() < stamp.height * 16)
        return false;
      clipped = !visible;
      return visible;
    };
    if (!draw_destination()) {
      verified_preview_.valid = false;
      if (v.allowed)
        verified_last_headline_ = clipped ? "Move the painted tiles into view"
                                          : "Waiting for destination graphics";
    }
  }
  const float scale = canvas.global_scale() > 0 ? canvas.global_scale() : 1.0f;
  const ImVec2 origin(canvas.zero_point().x + canvas.scrolling().x,
                      canvas.zero_point().y + canvas.scrolling().y);
  const auto cell_rect = [&](int dx, int dy) {
    const float x0 =
        block_origin_px.x + static_cast<float>((anchor.x + dx) * kTile16Size);
    const float y0 =
        block_origin_px.y + static_cast<float>((anchor.y + dy) * kTile16Size);
    return std::make_pair(ImVec2(origin.x + x0 * scale, origin.y + y0 * scale),
                          ImVec2(origin.x + (x0 + kTile16Size) * scale,
                                 origin.y + (y0 + kTile16Size) * scale));
  };
  const ImU32 ok = ImGui::GetColorU32(gui::GetSuccessVec4());
  const ImU32 bad = ImGui::GetColorU32(gui::GetErrorVec4());
  dl->PushClipRect(
      canvas.zero_point(),
      ImVec2(canvas.zero_point().x + canvas.canvas_size().x * scale,
             canvas.zero_point().y + canvas.canvas_size().y * scale),
      true);
  for (const auto& c : v.cells) {
    if (c.state == VerifiedCellState::kSkip)
      continue;
    const auto [a, b] = cell_rect(c.dx, c.dy);
    switch (c.state) {
      case VerifiedCellState::kOk:
        dl->AddRect(a, b, ok, 0.0f, 1.0f);
        break;
      case VerifiedCellState::kBlocked:
        dl->AddRectFilled(a, b, (bad & 0x00FFFFFF) | 0x50000000);
        dl->AddRect(a, b, bad, 0.0f, 2.0f);
        break;
      case VerifiedCellState::kBorderBlocked:
        dl->AddRectFilled(a, b, (bad & 0x00FFFFFF) | 0x38000000);
        dl->AddRect(a, b, bad, 0.0f, 1.0f);
        break;
      case VerifiedCellState::kBorderOk:
      case VerifiedCellState::kSkip:
        break;
    }
  }
  if (v.has_first) {
    const auto [a, b] = cell_rect(v.first_dx, v.first_dy);
    dl->AddRect(ImVec2(a.x - 2, a.y - 2), ImVec2(b.x + 2, b.y + 2),
                // yaze-lint: allow-color: Canvas overlay legend.
                IM_COL32(255, 255, 255, 255), 0.0f, 3.0f);
  }
  const auto [lt, rb] = cell_rect(0, 0);
  const ImVec2 text_pos(lt.x, lt.y - ImGui::GetTextLineHeight() - 6.0f);
  const std::string& text = verified_last_headline_;
  const ImVec2 sz = ImGui::CalcTextSize(text.c_str());
  dl->AddRectFilled(ImVec2(text_pos.x - 3, text_pos.y - 2),
                    ImVec2(text_pos.x + sz.x + 3, text_pos.y + sz.y + 2),
                    // yaze-lint: allow-color: Canvas overlay legend.
                    IM_COL32(0, 0, 0, 200));
  dl->AddText(text_pos, v.allowed && verified_preview_.valid ? ok : bad,
              text.c_str());
  dl->PopClipRect();
}

std::optional<std::string> TilePaintingManager::VerifiedPasteDenial(
    int world, const TileBrush& brush, TilePosition anchor, int width,
    int height) {
  if (!BrushIsVerified(brush))
    return std::nullopt;  // raw manual painting
  const auto deny = [&](std::string why) -> std::optional<std::string> {
    verified_last_denial_ = why;
    return why;
  };
  const VerifiedVerdict fresh =
      verified_eval_(world, anchor, brush, width, height, /*fresh=*/true);
  if (!fresh.allowed) {
    return deny(fresh.headline.empty() ? "verified placement blocked"
                                       : fresh.headline);
  }
  const int frame = ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : 0;
  if (!verified_preview_.valid || verified_preview_.world != world ||
      (by_destination_ &&
       (verified_preview_.canvas != deps_.ow_map_canvas ||
        verified_preview_.viewport != DestinationViewport(world) ||
        frame < verified_preview_.frame ||
        frame - verified_preview_.frame > 1)) ||
      verified_preview_.x != anchor.x || verified_preview_.y != anchor.y ||
      frame - verified_preview_.frame > 30) {
    return deny(
        "no verified preview at this cursor yet; hover the placement, check "
        "the highlighted footprint, then click");
  }
  if (!verified_preview_.allowed ||
      verified_preview_.fingerprint != fresh.fingerprint) {
    return deny(
        "the destination changed since the preview (border, graphics or "
        "formation); re-check at the cursor");
  }
  if (by_destination_ && (width != brush.width || height != brush.height ||
                          !fresh.variant || !fresh.variant->brush.valid() ||
                          verified_preview_.variant != fresh.variant)) {
    return deny("Destination brush changed. Hover the stamp again.");
  }
  if (by_destination_ && verified_preview_.texture_generation) {
    // Resizing a host can clip the stamp without changing the logical
    // canvas dimensions, zoom, origin or mouse tile.
    auto* draw = deps_.ow_map_canvas->draw_list();
    if (!draw)
      return deny("Hover the destination again.");
    const auto lo = draw->GetClipRectMin();
    const auto hi = draw->GetClipRectMax();
    if (verified_preview_.host_clip !=
        std::array<float, 4>{lo.x, lo.y, hi.x, hi.y})
      return deny("Pane resized. Hover the destination again.");
    const int id = fresh.variant->destination;
    if (id < 0 || id >= deps_.overworld->materialized_map_count() ||
        id >= static_cast<int>(map_brush_previews_.size()))
      return deny("Destination page unavailable. Hover the stamp again.");
    const auto* map = deps_.overworld->overworld_map(id);
    if (!map || !map->is_built())
      return deny("Destination page unavailable. Hover the stamp again.");
    const auto& image = map_brush_previews_[id];
    // The renderer can replace a handle without recreating the bitmap.
    if (verified_preview_.texture != image.texture() ||
        *verified_preview_.texture_generation != image.generation() ||
        !PreviewUploadReady(image) ||
        !SamePreviewPalette(image.palette(), map->current_palette()) ||
        !StampPixelsMatch(fresh.variant->brush, image,
                          map->current_tile16_blockset()))
      return deny("Destination graphics changed. Hover the stamp again.");
  }
  verified_last_denial_.clear();
  return std::nullopt;
}

void TilePaintingManager::ClearSelectionBrush() {
  if (pending_stamp_map_)
    CancelActiveGesture();
  selection_id_ = 0;
  by_destination_ = false;
  verified_eval_ = nullptr;
  verified_preview_ = {};
  brush_ = {};
  if (deps_.selected_tile16_ids) {
    deps_.selected_tile16_ids->clear();
  }
  external_brush_active_ = false;
  ResetDragRepeat();
  if (deps_.ow_map_canvas) {
    deps_.ow_map_canvas->ClearSelection();
  }
}

absl::StatusOr<TileBrush> TilePaintingManager::CreateBrushFromTiles(
    int width, int height, std::vector<int> tile_ids) {
  if (width <= 0 || width > 256 || height <= 0 || height > 256) {
    return absl::InvalidArgumentError(
        "Brush dimensions must be between 1x1 and 256x256");
  }
  if (tile_ids.size() != static_cast<size_t>(width) * height) {
    return absl::InvalidArgumentError(
        "Brush tile count must match width * height");
  }
  TileBrush brush{width, height, std::move(tile_ids)};
  if (!brush.valid()) {
    return absl::InvalidArgumentError(
        "Brush must contain valid Tile16 IDs and at least one opaque tile");
  }
  return brush;
}

absl::StatusOr<TileBrush> TilePaintingManager::CreateBrushFromWorldRect(
    int world, int left, int top, int width, int height) const {
  if (!deps_.overworld) {
    return absl::FailedPreconditionError("Overworld model is unavailable");
  }
  if (width <= 0 || width > 256 || height <= 0 || height > 256) {
    return absl::InvalidArgumentError(
        "Selection dimensions must be between 1x1 and 256x256");
  }
  std::vector<int> tile_ids;
  tile_ids.reserve(static_cast<size_t>(width) * height);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      auto tile = ReadWorldTile(world, {left + x, top + y});
      if (!tile.ok()) {
        return tile.status();
      }
      tile_ids.push_back(*tile);
    }
  }
  return CreateBrushFromTiles(width, height, std::move(tile_ids));
}

int TilePaintingManager::ActiveSelectionWorld() const {
  if (deps_.ow_map_canvas && Layout().IsUnified()) {
    const auto points = deps_.ow_map_canvas->selected_points();
    if (points.size() == 2) {
      if (const auto resolved = ResolveCanvasPoint(points[0])) {
        return resolved->world;
      }
    }
  }
  return deps_.current_world ? *deps_.current_world : 0;
}

absl::StatusOr<TileBrush> TilePaintingManager::CreateBrushFromSelection()
    const {
  if (const TileBrush* active = selection_brush(); active && active->valid()) {
    return *active;
  }
  if (deps_.ow_map_canvas && deps_.ow_map_canvas->select_rect_active() &&
      deps_.overworld) {
    const OverworldCanvasLayout layout = Layout();
    const auto points = deps_.ow_map_canvas->selected_points();
    if (points.size() == 2) {
      int target_world = deps_.current_world ? *deps_.current_world : 0;
      ImVec2 p0 = points[0];
      ImVec2 p1 = points[1];
      if (layout.IsUnified()) {
        const auto resolved = ResolveCanvasPoint(points[0]);
        if (!resolved) {
          return absl::FailedPreconditionError(
              "Active selection is outside a valid overworld map");
        }
        target_world = resolved->world;
        const ImVec2 block_origin = layout.BlockOrigin(target_world);
        p0 = ImVec2(points[0].x - block_origin.x, points[0].y - block_origin.y);
        p1 = ImVec2(points[1].x - block_origin.x, points[1].y - block_origin.y);
      }
      const int max_rows = AllocatedRowsForWorld(target_world);
      if (max_rows <= 0) {
        return absl::FailedPreconditionError("Selected world has no maps");
      }
      const int left = std::clamp(
          static_cast<int>(std::floor(std::min(p0.x, p1.x) / kTile16Size)), 0,
          8 * kTilesPerMap - 1);
      const int top = std::clamp(
          static_cast<int>(std::floor(std::min(p0.y, p1.y) / kTile16Size)), 0,
          max_rows * kTilesPerMap - 1);
      const int right = std::clamp(
          static_cast<int>(std::floor(std::max(p0.x, p1.x) / kTile16Size)), 0,
          8 * kTilesPerMap - 1);
      const int bottom = std::clamp(
          static_cast<int>(std::floor(std::max(p0.y, p1.y) / kTile16Size)), 0,
          max_rows * kTilesPerMap - 1);
      return CreateBrushFromWorldRect(target_world, left, top, right - left + 1,
                                      bottom - top + 1);
    }

    const auto& selected_tiles = deps_.ow_map_canvas->selected_tiles();
    if (!selected_tiles.empty()) {
      int min_x = static_cast<int>(std::lround(selected_tiles[0].x));
      int max_x = min_x;
      int min_y = static_cast<int>(std::lround(selected_tiles[0].y));
      int max_y = min_y;
      for (const auto& pt : selected_tiles) {
        const int tx = static_cast<int>(std::lround(pt.x));
        const int ty = static_cast<int>(std::lround(pt.y));
        min_x = std::min(min_x, tx);
        max_x = std::max(max_x, tx);
        min_y = std::min(min_y, ty);
        max_y = std::max(max_y, ty);
      }
      const int world = ActiveSelectionWorld();
      const ImVec2 block_origin = layout.BlockOrigin(world);
      const int offset_x =
          layout.IsUnified()
              ? static_cast<int>(std::lround(block_origin.x / kTile16Size))
              : 0;
      const int offset_y =
          layout.IsUnified()
              ? static_cast<int>(std::lround(block_origin.y / kTile16Size))
              : 0;
      return CreateBrushFromWorldRect(world, min_x - offset_x, min_y - offset_y,
                                      max_x - min_x + 1, max_y - min_y + 1);
    }
  }
  return absl::FailedPreconditionError(
      "Select an overworld region first (right-drag)");
}

void TilePaintingManager::SetBrushDragMode(BrushDragMode mode) {
  if (brush_drag_mode_ != mode) {
    brush_drag_mode_ = mode;
    ResetDragRepeat();
  }
}

void TilePaintingManager::ToggleBrushDragMode() {
  SetBrushDragMode(brush_drag_mode_ == BrushDragMode::kFree
                       ? BrushDragMode::kStrideRepeat
                       : BrushDragMode::kFree);
}

void TilePaintingManager::ResetDragRepeat() {
  drag_repeat_ = {};
}

TilePaintingManager::TilePosition TilePaintingManager::DragRepeatStepAnchor(
    int step) const {
  if (drag_repeat_.axis == DragRepeatAxis::kHorizontal) {
    return {
        drag_repeat_.origin.x + step * std::max(1, drag_repeat_.brush_width),
        drag_repeat_.origin.y};
  }
  if (drag_repeat_.axis == DragRepeatAxis::kVertical) {
    return {
        drag_repeat_.origin.x,
        drag_repeat_.origin.y + step * std::max(1, drag_repeat_.brush_height)};
  }
  return drag_repeat_.origin;
}

TilePaintingManager::TilePosition TilePaintingManager::DragRepeatPreviewAnchor(
    TilePosition hovered_anchor) const {
  if (!drag_repeat_.active || drag_repeat_.axis == DragRepeatAxis::kNone) {
    return drag_repeat_.origin;
  }
  if (drag_repeat_.axis == DragRepeatAxis::kHorizontal) {
    const int step = (hovered_anchor.x - drag_repeat_.origin.x) /
                     std::max(1, drag_repeat_.brush_width);
    return DragRepeatStepAnchor(step);
  }
  const int step = (hovered_anchor.y - drag_repeat_.origin.y) /
                   std::max(1, drag_repeat_.brush_height);
  return DragRepeatStepAnchor(step);
}

void TilePaintingManager::BeginDragRepeat(int target_world,
                                          const TileBrush& brush,
                                          TilePosition anchor) {
  drag_repeat_.active = true;
  drag_repeat_.world = target_world;
  drag_repeat_.origin = anchor;
  drag_repeat_.brush_width = brush.width;
  drag_repeat_.brush_height = brush.height;
  drag_repeat_.axis = DragRepeatAxis::kNone;
  drag_repeat_.min_step = 0;
  drag_repeat_.max_step = 0;
  (void)PaintPatternForWorld(target_world, brush, anchor, brush.width,
                             brush.height, /*finalize=*/false);
}

void TilePaintingManager::UpdateDragRepeatAndStamp(int target_world,
                                                   const TileBrush& brush,
                                                   TilePosition anchor) {
  if (!drag_repeat_.active || drag_repeat_.world != target_world ||
      drag_repeat_.brush_width != brush.width ||
      drag_repeat_.brush_height != brush.height) {
    BeginDragRepeat(target_world, brush, anchor);
    return;
  }

  const int dx = anchor.x - drag_repeat_.origin.x;
  const int dy = anchor.y - drag_repeat_.origin.y;
  const int w = std::max(1, drag_repeat_.brush_width);
  const int h = std::max(1, drag_repeat_.brush_height);

  if (drag_repeat_.axis == DragRepeatAxis::kNone) {
    const int step_x = dx / w;
    const int step_y = dy / h;
    if (step_x != 0 && std::abs(dx) >= std::abs(dy)) {
      drag_repeat_.axis = DragRepeatAxis::kHorizontal;
    } else if (step_y != 0 && std::abs(dy) >= std::abs(dx)) {
      drag_repeat_.axis = DragRepeatAxis::kVertical;
    } else {
      return;
    }
  }

  const int target_step =
      (drag_repeat_.axis == DragRepeatAxis::kHorizontal) ? (dx / w) : (dy / h);
  auto stamp_step = [&](int step) {
    const TilePosition pos = DragRepeatStepAnchor(step);
    if (gesture_project_ && !IsProjectTileForWorld(target_world, pos)) {
      return;
    }
    (void)PaintPatternForWorld(target_world, brush, pos, w, h,
                               /*finalize=*/false);
  };

  if (target_step > drag_repeat_.max_step) {
    for (int s = drag_repeat_.max_step + 1; s <= target_step; ++s) {
      stamp_step(s);
    }
    drag_repeat_.max_step = target_step;
  } else if (target_step < drag_repeat_.min_step) {
    for (int s = drag_repeat_.min_step - 1; s >= target_step; --s) {
      stamp_step(s);
    }
    drag_repeat_.min_step = target_step;
  }
}

void TilePaintingManager::DrawDragRepeatSpanOverlay(
    const TileBrush& brush, ImVec2 block_origin_px) const {
  if (!drag_repeat_.active || drag_repeat_.axis == DragRepeatAxis::kNone ||
      !deps_.ow_map_canvas) {
    return;
  }
  auto& canvas = *deps_.ow_map_canvas;
  auto* draw = canvas.draw_list();
  if (!draw) {
    return;
  }
  const float scale = canvas.global_scale() > 0 ? canvas.global_scale() : 1.0f;
  const ImVec2 canvas_origin(canvas.zero_point().x + canvas.scrolling().x,
                             canvas.zero_point().y + canvas.scrolling().y);
  const TilePosition min_pos = DragRepeatStepAnchor(drag_repeat_.min_step);
  const TilePosition max_pos = DragRepeatStepAnchor(drag_repeat_.max_step);
  const float world_x0 =
      block_origin_px.x + static_cast<float>(min_pos.x * kTile16Size);
  const float world_y0 =
      block_origin_px.y + static_cast<float>(min_pos.y * kTile16Size);
  const float world_x1 =
      block_origin_px.x +
      static_cast<float>((max_pos.x + brush.width) * kTile16Size);
  const float world_y1 =
      block_origin_px.y +
      static_cast<float>((max_pos.y + brush.height) * kTile16Size);
  const ImVec2 p0(canvas_origin.x + world_x0 * scale,
                  canvas_origin.y + world_y0 * scale);
  const ImVec2 p1(canvas_origin.x + world_x1 * scale,
                  canvas_origin.y + world_y1 * scale);
  draw->PushClipRect(
      canvas.zero_point(),
      ImVec2(canvas.zero_point().x + canvas.canvas_size().x * scale,
             canvas.zero_point().y + canvas.canvas_size().y * scale),
      true);
  draw->AddRect(p0, p1, ImGui::GetColorU32(gui::GetPrimaryVec4()), 0.0f, 2.0f);
  draw->PopClipRect();
}

void TilePaintingManager::SetDragHysteresis(float pixels) {
  drag_hysteresis_px_ = std::isfinite(pixels) ? std::max(0.0f, pixels) : 0.0f;
}

void TilePaintingManager::RecordStrokeSnapshotIfNeeded(
    int world, int map_id, TilePosition position, uint16_t original_tile_id) {
  if (!paint_gesture_owned_) {
    return;
  }
  for (const auto& existing : active_stroke_snapshots_) {
    if (existing.world == world && existing.position.x == position.x &&
        existing.position.y == position.y) {
      return;
    }
  }
  active_stroke_snapshots_.push_back(
      StrokeCellSnapshot{world, map_id, position, original_tile_id});
}

void TilePaintingManager::FinalizePendingPaint() {
  const auto stamp_map = pending_stamp_map_;
  pending_stamp_map_.reset();
  if (stamp_map)
    deps_.rom->set_dirty(true);
  if (single_paint_pending_ && callbacks_.finalize_paint_operation) {
    callbacks_.finalize_paint_operation();
  }
  single_paint_pending_ = false;
  if (project_paint_pending_ && callbacks_.finalize_project_paint) {
    callbacks_.finalize_project_paint();
  }
  project_paint_pending_ = false;
  if (event_overlay_paint_pending_ && callbacks_.finalize_event_overlay_edit) {
    callbacks_.finalize_event_overlay_edit();
  }
  event_overlay_paint_pending_ = false;
  paint_drag_engaged_ = false;
  active_stroke_snapshots_.clear();
  ResetDragRepeat();
  if (stamp_map) {
    if (callbacks_.select_map_for_editing)
      callbacks_.select_map_for_editing(*stamp_map);
    else
      *deps_.current_map = *stamp_map;
  }
}

void TilePaintingManager::SuspendCanvasGestures() {
  if (pending_stamp_map_)
    CancelActiveGesture();
  else
    FinalizePendingPaint();
  if (by_destination_)
    verified_preview_ = {};
  paint_gesture_owned_ = false;
  erase_gesture_owned_ = false;
  selection_gesture_owned_ = false;
  suppress_paint_until_release_ = false;
  suppress_selection_until_release_ = false;
}

bool TilePaintingManager::CancelActiveGesture() {
  const bool had_gesture =
      HasActiveGesture() || !active_stroke_snapshots_.empty();
  if (!had_gesture) {
    return false;
  }

  if (deps_.overworld && !active_stroke_snapshots_.empty()) {
    ChangedMaps changed_maps{};
    for (auto it = active_stroke_snapshots_.rbegin();
         it != active_stroke_snapshots_.rend(); ++it) {
      auto& tiles = deps_.overworld->GetMapTiles(it->world);
      if (it->position.x >= 0 &&
          it->position.x < static_cast<int>(tiles.size()) &&
          it->position.y >= 0 &&
          it->position.y < static_cast<int>(tiles[it->position.x].size())) {
        // Only roll back our own provisional writes. A newer edit wins.
        if (it->stamp_tile_id &&
            (it->original_tile_id == *it->stamp_tile_id ||
             tiles[it->position.x][it->position.y] != *it->stamp_tile_id))
          continue;
        tiles[it->position.x][it->position.y] = it->original_tile_id;
        if (it->map_id >= 0 &&
            it->map_id < static_cast<int>(changed_maps.size())) {
          changed_maps[it->map_id] = true;
        }
        const auto pixels =
            Tile16PixelsForMap(it->map_id, it->original_tile_id);
        if (!pixels.empty()) {
          RenderMapTile(it->map_id, it->position, pixels);
        }
      }
    }
    RefreshChangedMaps(changed_maps);
  }
  active_stroke_snapshots_.clear();

  pending_stamp_map_.reset();
  if (by_destination_)
    verified_preview_ = {};
  if (single_paint_pending_ && callbacks_.cancel_paint_operation) {
    callbacks_.cancel_paint_operation();
  }
  single_paint_pending_ = false;
  if (project_paint_pending_ && callbacks_.cancel_project_paint)
    callbacks_.cancel_project_paint();
  project_paint_pending_ = false;
  event_overlay_paint_pending_ = false;
  paint_gesture_owned_ = false;
  erase_gesture_owned_ = false;
  paint_drag_engaged_ = false;
  ResetDragRepeat();

  if (selection_gesture_owned_) {
    selection_gesture_owned_ = false;
    if (deps_.ow_map_canvas) {
      deps_.ow_map_canvas->ClearSelection();
    }
    if (!external_brush_active_) {
      brush_ = {};
      selection_id_ = 0;
      if (deps_.selected_tile16_ids) {
        deps_.selected_tile16_ids->clear();
      }
    }
  }
  return true;
}

void TilePaintingManager::CheckForOverworldEdits() {
  const ImGuiIO& io = ImGui::GetIO();
  const bool event_overlay_edit = callbacks_.is_event_overlay_edit_mode &&
                                  callbacks_.is_event_overlay_edit_mode();

  if (suppress_paint_until_release_ &&
      !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    suppress_paint_until_release_ = false;
  }
  if (suppress_selection_until_release_ &&
      !ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
    suppress_selection_until_release_ = false;
  }

  // Only the original, uninterrupted click may finalize a destination stamp.
  // Focus loss can synthesize a release and a hidden pane can miss it entirely.
  if (pending_stamp_map_) {
    const int frame = ImGui::GetFrameCount();
    if (io.AppFocusLost || frame < pending_stamp_frame_ ||
        frame - pending_stamp_frame_ > 1 || event_overlay_edit ||
        *deps_.current_mode != EditingMode::DRAW_TILE ||
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      CancelActiveGesture();
      suppress_paint_until_release_ = ImGui::IsMouseDown(ImGuiMouseButton_Left);
      return;
    }
    // Include already-matching tiles, but never holes. If any cell has
    // moved on, avoid folding that edit into this stamp's Undo record.
    for (const auto& cell : active_stroke_snapshots_) {
      if (cell.stamp_tile_id &&
          (MapIdAtGrid(cell.world, cell.position.x, cell.position.y) !=
               cell.map_id ||
           TileAtGrid(cell.world, cell.position.x, cell.position.y) !=
               *cell.stamp_tile_id)) {
        CancelActiveGesture();
        suppress_paint_until_release_ =
            ImGui::IsMouseDown(ImGuiMouseButton_Left);
        verified_last_denial_ = "Map changed. Newer edits kept. Hover again.";
        if (callbacks_.show_toast)
          callbacks_.show_toast(verified_last_denial_, ToastType::kInfo);
        return;
      }
    }
    pending_stamp_frame_ = frame;
  }

  // Pointer cancellation: Esc or right-click during an active left-button
  // paint / stride-repeat gesture aborts cleanly and rolls back partial tile
  // mutations without triggering eyedropper or rectangle selection.
  if (paint_gesture_owned_ &&
      ((!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape)) ||
       (!event_overlay_edit &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Right)))) {
    const bool hold_left = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool hold_right = ImGui::IsMouseDown(ImGuiMouseButton_Right);
    CancelActiveGesture();
    suppress_paint_until_release_ = hold_left;
    suppress_selection_until_release_ = hold_right;
    return;
  }

  // Pointer cancellation for active right-drag marquee selection.
  if (selection_gesture_owned_ &&
      ((!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape)) ||
       ImGui::IsMouseClicked(ImGuiMouseButton_Left))) {
    const bool hold_left = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool hold_right = ImGui::IsMouseDown(ImGuiMouseButton_Right);
    CancelActiveGesture();
    suppress_paint_until_release_ = hold_left;
    suppress_selection_until_release_ = hold_right;
    return;
  }

  const bool suppress_rect_preview =
      !event_overlay_edit && paint_gesture_owned_ && drag_repeat_.active &&
      *deps_.current_mode == EditingMode::DRAW_TILE &&
      ImGui::IsMouseDown(ImGuiMouseButton_Left);
  if (!event_overlay_edit) {
    CheckForSelectRectangleInternal(!suppress_rect_preview);
  }
  auto& canvas = *deps_.ow_map_canvas;
  canvas.mutable_points()->clear();
  const OverworldCanvasLayout layout = Layout();
  const bool unified = layout.IsUnified();
  const std::optional<ResolvedCanvasTile> unified_target =
      unified ? ResolveHoveredCanvasTile() : std::nullopt;
  const TilePosition anchor = unified
                                  ? (unified_target ? unified_target->position
                                                    : TilePosition{-256, -256})
                                  : HoveredTile();

  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
      !(event_overlay_edit && ImGui::IsMouseDown(ImGuiMouseButton_Right))) {
    FinalizePendingPaint();
  }
  if (!suppress_paint_until_release_ && !io.WantTextInput &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    if (unified) {
      if (unified_target && canvas.IsMouseHovering() && ImGui::IsItemActive()) {
        paint_gesture_owned_ = true;
        gesture_world_ = unified_target->world;
        gesture_project_ = IsProjectTileForWorld(unified_target->world,
                                                 unified_target->position);
        gesture_mode_ = *deps_.current_mode;
      } else {
        paint_gesture_owned_ = false;
      }
    } else {
      paint_gesture_owned_ = canvas.IsMouseHovering() && ImGui::IsItemActive();
      gesture_project_ = IsProjectTile(anchor);
      gesture_world_ = *deps_.current_world;
      gesture_mode_ = *deps_.current_mode;
    }
    if (paint_gesture_owned_) {
      paint_drag_anchor_screen_ = io.MousePos;
      paint_drag_engaged_ = false;
      active_stroke_snapshots_.clear();
    }
  } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    paint_gesture_owned_ = false;
    paint_drag_engaged_ = false;
  } else if (paint_gesture_owned_ && !paint_drag_engaged_) {
    const float drag_dist =
        std::hypot(io.MousePos.x - paint_drag_anchor_screen_.x,
                   io.MousePos.y - paint_drag_anchor_screen_.y);
    if (drag_dist >= drag_hysteresis_px_) {
      paint_drag_engaged_ = true;
    }
  }

  if (event_overlay_edit) {
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) &&
        !ImGui::GetIO().KeyShift && canvas.IsMouseHovering() &&
        ImGui::IsItemActive()) {
      erase_gesture_owned_ = !unified || unified_target.has_value();
      gesture_world_ = unified && unified_target ? unified_target->world
                                                 : *deps_.current_world;
    } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
      erase_gesture_owned_ = false;
    }
  } else {
    erase_gesture_owned_ = false;
  }

  if (paint_gesture_owned_) {
    const bool stop_gesture =
        unified ? (gesture_mode_ != *deps_.current_mode ||
                   !canvas.IsMouseHovering() || !unified_target ||
                   unified_target->world != gesture_world_ ||
                   gesture_project_ !=
                       IsProjectTileForWorld(unified_target->world,
                                             unified_target->position))
                : (gesture_world_ != *deps_.current_world ||
                   gesture_mode_ != *deps_.current_mode ||
                   (gesture_project_ &&
                    (!canvas.IsMouseHovering() || !IsValidTile(anchor))) ||
                   (canvas.IsMouseHovering() && IsValidTile(anchor) &&
                    gesture_project_ != IsProjectTile(anchor)));
    if (stop_gesture) {
      if (pending_stamp_map_) {
        CancelActiveGesture();
        suppress_paint_until_release_ = true;
        return;
      }
      // A held gesture cannot cross a gutter/block edge into another world or
      // switch between ROM and project terrain storage.
      FinalizePendingPaint();
      paint_gesture_owned_ = false;
    }
  }

  const bool can_paint =
      paint_gesture_owned_ && canvas.IsMouseHovering() && ImGui::IsItemActive();
  const bool can_erase =
      erase_gesture_owned_ && canvas.IsMouseHovering() && ImGui::IsItemActive();
  const int target_world =
      unified
          ? (can_paint || can_erase ? gesture_world_
                                    : (unified_target ? unified_target->world
                                                      : *deps_.current_world))
          : *deps_.current_world;
  const bool valid_hover =
      unified ? unified_target.has_value() : IsValidTile(anchor);
  const auto* selected = selection_brush();
  if (by_destination_) {
    // A stamp is one reviewed footprint. Fill, repeat and event overlays
    // must never route the starting page's brush through a raw paint path.
    if (!selected || !valid_hover || !canvas.IsMouseHovering() ||
        event_overlay_edit || *deps_.current_mode != EditingMode::DRAW_TILE) {
      verified_preview_ = {};
      verified_last_headline_.clear();
      if (event_overlay_edit || *deps_.current_mode != EditingMode::DRAW_TILE)
        verified_last_denial_ = "Use Draw for destination stamps";
      return;
    }
    if (can_paint && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      (void)PaintPatternForWorld(target_world, *selected, anchor,
                                 selected->width, selected->height,
                                 /*finalize=*/false);
    }
    if (by_destination_) {
      // Keep a refused click visible through release. A fresh hover reports
      // the actual page again, even before the next successful placement.
      if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
          !ImGui::IsMouseReleased(ImGuiMouseButton_Left))
        verified_last_denial_.clear();
      RecordVerifiedPreview(target_world, anchor, true,
                            layout.BlockOrigin(target_world));
    }
    return;
  }
  const TileBrush single{1, 1, {*deps_.current_tile16}};

  if (event_overlay_edit) {
    const bool erase_tool = callbacks_.is_event_overlay_erase_tool &&
                            callbacks_.is_event_overlay_erase_tool();
    if (can_erase && valid_hover &&
        (ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
         ImGui::IsMouseDragging(ImGuiMouseButton_Right))) {
      (void)EraseEventOverlayPatternForWorld(target_world, anchor, 1, 1, false);
      return;
    }
    if (erase_tool) {
      if (can_paint && valid_hover &&
          (ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
           ImGui::IsMouseDragging(ImGuiMouseButton_Left))) {
        (void)EraseEventOverlayPatternForWorld(target_world, anchor, 1, 1,
                                               false);
      }
      return;
    }
    if (*deps_.current_mode == EditingMode::FILL_TILE) {
      if (can_paint && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
          valid_hover) {
        const TilePosition screen{anchor.x / kTilesPerMap * kTilesPerMap,
                                  anchor.y / kTilesPerMap * kTilesPerMap};
        (void)PaintEventOverlayPatternForWorld(
            target_world, selected ? *selected : single, screen, kTilesPerMap,
            kTilesPerMap, true);
      }
      return;
    }
    if (*deps_.current_mode != EditingMode::DRAW_TILE) {
      return;
    }
    if (selected) {
      if (canvas.IsMouseHovering() && valid_hover) {
        DrawBrushPreview(*selected, anchor, /*mark_selection=*/false, 180,
                         target_world, layout.BlockOrigin(target_world));
      }
      if (can_paint && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
                        ImGui::IsMouseDragging(ImGuiMouseButton_Left))) {
        (void)PaintEventOverlayPatternForWorld(target_world, *selected, anchor,
                                               selected->width,
                                               selected->height, false);
      }
    } else if (single.valid()) {
      auto* points = canvas.mutable_points();
      points->clear();
      if (canvas.IsMouseHovering() && valid_hover) {
        const float scale =
            canvas.global_scale() > 0 ? canvas.global_scale() : 1.0f;
        const ImVec2 block_origin = layout.BlockOrigin(target_world);
        points->push_back(ImVec2(
            (block_origin.x + static_cast<float>(anchor.x * kTile16Size)) *
                scale,
            (block_origin.y + static_cast<float>(anchor.y * kTile16Size)) *
                scale));
        points->push_back(
            ImVec2((block_origin.x +
                    static_cast<float>((anchor.x + 1) * kTile16Size)) *
                       scale,
                   (block_origin.y +
                    static_cast<float>((anchor.y + 1) * kTile16Size)) *
                       scale));
        DrawBrushPreview(single, anchor, /*mark_selection=*/false, 255,
                         target_world, block_origin);
      }
      if (can_paint && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
                        ImGui::IsMouseDragging(ImGuiMouseButton_Left))) {
        (void)PaintEventOverlayPatternForWorld(target_world, single, anchor, 1,
                                               1, false);
      }
    }
    return;
  }

  if (*deps_.current_mode == EditingMode::FILL_TILE) {
    if (can_paint && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        valid_hover) {
      const TilePosition screen{anchor.x / kTilesPerMap * kTilesPerMap,
                                anchor.y / kTilesPerMap * kTilesPerMap};
      (void)PaintPatternForWorld(target_world, selected ? *selected : single,
                                 screen, kTilesPerMap, kTilesPerMap);
    }
    return;
  }
  if (*deps_.current_mode != EditingMode::DRAW_TILE) {
    return;
  }
  if (selected) {
    if (suppress_rect_preview && !paint_gesture_owned_ &&
        canvas.IsMouseHovering()) {
      if (unified) {
        if (unified_target) {
          DrawBrushPreview(*selected, unified_target->position,
                           /*mark_selection=*/true, 180, unified_target->world,
                           layout.BlockOrigin(unified_target->world));
        }
      } else {
        DrawBrushPreview(*selected, HoveredTile(), /*mark_selection=*/true,
                         180);
      }
    }
    if (can_paint) {
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const bool use_stride_repeat =
            is_stride_repeat_mode() || ImGui::GetIO().KeyShift;
        if (use_stride_repeat) {
          BeginDragRepeat(target_world, *selected, anchor);
        } else {
          ResetDragRepeat();
          (void)PaintPatternForWorld(target_world, *selected, anchor,
                                     selected->width, selected->height, false);
        }
      } else if (drag_repeat_.active && paint_drag_engaged_ &&
                 ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        UpdateDragRepeatAndStamp(target_world, *selected, anchor);
      } else if (paint_drag_engaged_ &&
                 ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        (void)PaintPatternForWorld(target_world, *selected, anchor,
                                   selected->width, selected->height, false);
      }
    }
    if (verified_eval_ && BrushIsVerified(*selected) &&
        canvas.IsMouseHovering() && valid_hover) {
      // Recorded AFTER this frame's paste attempt: a paste must match the
      // verdict the user saw on an earlier frame at this same anchor.
      RecordVerifiedPreview(target_world, anchor, /*draw=*/true,
                            layout.BlockOrigin(target_world));
    }
    if (suppress_rect_preview && paint_gesture_owned_ && drag_repeat_.active &&
        canvas.IsMouseHovering()) {
      const ImVec2 block_origin = layout.BlockOrigin(target_world);
      const TilePosition preview_anchor = DragRepeatPreviewAnchor(anchor);
      DrawBrushPreview(*selected, preview_anchor, /*mark_selection=*/true, 180,
                       target_world, block_origin);
      DrawDragRepeatSpanOverlay(*selected, block_origin);
    }
  } else if (single.valid()) {
    // The hovered tile shows the selected Tile16 as the map under the cursor
    // draws it (its own graphics and palette), not as the current map does.
    auto* points = canvas.mutable_points();
    points->clear();
    if (canvas.IsMouseHovering() && valid_hover) {
      const float scale =
          canvas.global_scale() > 0 ? canvas.global_scale() : 1.0f;
      const ImVec2 block_origin = layout.BlockOrigin(target_world);
      points->push_back(ImVec2(
          (block_origin.x + static_cast<float>(anchor.x * kTile16Size)) * scale,
          (block_origin.y + static_cast<float>(anchor.y * kTile16Size)) *
              scale));
      points->push_back(ImVec2(
          (block_origin.x + static_cast<float>((anchor.x + 1) * kTile16Size)) *
              scale,
          (block_origin.y + static_cast<float>((anchor.y + 1) * kTile16Size)) *
              scale));
      DrawBrushPreview(single, anchor, /*mark_selection=*/false, 255,
                       target_world, block_origin);
    }
    if (can_paint && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
                      (paint_drag_engaged_ &&
                       ImGui::IsMouseDragging(ImGuiMouseButton_Left)))) {
      (void)PaintPatternForWorld(target_world, single, anchor, 1, 1, false);
    }
  }
}

void TilePaintingManager::NotifyNoMapTarget() const {
  if (callbacks_.show_toast) {
    callbacks_.show_toast("No map under cursor", ToastType::kInfo);
  }
}

absl::Status TilePaintingManager::PaintEventOverlayPatternForWorld(
    int world, const TileBrush& brush, TilePosition anchor, int width,
    int height, bool finalize) {
  if (!brush.valid() || !callbacks_.paint_event_overlay_tile) {
    return absl::InvalidArgumentError("Event overlay brush unavailable");
  }
  if (BrushIsVerified(brush)) {
    verified_last_denial_ =
        "a verified formation cannot be painted onto the event overlay";
    return absl::FailedPreconditionError(verified_last_denial_);
  }
  bool painted_any = false;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const int tile_id = brush.at(x % brush.width, y % brush.height);
      if (TileBrush::IsTransparent(tile_id)) {
        continue;
      }
      const TilePosition pos{anchor.x + x, anchor.y + y};
      if (!IsValidTileForWorld(world, pos) ||
          IsProjectTileForWorld(world, pos)) {
        continue;
      }
      if (callbacks_
              .paint_event_overlay_tile(world, pos.x, pos.y,
                                        static_cast<uint16_t>(tile_id))
              .ok()) {
        painted_any = true;
      }
    }
  }
  if (!painted_any) {
    return absl::OkStatus();
  }
  deps_.rom->set_dirty(true);
  if (finalize) {
    if (callbacks_.finalize_event_overlay_edit) {
      callbacks_.finalize_event_overlay_edit();
    }
    event_overlay_paint_pending_ = false;
  } else {
    event_overlay_paint_pending_ = true;
  }
  if (IsValidTileForWorld(world, anchor)) {
    const int anchor_map = MapIndexForGridPosition(
        world, anchor.x / kTilesPerMap, anchor.y / kTilesPerMap);
    if (callbacks_.select_map_for_editing) {
      callbacks_.select_map_for_editing(anchor_map);
    } else {
      *deps_.current_map = anchor_map;
    }
  }
  return absl::OkStatus();
}

absl::Status TilePaintingManager::EraseEventOverlayPatternForWorld(
    int world, TilePosition anchor, int width, int height, bool finalize) {
  if (!callbacks_.erase_event_overlay_tile) {
    return absl::InvalidArgumentError("Event overlay erase unavailable");
  }
  bool erased_any = false;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const TilePosition pos{anchor.x + x, anchor.y + y};
      if (!IsValidTileForWorld(world, pos) ||
          IsProjectTileForWorld(world, pos)) {
        continue;
      }
      if (callbacks_.erase_event_overlay_tile(world, pos.x, pos.y).ok()) {
        erased_any = true;
      }
    }
  }
  if (!erased_any) {
    return absl::OkStatus();
  }
  if (finalize) {
    if (callbacks_.finalize_event_overlay_edit) {
      callbacks_.finalize_event_overlay_edit();
    }
    event_overlay_paint_pending_ = false;
  } else {
    event_overlay_paint_pending_ = true;
  }
  if (IsValidTileForWorld(world, anchor)) {
    const int anchor_map = MapIndexForGridPosition(
        world, anchor.x / kTilesPerMap, anchor.y / kTilesPerMap);
    if (callbacks_.select_map_for_editing) {
      callbacks_.select_map_for_editing(anchor_map);
    } else {
      *deps_.current_map = anchor_map;
    }
  }
  return absl::OkStatus();
}

absl::Status TilePaintingManager::PasteBrush(const TileBrush& brush) {
  if (pending_stamp_map_)
    return absl::FailedPreconditionError(
        "Release the stamp or press Esc first.");
  if (!brush.valid()) {
    return absl::InvalidArgumentError("Clipboard tile pattern is invalid");
  }
  if (!deps_.ow_map_canvas->IsMouseHovering()) {
    return absl::FailedPreconditionError("Hover the overworld canvas to paste");
  }
  // Clipboard patterns target terrain. The event brush can skip invalid
  // cells and split undo across owners, so it cannot paste a whole pattern.
  if (callbacks_.is_event_overlay_edit_mode &&
      callbacks_.is_event_overlay_edit_mode()) {
    constexpr char message[] =
        "Paste targets terrain. Turn off event editing to paste.";
    if (!callbacks_.show_toast) {
      return absl::FailedPreconditionError(message);
    }
    // Like a gutter click, consume the command with one notice for both
    // the shortcut (which ignores status) and the menu.
    callbacks_.show_toast(message, ToastType::kInfo);
    return absl::OkStatus();
  }
  FinalizePendingPaint();
  if (Layout().IsUnified()) {
    const auto resolved = ResolveHoveredCanvasTile();
    if (!resolved) {
      NotifyNoMapTarget();
      return absl::OkStatus();
    }
    return PaintPatternForWorld(resolved->world, brush, resolved->position,
                                brush.width, brush.height);
  }
  return PaintPattern(brush, HoveredTile(), brush.width, brush.height);
}

absl::Status TilePaintingManager::PlaceBrushAt(const TileBrush& brush, int x,
                                               int y,
                                               std::optional<int> world) {
  if (pending_stamp_map_)
    return absl::FailedPreconditionError(
        "Release the stamp or press Esc first.");
  if (!brush.valid()) {
    return absl::InvalidArgumentError("Tile pattern is invalid");
  }
  FinalizePendingPaint();
  if (world.has_value()) {
    return PaintPatternForWorld(*world, brush, {x, y}, brush.width,
                                brush.height);
  }
  if (Layout().IsUnified()) {
    const auto resolved =
        ResolveCanvasPoint(ImVec2(static_cast<float>(x * kTile16Size),
                                  static_cast<float>(y * kTile16Size)));
    if (!resolved) {
      NotifyNoMapTarget();
      return absl::OkStatus();
    }
    return PaintPatternForWorld(resolved->world, brush, resolved->position,
                                brush.width, brush.height);
  }
  return PaintPattern(brush, {x, y}, brush.width, brush.height);
}

absl::Status TilePaintingManager::PaintPattern(const TileBrush& brush,
                                               TilePosition anchor, int width,
                                               int height, bool finalize) {
  return PaintPatternForWorld(*deps_.current_world, brush, anchor, width,
                              height, finalize);
}

absl::Status TilePaintingManager::PaintPatternForWorld(int world,
                                                       const TileBrush& brush,
                                                       TilePosition anchor,
                                                       int width, int height,
                                                       bool finalize) {
  if (!brush.valid()) {
    return absl::InvalidArgumentError("Tile pattern is invalid");
  }
  if (const auto denied =
          VerifiedPasteDenial(world, brush, anchor, width, height)) {
    if (callbacks_.show_toast && ImGui::GetCurrentContext() &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      callbacks_.show_toast("Verified placement refused: " + *denied,
                            ToastType::kError);
    }
    FinalizePendingPaint();
    paint_gesture_owned_ = false;
    return absl::FailedPreconditionError(*denied);
  }
  const bool resolved = by_destination_ && BrushIsVerified(brush);
  const TileBrush& stamp = resolved ? verified_preview_.variant->brush : brush;
  if (resolved) {
    width = stamp.width;
    height = stamp.height;
    verified_preview_.valid = false;
  }
  if (IsProjectTileForWorld(world, anchor)) {
    if (resolved)
      return absl::FailedPreconditionError("Unsupported destination");
    if (!callbacks_.paint_project_pattern)
      return absl::FailedPreconditionError("Project tile writer unavailable");
    auto status = callbacks_.paint_project_pattern(brush, anchor.x, anchor.y,
                                                   width, height, finalize);
    if (!status.ok()) {
      FinalizePendingPaint();
      paint_gesture_owned_ = false;
      return status;
    }
    project_paint_pending_ = !finalize;
    if (IsValidTileForWorld(world, anchor) &&
        callbacks_.select_map_for_editing) {
      callbacks_.select_map_for_editing(MapIndexForGridPosition(
          world, anchor.x / kTilesPerMap, anchor.y / kTilesPerMap));
    }
    return absl::OkStatus();
  }
  ChangedMaps changed_maps{};
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const int tile_id = stamp.at(x % stamp.width, y % stamp.height);
      if (TileBrush::IsTransparent(tile_id)) {
        continue;
      }
      PaintWorldTile(world, {anchor.x + x, anchor.y + y}, tile_id, changed_maps,
                     resolved && !finalize);
    }
  }
  if (std::none_of(changed_maps.begin(), changed_maps.end(),
                   [](bool changed) { return changed; })) {
    return absl::OkStatus();
  }
  if (resolved && !finalize) {
    pending_stamp_frame_ = ImGui::GetFrameCount();
    pending_stamp_map_ = MapIndexForGridPosition(world, anchor.x / kTilesPerMap,
                                                 anchor.y / kTilesPerMap);
    single_paint_pending_ = true;
    RefreshChangedMaps(changed_maps);
    return absl::OkStatus();
  }
  deps_.rom->set_dirty(true);
  if (finalize) {
    callbacks_.finalize_paint_operation();
    single_paint_pending_ = false;
  } else {
    single_paint_pending_ = true;
  }
  if (IsValidTileForWorld(world, anchor)) {
    const int anchor_map = MapIndexForGridPosition(
        world, anchor.x / kTilesPerMap, anchor.y / kTilesPerMap);
    // A direct write changes the selected map without refreshing its Tile16
    // palette and ignores the pin. The editor callback does both.
    if (callbacks_.select_map_for_editing) {
      callbacks_.select_map_for_editing(anchor_map);
    } else {
      *deps_.current_map = anchor_map;
    }
  }
  RefreshChangedMaps(changed_maps);
  return absl::OkStatus();
}

absl::StatusOr<int> TilePaintingManager::ApplyGuardedCells(
    int map_id, const std::vector<GuardedTileCell>& cells) {
  std::vector<GuardedMapCell> map_cells;
  map_cells.reserve(cells.size());
  for (const auto& cell : cells)
    map_cells.push_back({map_id, cell});
  if (map_cells.empty() &&
      (map_id < 0 || map_id >= deps_.overworld->materialized_map_count())) {
    return absl::OutOfRangeError("Stencil map is outside the ROM map model");
  }
  return ApplyGuardedMapCells(map_cells);
}

absl::StatusOr<int> TilePaintingManager::ApplyGuardedMapCells(
    const std::vector<GuardedMapCell>& cells) {
  if (pending_stamp_map_)
    return absl::FailedPreconditionError(
        "Release the stamp or press Esc first.");
  if (cells.empty()) {
    return absl::InvalidArgumentError("Stencil has no cells");
  }
  const int target_world = OverworldCanvasLayout::WorldForMap(cells[0].map_id);
  for (const auto& entry : cells) {
    if (entry.map_id < 0 ||
        entry.map_id >= deps_.overworld->materialized_map_count()) {
      return absl::OutOfRangeError("Stencil map is outside the ROM map model");
    }
    if (OverworldCanvasLayout::WorldForMap(entry.map_id) != target_world) {
      return absl::InvalidArgumentError(
          "Stencil spans two worlds; one undo step covers one world");
    }
  }
  if (Layout().IsSingleWorld() && target_world != *deps_.current_world) {
    return absl::FailedPreconditionError(
        "Stencil map is not in the displayed world");
  }
  const bool several_maps = std::any_of(
      cells.begin(), cells.end(),
      [&](const GuardedMapCell& c) { return c.map_id != cells[0].map_id; });
  const auto where = [&](const GuardedMapCell& entry) {
    return several_maps
               ? absl::StrFormat("(%d,%d) on map 0x%02X", entry.cell.x,
                                 entry.cell.y, entry.map_id)
               : absl::StrFormat("(%d,%d)", entry.cell.x, entry.cell.y);
  };
  std::vector<bool> seen(
      static_cast<size_t>(kOverworldMapsPerWorld) * kTilesPerMap * kTilesPerMap,
      false);
  int mismatches = 0;
  std::string first_mismatch;
  for (const auto& entry : cells) {
    const auto& cell = entry.cell;
    if (cell.x < 0 || cell.x >= kTilesPerMap || cell.y < 0 ||
        cell.y >= kTilesPerMap) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Stencil cell %s is outside the map", where(entry)));
    }
    if (cell.proposed >= zelda3::kNumTile16Individual) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Stencil cell %s proposes invalid Tile16 0x%X",
                          where(entry), cell.proposed));
    }
    const size_t index =
        (static_cast<size_t>(OverworldCanvasLayout::LocalIndex(entry.map_id)) *
             kTilesPerMap +
         cell.y) *
            kTilesPerMap +
        cell.x;
    if (seen[index]) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Stencil repeats cell %s", where(entry)));
    }
    seen[index] = true;
    const TilePosition position{
        OverworldCanvasLayout::GridX(entry.map_id) * kTilesPerMap + cell.x,
        OverworldCanvasLayout::GridY(entry.map_id) * kTilesPerMap + cell.y};
    if (IsProjectTileForWorld(target_world, position)) {
      return absl::FailedPreconditionError(
          "Stencil cells must be ROM map tiles, not project terrain");
    }
    const auto current = ReadWorldTile(target_world, position);
    if (!current.ok()) {
      return current.status();
    }
    if (*current != cell.expected && mismatches++ == 0) {
      first_mismatch = absl::StrFormat("%s expected 0x%03X, found 0x%03X",
                                       where(entry), cell.expected, *current);
    }
  }
  if (mismatches > 0) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Stencil guard failed at %d cell(s); first %s",
                        mismatches, first_mismatch));
  }

  FinalizePendingPaint();
  ChangedMaps changed_maps{};
  int changed = 0;
  for (const auto& entry : cells) {
    const TilePosition position{
        OverworldCanvasLayout::GridX(entry.map_id) * kTilesPerMap +
            entry.cell.x,
        OverworldCanvasLayout::GridY(entry.map_id) * kTilesPerMap +
            entry.cell.y};
    if (PaintWorldTile(target_world, position, entry.cell.proposed,
                       changed_maps)) {
      ++changed;
    }
  }
  if (changed == 0) {
    return 0;
  }
  deps_.rom->set_dirty(true);
  callbacks_.finalize_paint_operation();
  RefreshChangedMaps(changed_maps);
  return changed;
}

std::optional<MapOverlayFrame> TilePaintingManager::MapOverlayFrameFor(
    int map_id) const {
  if (map_id < 0 || map_id >= deps_.overworld->materialized_map_count())
    return std::nullopt;
  const OverworldCanvasLayout layout = Layout();
  const int world = OverworldCanvasLayout::WorldForMap(map_id);
  if (world >= kOverworldWorldCount)
    return std::nullopt;
  if (!layout.IsUnified() && world != *deps_.current_world)
    return std::nullopt;
  auto& canvas = *deps_.ow_map_canvas;
  auto* draw = canvas.draw_list();
  if (!draw)
    return std::nullopt;
  const float scale = canvas.global_scale() > 0 ? canvas.global_scale() : 1.0f;
  const ImVec2 block = layout.BlockOrigin(world);
  MapOverlayFrame frame;
  frame.scale = scale;
  frame.draw = draw;
  frame.origin = ImVec2(canvas.zero_point().x + canvas.scrolling().x +
                            (block.x + OverworldCanvasLayout::GridX(map_id) *
                                           kOverworldMapSizePx) *
                                scale,
                        canvas.zero_point().y + canvas.scrolling().y +
                            (block.y + OverworldCanvasLayout::GridY(map_id) *
                                           kOverworldMapSizePx) *
                                scale);
  frame.clip_min = canvas.zero_point();
  frame.clip_max =
      ImVec2(canvas.zero_point().x + canvas.canvas_size().x * scale,
             canvas.zero_point().y + canvas.canvas_size().y * scale);
  return frame;
}

absl::StatusOr<uint16_t> TilePaintingManager::ReadMapCell(int map_id, int x,
                                                          int y) const {
  if (map_id < 0 || map_id >= deps_.overworld->materialized_map_count()) {
    return absl::OutOfRangeError("Map is outside the ROM map model");
  }
  if (x < 0 || x >= kTilesPerMap || y < 0 || y >= kTilesPerMap) {
    return absl::OutOfRangeError("Cell is outside the map");
  }
  const int world = OverworldCanvasLayout::WorldForMap(map_id);
  if (world >= kOverworldWorldCount) {
    return absl::OutOfRangeError("Map is outside the three overworld worlds");
  }
  const int world_x = OverworldCanvasLayout::GridX(map_id) * kTilesPerMap + x;
  const int world_y = OverworldCanvasLayout::GridY(map_id) * kTilesPerMap + y;
  if (callbacks_.is_project_tile &&
      callbacks_.is_project_tile(world, world_x, world_y)) {
    return absl::FailedPreconditionError("Cell is project terrain");
  }
  const auto& tiles = deps_.overworld->GetMapTiles(world);
  if (world_x >= static_cast<int>(tiles.size()) ||
      world_y >= static_cast<int>(tiles[world_x].size())) {
    return absl::OutOfRangeError("Cell is outside the loaded world");
  }
  return tiles[world_x][world_y];
}

void TilePaintingManager::DrawMapCellsGhost(int map_id,
                                            const std::vector<GhostCell>& cells,
                                            int tile_alpha) {
  const OverworldCanvasLayout layout = Layout();
  if (cells.empty() || map_id < 0 ||
      map_id >= deps_.overworld->materialized_map_count()) {
    return;
  }
  const int target_world = OverworldCanvasLayout::WorldForMap(map_id);
  if (!layout.IsUnified() && target_world != *deps_.current_world) {
    return;
  }
  const ImVec2 block_origin_px = layout.BlockOrigin(target_world);
  const int origin_x = OverworldCanvasLayout::GridX(map_id) * kTilesPerMap;
  const int origin_y = OverworldCanvasLayout::GridY(map_id) * kTilesPerMap;
  int min_x = kTilesPerMap, min_y = kTilesPerMap, max_x = -1, max_y = -1;
  for (const auto& cell : cells) {
    if (!cell.draw_tile)
      continue;
    min_x = std::min(min_x, cell.x);
    min_y = std::min(min_y, cell.y);
    max_x = std::max(max_x, cell.x);
    max_y = std::max(max_y, cell.y);
  }
  if (max_x >= 0) {
    // One brush over the bounding box; only proposal cells are drawn.
    TileBrush brush{max_x - min_x + 1, max_y - min_y + 1, {}};
    brush.tile_ids.assign(brush.width * brush.height, 0);
    std::vector<bool> mask(brush.tile_ids.size(), false);
    for (const auto& cell : cells) {
      if (!cell.draw_tile || cell.x < 0 || cell.x >= kTilesPerMap ||
          cell.y < 0 || cell.y >= kTilesPerMap)
        continue;
      const int index = (cell.y - min_y) * brush.width + (cell.x - min_x);
      brush.tile_ids[index] = cell.tile;
      mask[index] = true;
    }
    if (!ghost_previews_) {
      ghost_previews_ = std::make_unique<
          std::array<gfx::Bitmap, zelda3::kExpandedMapCount>>();
    }
    DrawBrushPieces(brush, {origin_x + min_x, origin_y + min_y}, tile_alpha,
                    *ghost_previews_, &mask, target_world, block_origin_px);
  }

  auto& canvas = *deps_.ow_map_canvas;
  const float scale = canvas.global_scale() > 0 ? canvas.global_scale() : 1.0f;
  const ImVec2 canvas_origin(canvas.zero_point().x + canvas.scrolling().x,
                             canvas.zero_point().y + canvas.scrolling().y);
  auto* draw = canvas.draw_list();
  if (!draw)
    return;
  draw->PushClipRect(
      canvas.zero_point(),
      ImVec2(canvas.zero_point().x + canvas.canvas_size().x * scale,
             canvas.zero_point().y + canvas.canvas_size().y * scale),
      true);
  for (const auto& cell : cells) {
    if (cell.x < 0 || cell.x >= kTilesPerMap || cell.y < 0 ||
        cell.y >= kTilesPerMap)
      continue;
    const float world_x0 =
        block_origin_px.x +
        static_cast<float>((origin_x + cell.x) * kTile16Size);
    const float world_y0 =
        block_origin_px.y +
        static_cast<float>((origin_y + cell.y) * kTile16Size);
    const ImVec2 start(canvas_origin.x + world_x0 * scale,
                       canvas_origin.y + world_y0 * scale);
    const ImVec2 end(
        canvas_origin.x + (world_x0 + static_cast<float>(kTile16Size)) * scale,
        canvas_origin.y + (world_y0 + static_cast<float>(kTile16Size)) * scale);
    if (cell.fill_color != 0)
      draw->AddRectFilled(start, end, cell.fill_color);
    if (cell.outline_color != 0)
      draw->AddRect(start, end, cell.outline_color, 0.0f, 2.0f);
  }
  draw->PopClipRect();
}

void TilePaintingManager::RefreshChangedMaps(const ChangedMaps& changed_maps) {
  for (int map = 0; map < deps_.overworld->materialized_map_count(); ++map) {
    if (changed_maps[map]) {
      if ((*deps_.maps_bmp)[map].is_active()) {
        gfx::Arena::Get().QueueTextureCommand(
            gfx::Arena::TextureCommandType::UPDATE, &(*deps_.maps_bmp)[map]);
      }
      callbacks_.refresh_overworld_map_on_demand(map);
    }
  }
}

bool TilePaintingManager::PaintTile(TilePosition position, int tile_id,
                                    ChangedMaps& changed_maps) {
  return PaintWorldTile(*deps_.current_world, position, tile_id, changed_maps);
}

bool TilePaintingManager::PaintWorldTile(int world, TilePosition position,
                                         int tile_id, ChangedMaps& changed_maps,
                                         bool provisional) {
  if (IsProjectTileForWorld(world, position) ||
      !IsValidTileForWorld(world, position)) {
    return false;
  }
  auto& old_id = deps_.overworld->GetMapTiles(world)[position.x][position.y];
  const int map = MapIndexForGridPosition(world, position.x / kTilesPerMap,
                                          position.y / kTilesPerMap);
  if (provisional) {
    // The one-shot stamp visits each opaque cell once. Matching cells
    // participate in conflict checks but never go into the Undo action.
    active_stroke_snapshots_.push_back(StrokeCellSnapshot{
        world, map, position, old_id, static_cast<uint16_t>(tile_id)});
  }
  if (old_id == tile_id)
    return false;
  if (!provisional)
    RecordStrokeSnapshotIfNeeded(world, map, position, old_id);
  callbacks_.create_undo_point(map, world, position.x, position.y, old_id);
  old_id = tile_id;
  changed_maps[map] = true;
  (*deps_.maps_bmp)[map].set_modified(true);
  // Draw with the destination map's graphics: a stroke can cross into an
  // area whose sheets differ from the current map's blockset.
  const auto pixels = Tile16PixelsForMap(map, tile_id);
  if (!pixels.empty()) {
    RenderMapTile(map, position, pixels);
  }
  return true;
}

std::vector<uint8_t> TilePaintingManager::Tile16PixelsForMap(
    int map_id, int tile_id) const {
  const auto* map =
      deps_.overworld ? deps_.overworld->overworld_map(map_id) : nullptr;
  if (map && map->is_built() && !map->current_tile16_blockset().empty()) {
    auto pixels =
        Tile16PixelsFromBlockset(map->current_tile16_blockset(), tile_id);
    if (!pixels.empty()) {
      return pixels;
    }
  }
  if (deps_.tile16_blockset && deps_.tile16_blockset->atlas.is_active()) {
    return gfx::GetTilemapData(*deps_.tile16_blockset, tile_id);
  }
  return {};
}

void TilePaintingManager::RenderMapTile(int map_id, TilePosition position,
                                        const std::vector<uint8_t>& tile_data) {
  if (map_id < 0 || map_id >= static_cast<int>(deps_.maps_bmp->size())) {
    return;
  }
  auto& bitmap = (*deps_.maps_bmp)[map_id];
  if (!bitmap.is_active() || tile_data.size() < kTile16Size * kTile16Size) {
    return;
  }
  const int pixel_x = position.x % kTilesPerMap * kTile16Size;
  const int pixel_y = position.y % kTilesPerMap * kTile16Size;
  for (int y = 0; y < kTile16Size; ++y) {
    for (int x = 0; x < kTile16Size; ++x) {
      const int offset = (pixel_y + y) * kOverworldMapSize + pixel_x + x;
      if (offset >= 0 && offset < static_cast<int>(bitmap.size())) {
        bitmap.WriteToPixel(offset, tile_data[y * kTile16Size + x]);
      }
    }
  }
  bitmap.set_modified(true);
}

void TilePaintingManager::RenderUpdatedMapBitmap(
    const ImVec2& position, const std::vector<uint8_t>& tile_data) {
  RenderMapTile(*deps_.current_map,
                {static_cast<int>(std::floor(position.x / kTile16Size)),
                 static_cast<int>(std::floor(position.y / kTile16Size))},
                tile_data);
  if (*deps_.current_map >= 0 &&
      *deps_.current_map < deps_.overworld->materialized_map_count() &&
      (*deps_.maps_bmp)[*deps_.current_map].is_active()) {
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::UPDATE,
        &(*deps_.maps_bmp)[*deps_.current_map]);
  }
}

void TilePaintingManager::CaptureSelection() {
  auto& canvas = *deps_.ow_map_canvas;
  const auto points = canvas.selected_points();
  if (points.size() != 2) {
    return;
  }
  const OverworldCanvasLayout layout = Layout();
  int target_world = *deps_.current_world;
  ImVec2 block_origin(0.0f, 0.0f);
  ImVec2 p0 = points[0];
  ImVec2 p1 = points[1];
  if (layout.IsUnified()) {
    const auto start = ResolveCanvasPoint(points[0]);
    if (!start) {
      canvas.ClearSelection();
      return;
    }
    target_world = start->world;
    block_origin = layout.BlockOrigin(target_world);
    p0 = ImVec2(points[0].x - block_origin.x, points[0].y - block_origin.y);
    p1 = ImVec2(points[1].x - block_origin.x, points[1].y - block_origin.y);
  }
  const int max_rows = AllocatedRowsForWorld(target_world);
  if (max_rows <= 0) {
    canvas.ClearSelection();
    return;
  }
  const int left = std::clamp(
      static_cast<int>(std::floor(std::min(p0.x, p1.x) / kTile16Size)), 0,
      8 * kTilesPerMap - 1);
  const int top = std::clamp(
      static_cast<int>(std::floor(std::min(p0.y, p1.y) / kTile16Size)), 0,
      max_rows * kTilesPerMap - 1);
  const int right = std::clamp(
      static_cast<int>(std::floor(std::max(p0.x, p1.x) / kTile16Size)), 0,
      8 * kTilesPerMap - 1);
  const int bottom = std::clamp(
      static_cast<int>(std::floor(std::max(p0.y, p1.y) / kTile16Size)), 0,
      max_rows * kTilesPerMap - 1);
  TileBrush captured{right - left + 1, bottom - top + 1, {}};
  if (captured.width <= 0 || captured.height <= 0) {
    canvas.ClearSelection();
    return;
  }
  for (int y = top; y <= bottom; ++y) {
    for (int x = left; x <= right; ++x) {
      const auto tile = ReadWorldTile(target_world, {x, y});
      if (!tile.ok()) {
        canvas.ClearSelection();
        return;
      }
      captured.tile_ids.push_back(*tile);
    }
  }
  auto* sel = canvas.mutable_selected_points();
  sel->clear();
  sel->push_back(ImVec2(block_origin.x + left * kTile16Size,
                        block_origin.y + top * kTile16Size));
  sel->push_back(ImVec2(block_origin.x + right * kTile16Size,
                        block_origin.y + bottom * kTile16Size));
  brush_ = std::move(captured);
  selection_id_ = NextBrushSelectionId();
  last_selection_id_ = selection_id_;
  *deps_.selected_tile16_ids = brush_.tile_ids;
}

void TilePaintingManager::CheckForSelectRectangle() {
  CheckForSelectRectangleInternal(/*draw_brush_preview=*/true);
}

void TilePaintingManager::CheckForSelectRectangleInternal(
    bool draw_brush_preview) {
  auto& canvas = *deps_.ow_map_canvas;
  const OverworldCanvasLayout layout = Layout();
  const bool unified = layout.IsUnified();
  const bool was_active = canvas.select_rect_active();
  if (suppress_selection_until_release_) {
    return;
  }
  if (!ImGui::GetIO().WantTextInput &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    // Shift+right-click opens the map context menu instead of sampling.
    selection_gesture_owned_ =
        canvas.IsMouseHovering() && ImGui::IsItemActive() &&
        !ImGui::GetIO().KeyShift &&
        (!unified || ResolveHoveredCanvasTile().has_value());
  }
  const float scale = canvas.global_scale() > 0 ? canvas.global_scale() : 1.0f;
  canvas.DrawSelectRect(*deps_.current_map, kTile16Size, scale);
  if (canvas.selected_tile_pos().x >= 0.0f &&
      canvas.selected_tile_pos().y >= 0.0f) {
    absl::StatusOr<uint16_t> tile = absl::OutOfRangeError("Outside world");
    if (unified) {
      if (const auto resolved = ResolveHoveredCanvasTile()) {
        tile = ReadWorldTile(resolved->world, resolved->position);
      }
    } else {
      const ImVec2 picked = canvas.selected_tile_pos();
      tile = ReadTile(TilePosition{static_cast<int>(std::lround(picked.x)),
                                   static_cast<int>(std::lround(picked.y))});
    }
    if (selection_gesture_owned_ && tile.ok()) {
      // Same path as the I key: keeps staged Tile16 edits guarded.
      const int tile_id = *tile;
      if (callbacks_.request_tile16_selection) {
        callbacks_.request_tile16_selection(tile_id);
      } else {
        *deps_.current_tile16 = tile_id;
      }
      callbacks_.scroll_blockset_to_current_tile();
    }
    canvas.set_selected_tile_pos(ImVec2(-1, -1));
  }
  if (!was_active && canvas.select_rect_active()) {
    // A new manual sample supersedes the Pattern Book selection, including
    // when the sampled rectangle happens to contain the same tile IDs.
    by_destination_ = false;
    verified_eval_ = nullptr;
    verified_preview_ = {};
    external_brush_active_ = false;
    if (selection_gesture_owned_ && canvas.IsMouseHovering()) {
      CaptureSelection();
    } else {
      canvas.ClearSelection();
    }
  }
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
    selection_gesture_owned_ = false;
  }
  if (!canvas.select_rect_active() && !external_brush_active_) {
    brush_ = {};
    selection_id_ = 0;
    deps_.selected_tile16_ids->clear();
  }
  if (!by_destination_ && draw_brush_preview && selection_brush() &&
      canvas.IsMouseHovering()) {
    if (unified) {
      if (const auto resolved = ResolveHoveredCanvasTile()) {
        DrawBrushPreview(*selection_brush(), resolved->position,
                         /*mark_selection=*/true, 180, resolved->world,
                         layout.BlockOrigin(resolved->world));
      }
    } else {
      DrawBrushPreview(*selection_brush(), HoveredTile(),
                       /*mark_selection=*/true, 180);
    }
  }
}

bool TilePaintingManager::DrawBrushPreview(const TileBrush& brush,
                                           TilePosition anchor,
                                           bool mark_selection, int alpha,
                                           std::optional<int> target_world,
                                           ImVec2 block_origin_px) {
  auto& canvas = *deps_.ow_map_canvas;
  if (mark_selection) {
    auto* points = canvas.mutable_selected_points();
    points->clear();
    points->push_back(ImVec2(block_origin_px.x + anchor.x * kTile16Size,
                             block_origin_px.y + anchor.y * kTile16Size));
    points->push_back(ImVec2(
        block_origin_px.x + (anchor.x + brush.width - 1) * kTile16Size,
        block_origin_px.y + (anchor.y + brush.height - 1) * kTile16Size));
  }
  if (brush.HasTransparentTile()) {
    std::vector<bool> mask(brush.tile_ids.size(), true);
    for (size_t i = 0; i < brush.tile_ids.size(); ++i) {
      if (TileBrush::IsTransparent(brush.tile_ids[i])) {
        mask[i] = false;
      }
    }
    return DrawBrushPieces(brush, anchor, alpha, map_brush_previews_, &mask,
                           target_world, block_origin_px);
  }
  return DrawBrushPieces(brush, anchor, alpha, map_brush_previews_, nullptr,
                         target_world, block_origin_px);
}

bool TilePaintingManager::DrawBrushPieces(
    const TileBrush& brush, TilePosition anchor, int alpha,
    std::array<gfx::Bitmap, zelda3::kExpandedMapCount>& storage,
    const std::vector<bool>* mask, std::optional<int> target_world,
    ImVec2 block_origin_px) {
  auto& canvas = *deps_.ow_map_canvas;
  // Build each destination piece once. The selected/pinned map's atlas is
  // only a fallback for synthetic or unavailable map data.
  std::array<MapBrushPreview, zelda3::kExpandedMapCount> pieces;
  std::array<bool, zelda3::kExpandedMapCount> has_piece{};
  const int world = target_world.value_or(*deps_.current_world);
  const int first_x = std::max(0, anchor.x) / kTilesPerMap;
  const int first_y = std::max(0, anchor.y) / kTilesPerMap;
  const int last_x = std::min(255, anchor.x + brush.width - 1) / kTilesPerMap;
  const int last_y = std::min(255, anchor.y + brush.height - 1) / kTilesPerMap;
  for (int my = first_y; my <= last_y; ++my) {
    for (int mx = first_x; mx <= last_x; ++mx) {
      if (!IsValidMapGridPosition(world, mx, my))
        continue;
      const int map_id = MapIndexForGridPosition(world, mx, my);
      if (IsProjectTileForWorld(world,
                                {mx * kTilesPerMap, my * kTilesPerMap}) ||
          map_id >= deps_.overworld->materialized_map_count())
        continue;
      const auto* map = deps_.overworld->overworld_map(map_id);
      if (!map)
        continue;
      if (!map->is_built() && !deps_.overworld->EnsureMapBuilt(map_id).ok())
        continue;
      const auto& source = map->current_tile16_blockset();
      if (source.empty())
        continue;
      auto& piece = pieces[map_id];
      piece = BuildMapBrushPreview(brush, anchor.x, anchor.y, mx, my, source);
      if (piece.pixels.empty())
        continue;
      auto& preview = storage[map_id];
      SyncMapBrushPreview(piece, map->current_palette(), preview);
      // SnesPalette equality ignores transparency changes.
      if (preview.is_active() &&
          !SamePreviewPalette(preview.palette(), map->current_palette())) {
        preview.SetPalette(map->current_palette());
        if (preview.texture())
          preview.UpdateTexture();
      }
      // Inspect the upload queue once per page, outside the cell loop.
      has_piece[map_id] = !by_destination_ ||
                          &storage != &map_brush_previews_ ||
                          PreviewUploadReady(preview);
    }
  }
  const float scale = canvas.global_scale() > 0 ? canvas.global_scale() : 1.0f;
  const ImVec2 canvas_origin(canvas.zero_point().x + canvas.scrolling().x,
                             canvas.zero_point().y + canvas.scrolling().y);
  auto* draw = canvas.draw_list();
  if (!draw) {
    return false;
  }
  bool visible = false;
  draw->PushClipRect(
      canvas.zero_point(),
      ImVec2(canvas.zero_point().x + canvas.canvas_size().x * scale,
             canvas.zero_point().y + canvas.canvas_size().y * scale),
      true);
  {
    gui::ScopedNearestSampling nearest_sampling(draw);
    const auto lo = draw->GetClipRectMin();
    const auto hi = draw->GetClipRectMax();
    for (int y = 0; y < brush.height; ++y) {
      for (int x = 0; x < brush.width; ++x) {
        if (mask && !(*mask)[y * brush.width + x])
          continue;
        const int id = brush.at(x, y);
        const TilePosition position{anchor.x + x, anchor.y + y};
        if (!IsValidTileForWorld(world, position))
          continue;
        const int map_id = MapIndexForGridPosition(
            world, position.x / kTilesPerMap, position.y / kTilesPerMap);
        const bool project_tile = IsProjectTileForWorld(world, position);
        const bool use_piece = !project_tile && has_piece[map_id];
        const gfx::Bitmap* source_atlas =
            project_tile ? (callbacks_.project_tile_atlas
                                ? callbacks_.project_tile_atlas(map_id)
                                : nullptr)
                         : (use_piece ? &storage[map_id]
                                      : &deps_.tile16_blockset->atlas);
        if (!source_atlas)
          continue;
        const auto& atlas = *source_atlas;
        if (by_destination_ && &storage == &map_brush_previews_ && !use_piece)
          continue;
        if (!atlas.is_active() || !atlas.texture() || atlas.width() < 16 ||
            atlas.height() < 16)
          continue;
        const int columns = atlas.width() / 16;
        const int source_x = use_piece
                                 ? (position.x - pieces[map_id].tile_x) * 16
                                 : id % columns * 16;
        const int source_y = use_piece
                                 ? (position.y - pieces[map_id].tile_y) * 16
                                 : id / columns * 16;
        if (source_y + 16 > atlas.height())
          continue;
        const float world_x0 =
            block_origin_px.x + static_cast<float>(position.x * kTile16Size);
        const float world_y0 =
            block_origin_px.y + static_cast<float>(position.y * kTile16Size);
        const ImVec2 start(canvas_origin.x + world_x0 * scale,
                           canvas_origin.y + world_y0 * scale);
        const ImVec2 end(
            canvas_origin.x +
                (world_x0 + static_cast<float>(kTile16Size)) * scale,
            canvas_origin.y +
                (world_y0 + static_cast<float>(kTile16Size)) * scale);
        const ImVec2 uv0(static_cast<float>(source_x) / atlas.width(),
                         static_cast<float>(source_y) / atlas.height());
        const ImVec2 uv1(uv0.x + 16.0f / atlas.width(),
                         uv0.y + 16.0f / atlas.height());
        const int vertices = draw->VtxBuffer.Size;
        draw->AddImage(
            (ImTextureID)(intptr_t)atlas.texture(), start, end, uv0, uv1,
            ImGui::GetColorU32(static_cast<ImVec4>(gui::Color{
                1.0f, 1.0f, 1.0f, static_cast<float>(alpha) / 255.0f})));
        // ImGui can submit quads outside the clip. A transparent anchor or
        // an offscreen quad alone cannot authorize a destination stamp.
        if (!visible && draw->VtxBuffer.Size > vertices &&
            std::max(start.x, lo.x) < std::min(end.x, hi.x) &&
            std::max(start.y, lo.y) < std::min(end.y, hi.y))
          visible = true;
      }
    }
  }
  draw->PopClipRect();
  return visible;
}

// ---------------------------------------------------------------------------
// PickTile16FromHoveredCanvas - eyedropper tool
// ---------------------------------------------------------------------------
bool TilePaintingManager::PickTile16FromHoveredCanvas() {
  if (!deps_.ow_map_canvas->IsMouseHovering()) {
    return false;
  }

  int target_world = *deps_.current_world;
  TilePosition target_pos = HoveredTile();
  if (Layout().IsUnified()) {
    const auto resolved = ResolveHoveredCanvasTile();
    if (!resolved) {
      return false;
    }
    target_world = resolved->world;
    target_pos = resolved->position;
  }

  absl::StatusOr<uint16_t> tile = absl::OutOfRangeError("Outside world");
  const bool check_event_overlay =
      ((callbacks_.is_event_overlay_edit_mode &&
        callbacks_.is_event_overlay_edit_mode()) ||
       (callbacks_.is_event_overlay_preview_enabled &&
        callbacks_.is_event_overlay_preview_enabled())) &&
      callbacks_.lookup_event_overlay_tile;
  if (check_event_overlay) {
    if (const auto ev_tile = callbacks_.lookup_event_overlay_tile(
            target_world, target_pos.x, target_pos.y)) {
      tile = *ev_tile;
    }
  }
  if (!tile.ok()) {
    tile = ReadWorldTile(target_world, target_pos);
  }
  if (!tile.ok()) {
    return false;
  }
  const int tile_id = *tile;

  if (callbacks_.request_tile16_selection) {
    callbacks_.request_tile16_selection(tile_id);
  } else {
    *deps_.current_tile16 = tile_id;
  }

  callbacks_.scroll_blockset_to_current_tile();
  return true;
}

void TilePaintingManager::ApplyModeSwitch(EditingMode next_mode) {
  SuspendCanvasGestures();
  if (callbacks_.cancel_entity_drag) {
    callbacks_.cancel_entity_drag();
  }
  if (callbacks_.stop_annotations) {
    callbacks_.stop_annotations();
  }
  if (callbacks_.set_editing_mode) {
    callbacks_.set_editing_mode(next_mode);
    return;
  }
  if (deps_.current_mode) {
    *deps_.current_mode = next_mode;
  }
  if (deps_.entity_edit_mode) {
    *deps_.entity_edit_mode = EntityEditMode::NONE;
  }
  if (deps_.ow_map_canvas) {
    deps_.ow_map_canvas->SetUsageMode(
        next_mode == EditingMode::MOUSE ? gui::CanvasUsage::kEntityManipulation
                                        : gui::CanvasUsage::kTilePainting);
  }
  if (callbacks_.sync_split_canvas_settings) {
    callbacks_.sync_split_canvas_settings();
  }
}

// ---------------------------------------------------------------------------
// ToggleBrushTool - switch between DRAW_TILE and MOUSE modes
// ---------------------------------------------------------------------------
void TilePaintingManager::ToggleBrushTool() {
  if (!deps_.current_mode) {
    return;
  }
  const EditingMode next_mode = (*deps_.current_mode == EditingMode::DRAW_TILE)
                                    ? EditingMode::MOUSE
                                    : EditingMode::DRAW_TILE;
  ApplyModeSwitch(next_mode);
}

// ---------------------------------------------------------------------------
// ActivateFillTool - toggle FILL_TILE mode on/off
// ---------------------------------------------------------------------------
void TilePaintingManager::ActivateFillTool() {
  if (!deps_.current_mode) {
    return;
  }
  const EditingMode next_mode = (*deps_.current_mode == EditingMode::FILL_TILE)
                                    ? EditingMode::DRAW_TILE
                                    : EditingMode::FILL_TILE;
  ApplyModeSwitch(next_mode);
}

}  // namespace yaze::editor
