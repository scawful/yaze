#include "zelda3/dungeon/dimension_service.h"

#include <algorithm>
#include <optional>

#include "rom/rom.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/geometry/object_geometry.h"
#include "zelda3/dungeon/object_dimensions.h"

namespace yaze {
namespace zelda3 {

namespace {

bool HasMeasuredGeometry(
    const absl::StatusOr<GeometryBounds>& geometry_result) {
  return geometry_result.ok() && geometry_result->width_tiles > 0 &&
         geometry_result->height_tiles > 0;
}

std::optional<DimensionService::DimensionResult> ResolveExpandedDimensions(
    const RoomObject& obj) {
  if (!obj.is_expanded_) {
    return std::nullopt;
  }
  if (const ExpandedEntityCatalog* active =
          ExpandedEntityCatalog::ActiveCatalog();
      active != nullptr && active->FindObject(obj.expanded_id_) != nullptr) {
    const auto [w, h] =
        active->ResolveObjectDimensionsTiles(obj.expanded_id_, obj.size_);
    return DimensionService::DimensionResult{
        .offset_x_tiles = 0,
        .offset_y_tiles = 0,
        .width_tiles = std::max(1, w),
        .height_tiles = std::max(1, h),
    };
  }
  if (obj.rom_ != nullptr && obj.rom_->is_loaded()) {
    ExpandedEntityCatalog rom_catalog;
    if (rom_catalog.LoadFromRom(*obj.rom_).ok() &&
        rom_catalog.FindObject(obj.expanded_id_) != nullptr) {
      const auto [w, h] =
          rom_catalog.ResolveObjectDimensionsTiles(obj.expanded_id_, obj.size_);
      return DimensionService::DimensionResult{
          .offset_x_tiles = 0,
          .offset_y_tiles = 0,
          .width_tiles = std::max(1, w),
          .height_tiles = std::max(1, h),
      };
    }
  }
  return DimensionService::DimensionResult{
      .offset_x_tiles = 0,
      .offset_y_tiles = 0,
      .width_tiles = 2,
      .height_tiles = 2,
  };
}

}  // namespace

DimensionService& DimensionService::Get() {
  static DimensionService instance;
  return instance;
}

DimensionService::DimensionResult DimensionService::GetDimensions(
    const RoomObject& obj) const {
  if (const auto expanded = ResolveExpandedDimensions(obj);
      expanded.has_value()) {
    return *expanded;
  }

  // Try ObjectGeometry first (exact buffer-replay).
  auto geo_result = ObjectGeometry::Get().MeasureByObjectId(obj);
  if (HasMeasuredGeometry(geo_result)) {
    const auto& bounds = *geo_result;
    return DimensionResult{
        .offset_x_tiles = bounds.min_x_tiles,
        .offset_y_tiles = bounds.min_y_tiles,
        .width_tiles = std::max(1, bounds.width_tiles),
        .height_tiles = std::max(1, bounds.height_tiles),
    };
  }

  // Fall back to ObjectDimensionTable.
  auto& dim_table = ObjectDimensionTable::Get();
  if (dim_table.IsLoaded()) {
    auto sel = dim_table.GetSelectionBounds(obj.id_, obj.size_);
    return DimensionResult{
        .offset_x_tiles = sel.offset_x,
        .offset_y_tiles = sel.offset_y,
        .width_tiles = std::max(1, sel.width),
        .height_tiles = std::max(1, sel.height),
    };
  }

  // Last resort: match legacy `ObjectDrawer` default branch (separate X/Y
  // nibbles in `size_`, each 0..15 meaning span in tiles = nibble + 1).
  int size_h = obj.size_ & 0x0F;
  int size_v = (obj.size_ >> 4) & 0x0F;
  return DimensionResult{
      .offset_x_tiles = 0,
      .offset_y_tiles = 0,
      .width_tiles = std::max(1, size_h + 1),
      .height_tiles = std::max(1, size_v + 1),
  };
}

std::pair<int, int> DimensionService::GetPixelDimensions(
    const RoomObject& obj) const {
  auto result = GetDimensions(obj);
  return {result.width_pixels(), result.height_pixels()};
}

std::tuple<int, int, int, int> DimensionService::GetHitTestBounds(
    const RoomObject& obj) const {
  if (obj.is_expanded_) {
    const auto result = GetDimensions(obj);
    return {obj.x_ + result.offset_x_tiles, obj.y_ + result.offset_y_tiles,
            result.width_tiles, result.height_tiles};
  }

  auto geo_result = ObjectGeometry::Get().MeasureByObjectId(obj);
  if (HasMeasuredGeometry(geo_result)) {
    const auto selection = geo_result->GetSelectionBounds();
    return {obj.x_ + selection.x_tiles, obj.y_ + selection.y_tiles,
            selection.width_tiles, selection.height_tiles};
  }

  auto result = GetDimensions(obj);
  return {obj.x_ + result.offset_x_tiles, obj.y_ + result.offset_y_tiles,
          result.width_tiles, result.height_tiles};
}

std::tuple<int, int, int, int> DimensionService::GetSelectionBoundsPixels(
    const RoomObject& obj) const {
  if (obj.is_expanded_) {
    const auto result = GetDimensions(obj);
    const int x_px = (obj.x_ + result.offset_x_tiles) * 8;
    const int y_px = (obj.y_ + result.offset_y_tiles) * 8;
    return {x_px, y_px, result.width_pixels(), result.height_pixels()};
  }

  auto geo_result = ObjectGeometry::Get().MeasureByObjectId(obj);
  if (HasMeasuredGeometry(geo_result)) {
    const auto selection = geo_result->GetSelectionBounds();
    int x_px = (obj.x_ + selection.x_tiles) * 8;
    int y_px = (obj.y_ + selection.y_tiles) * 8;
    return {x_px, y_px, selection.width_pixels(), selection.height_pixels()};
  }

  auto result = GetDimensions(obj);
  int x_px = (obj.x_ + result.offset_x_tiles) * 8;
  int y_px = (obj.y_ + result.offset_y_tiles) * 8;
  return {x_px, y_px, result.width_pixels(), result.height_pixels()};
}

}  // namespace zelda3
}  // namespace yaze
