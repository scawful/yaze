#include "app/editor/overworld/catalog_drop_session.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/gfx/types/snes_tile.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::editor {
namespace {

constexpr int kTile16Px = 16;
constexpr int kCellsPerMap = 32;
constexpr int kMapsPerWorldRow = 8;
constexpr int kMapsPerWorld = 64;

class Hasher {
 public:
  void Bytes(const void* data, size_t size) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
      hash_ ^= p[i];
      hash_ *= 1099511628211ull;
    }
  }
  template <typename T>
  void Pod(const T& value) {
    Bytes(&value, sizeof(T));
  }
  void Str(const std::string& text) {
    Pod(static_cast<uint64_t>(text.size()));
    Bytes(text.data(), text.size());
  }
  template <typename T>
  void Vec(const std::vector<T>& values) {
    Pod(static_cast<uint64_t>(values.size()));
    if (!values.empty())
      Bytes(values.data(), values.size() * sizeof(T));
  }
  uint64_t value() const { return hash_; }

 private:
  uint64_t hash_ = 14695981039346656037ull;
};

bool SameDefinition(const gfx::Tile16& a, const gfx::Tile16& b) {
  for (int q = 0; q < 4; ++q)
    if (gfx::TileInfoToShort(zelda3::Tile16QuadrantInfo(a, q)) !=
        gfx::TileInfoToShort(zelda3::Tile16QuadrantInfo(b, q)))
      return false;
  return true;
}

uint64_t HashArt(const CatalogAssetPreview& art) {
  Hasher h;
  h.Pod(art.width);
  h.Pod(art.height);
  h.Pod(art.bpp);
  h.Pod(art.is_rgba);
  for (const auto& id : art.page_ids)
    h.Str(id);
  for (const auto& cell : art.source_cells) {
    h.Pod(cell.x);
    h.Pod(cell.y);
    h.Pod(cell.page);
    h.Pod(cell.page_tile);
    h.Pod(cell.h);
    h.Pod(cell.v);
  }
  h.Vec(art.indexed_pixels);
  h.Vec(art.palette);
  h.Vec(art.rgba_pixels);
  return h.value();
}

uint64_t HashDestination(const ProjectGraphicsImportContext& context) {
  Hasher h;
  h.Pod(static_cast<uint64_t>(context.characters.size()));
  for (const auto& character : context.characters)
    h.Bytes(character.data(), character.size());
  h.Bytes(context.palette.data(), sizeof(context.palette));
  h.Pod(static_cast<uint64_t>(context.character_sources.size()));
  for (const auto& source : context.character_sources)
    h.Str(source);
  h.Pod(static_cast<uint64_t>(context.definitions.size()));
  for (const auto& definition : context.definitions)
    for (int q = 0; q < 4; ++q)
      h.Pod(gfx::TileInfoToShort(zelda3::Tile16QuadrantInfo(definition, q)));
  return h.value();
}

uint64_t HashFootprint(const ProjectGraphicsImportContext& context,
                       const CatalogDropGeometry& g) {
  Hasher h;
  for (int y = 0; y < g.cells_h; ++y) {
    for (int x = 0; x < g.cells_w; ++x) {
      const int ax = g.anchor_x + x;
      const int ay = g.anchor_y + y;
      const bool inside = ax >= 0 && ay >= 0 && ax < context.grid_width &&
                          ay < context.grid_height;
      h.Pod(
          inside
              ? context.grid[static_cast<size_t>(ay) * context.grid_width + ax]
              : uint16_t{0xFFFF});
    }
  }
  return h.value();
}

uint64_t HashPlan(const CatalogDropReview& review) {
  Hasher h;
  const auto& plan = review.plan;
  const auto& stamp = plan.result.stamp;
  h.Pod(stamp.width);
  h.Pod(stamp.height);
  h.Vec(stamp.tile_ids);
  h.Vec(plan.rgba);
  h.Pod(plan.reused_cells);
  h.Pod(plan.reused_characters);
  h.Pod(plan.new_characters);
  h.Pod(plan.new_definitions);
  h.Pod(plan.can_place);
  h.Str(plan.reason);
  h.Pod(static_cast<uint64_t>(plan.result.definitions.size()));
  h.Pod(plan.result.resource_before == plan.result.resource_after);
  h.Pod(static_cast<uint64_t>(plan.result.palette_changes.size()));
  h.Str(review.blocked.value_or(std::string()));
  return h.value();
}

CatalogDropFingerprint MakeFingerprint(const CatalogDropReview& review) {
  CatalogDropFingerprint f;
  f.owner = review.context.owner;
  f.catalog_path = review.payload.catalog_path;
  f.source_id = review.payload.source_id;
  f.src_x = review.payload.x;
  f.src_y = review.payload.y;
  f.src_w = review.payload.width;
  f.src_h = review.payload.height;
  f.src_bpp = review.payload.bpp;
  f.art = HashArt(review.art);
  f.destination = HashDestination(review.context);
  f.world = review.geometry.world;
  f.map_id = review.target.map_id;
  f.parent_map_id = review.geometry.parent_map_id;
  f.anchor_x = review.geometry.anchor_x;
  f.anchor_y = review.geometry.anchor_y;
  f.grid_width = review.context.grid_width;
  f.grid_height = review.context.grid_height;
  f.footprint = HashFootprint(review.context, review.geometry);
  Hasher grid;
  grid.Vec(review.context.grid);
  f.grid = grid.value();
  f.plan = HashPlan(review);
  return f;
}

}  // namespace

std::optional<std::string> CatalogDropDestinationRefusal(
    const CatalogDropDestinationFacts& facts) {
  if (facts.lyra_preview)
    return "Lyra preview is read-only; catalog art cannot be placed on it.";
  if (facts.project_terrain)
    return "Project terrain maps are not ROM maps; catalog art drops cover ROM "
           "overworld maps only.";
  if (!facts.map_present)
    return "The map under the cursor is not a loaded ROM overworld map.";
  if (!facts.world_displayed)
    return "The destination world is not displayed; show it and drop again.";
  if (!facts.map_built)
    return "The map under the cursor has not been built yet; select it once "
           "so its graphics resolve, then drop again.";
  if (!facts.graphics_loaded)
    return "The map's resolved graphics or palette are not loaded.";
  if (facts.graphics_display_override)
    return "This area renders with a graphics display override, so a match "
           "would not be what the game shows. Clear the override first.";
  if (facts.unpublished_graphics_draft)
    return "This area shows an unpublished project-graphics draft. Publish or "
           "discard it first so matches refer to the graphics the game uses.";
  return std::nullopt;
}

absl::StatusOr<CatalogDropGeometry> ResolveCatalogDropGeometry(
    const CatalogDropTarget& target, int area_width, int area_height,
    int art_width, int art_height) {
  if (area_width <= 0 || area_height <= 0 || art_width <= 0 ||
      art_height <= 0 || target.parent_map_id < 0) {
    return absl::InvalidArgumentError("Invalid drop geometry.");
  }
  CatalogDropGeometry g;
  g.parent_map_id = target.parent_map_id;
  g.world = target.parent_map_id / kMapsPerWorld;
  if (g.world != target.world) {
    return absl::InvalidArgumentError(
        "The map's parent area belongs to a different world.");
  }
  g.origin_x = (target.parent_map_id % kMapsPerWorldRow) * kCellsPerMap;
  g.origin_y = ((target.parent_map_id % kMapsPerWorld) / kMapsPerWorldRow) *
               kCellsPerMap;
  g.area_width = area_width;
  g.area_height = area_height;
  g.anchor_x = target.tile_x - g.origin_x;
  g.anchor_y = target.tile_y - g.origin_y;
  g.cells_w = (art_width + kTile16Px - 1) / kTile16Px;
  g.cells_h = (art_height + kTile16Px - 1) / kTile16Px;
  if (g.anchor_x < 0 || g.anchor_y < 0 || g.anchor_x >= area_width ||
      g.anchor_y >= area_height) {
    return absl::OutOfRangeError(
        "The drop point is outside the destination's parent area.");
  }
  if (g.anchor_x + g.cells_w > area_width ||
      g.anchor_y + g.cells_h > area_height) {
    return absl::OutOfRangeError(absl::StrFormat(
        "The %dx%d-cell art starting at cell (%d,%d) leaves its %dx%d-cell "
        "area. Drop it nearer the area's top-left; art never spills into "
        "neighbouring areas.",
        g.cells_w, g.cells_h, g.anchor_x, g.anchor_y, area_width, area_height));
  }
  return g;
}

absl::StatusOr<CatalogAssetPreview> CropCatalogAssetToPayload(
    const CatalogAssetPreview& asset,
    const gui::CatalogArtDragPayload& payload) {
  if (payload.width <= 0 || payload.height <= 0 || payload.x < 0 ||
      payload.y < 0 || asset.width <= 0 || asset.height <= 0 ||
      payload.x + payload.width > asset.width ||
      payload.y + payload.height > asset.height) {
    return absl::InvalidArgumentError("Dropped catalog crop is out of bounds.");
  }
  const size_t pixels = static_cast<size_t>(asset.width) * asset.height;
  const bool has_indexed = asset.indexed_pixels.size() == pixels;
  const bool has_rgba = asset.rgba_pixels.size() == pixels * 4;
  if ((!asset.indexed_pixels.empty() && !has_indexed) ||
      (!asset.rgba_pixels.empty() && !has_rgba) ||
      (!has_indexed && !has_rgba)) {
    return absl::InvalidArgumentError(
        "Catalog art pixel data does not match its size.");
  }
  CatalogAssetPreview out;
  out.width = payload.width;
  out.height = payload.height;
  out.bpp = asset.bpp;
  out.palette = asset.palette;
  out.page_ids = asset.page_ids;
  for (const auto& cell : asset.source_cells) {
    if (cell.x * 8 < payload.x + payload.width &&
        cell.y * 8 < payload.y + payload.height && cell.x * 8 + 8 > payload.x &&
        cell.y * 8 + 8 > payload.y)
      out.source_cells.push_back(cell);
  }
  out.is_rgba = asset.is_rgba;
  out.rgba_source_loaded = asset.rgba_source_loaded;
  for (int y = 0; y < payload.height; ++y) {
    const size_t row = static_cast<size_t>(payload.y + y) * asset.width;
    if (has_indexed) {
      const auto begin = asset.indexed_pixels.begin() + row + payload.x;
      out.indexed_pixels.insert(out.indexed_pixels.end(), begin,
                                begin + payload.width);
    }
    if (has_rgba) {
      const auto begin = asset.rgba_pixels.begin() + (row + payload.x) * 4;
      out.rgba_pixels.insert(out.rgba_pixels.end(), begin,
                             begin + static_cast<size_t>(payload.width) * 4);
    }
  }
  return out;
}

std::optional<std::string> CatalogDropStaleReason(
    const CatalogDropFingerprint& a, const CatalogDropFingerprint& b) {
  if (a.owner != b.owner)
    return "the graphics owner (the open ROM session)";
  if (a.catalog_path != b.catalog_path || a.source_id != b.source_id ||
      a.src_x != b.src_x || a.src_y != b.src_y || a.src_w != b.src_w ||
      a.src_h != b.src_h || a.src_bpp != b.src_bpp)
    return "the catalog page or crop";
  if (a.art != b.art)
    return "the catalog art pixels";
  if (a.destination != b.destination)
    return "the destination graphics, palette or Tile16 page";
  if (a.world != b.world || a.map_id != b.map_id ||
      a.parent_map_id != b.parent_map_id || a.anchor_x != b.anchor_x ||
      a.anchor_y != b.anchor_y)
    return "the drop anchor";
  if (a.grid_width != b.grid_width || a.grid_height != b.grid_height)
    return "the destination area size";
  if (a.footprint != b.footprint)
    return "the map cells under the footprint";
  if (a.grid != b.grid)
    return "the destination area's map cells";
  if (a.plan != b.plan)
    return "the planned pixels or counts";
  return std::nullopt;
}

std::optional<std::string> CatalogDropPlanRefusal(
    const CatalogDropPlan& plan, const ProjectGraphicsImportContext& context,
    const CatalogDropGeometry& geometry) {
  if (!plan.can_place) {
    return plan.reason.empty() ? std::string("The planner blocked this drop.")
                               : plan.reason;
  }
  if (plan.new_characters > 0) {
    return absl::StrFormat(
        "Needs %d new graphics character(s). Exact-reuse drops only use "
        "characters the destination already has.",
        plan.new_characters);
  }
  if (plan.new_definitions > 0) {
    return absl::StrFormat(
        "Needs %d new Tile16 definition(s). Exact-reuse drops only use "
        "existing Tile16 IDs.",
        plan.new_definitions);
  }
  const auto& result = plan.result;
  if (result.resource_after != result.resource_before)
    return "The plan would change a graphics resource; drops never write "
           "assets.";
  if (!result.palette_changes.empty())
    return "The plan would change palette colors; drops never write "
           "palettes.";
  const auto& stamp = result.stamp;
  if (!stamp.valid())
    return "The plan has no opaque Tile16 to place.";
  if (stamp.width != geometry.cells_w || stamp.height != geometry.cells_h) {
    return absl::StrFormat(
        "The plan covers %dx%d cells but the reviewed footprint is %dx%d.",
        stamp.width, stamp.height, geometry.cells_w, geometry.cells_h);
  }
  for (const int id : stamp.tile_ids) {
    if (zelda3::TileBrush::IsTransparent(id))
      continue;
    if (id >= static_cast<int>(context.definitions.size())) {
      return absl::StrFormat(
          "The plan uses Tile16 0x%X, outside the destination's Tile16 page.",
          id);
    }
  }
  for (const auto& definition : result.definitions) {
    if (definition.tile_id < 0 ||
        definition.tile_id >= static_cast<int>(context.definitions.size()) ||
        !SameDefinition(context.definitions[definition.tile_id],
                        definition.tile_data)) {
      return absl::StrFormat(
          "The plan would redefine Tile16 0x%03X; drops "
          "never write definitions.",
          definition.tile_id);
    }
  }
  const size_t expected = static_cast<size_t>(stamp.width) * kTile16Px *
                          stamp.height * kTile16Px * 4;
  if (plan.rgba.size() != expected)
    return "The planner returned a preview of the wrong size.";
  return std::nullopt;
}

absl::StatusOr<CatalogDropReview> BuildCatalogDropReview(
    const gui::CatalogArtDragPayload& payload, const CatalogDropTarget& target,
    ProjectGraphicsImportContext context, const CatalogDropServices& services) {
  if (!services.resolve_art || !services.plan)
    return absl::FailedPreconditionError("Catalog drop services are missing.");
  if (!context.owner || context.grid_width < 1 || context.grid_height < 1 ||
      context.grid.size() !=
          static_cast<size_t>(context.grid_width) * context.grid_height) {
    return absl::FailedPreconditionError(
        "The destination's resolved graphics context is unavailable.");
  }
  auto resolved = services.resolve_art(payload);
  if (!resolved.ok())
    return resolved.status();
  auto art = CropCatalogAssetToPayload(*resolved, payload);
  if (!art.ok())
    return art.status();
  auto geometry = ResolveCatalogDropGeometry(
      target, context.grid_width, context.grid_height, art->width, art->height);
  if (!geometry.ok())
    return geometry.status();

  CatalogDropReview review;
  review.payload = payload;
  review.target = target;
  review.geometry = *geometry;
  review.art = std::move(*art);
  review.context = std::move(context);

  auto planned =
      services.plan(review.art, review.context, review.geometry.anchor_x,
                    review.geometry.anchor_y);
  if (!planned.ok()) {
    review.blocked = std::string(planned.status().message());
  } else {
    review.plan = std::move(*planned);
    review.blocked =
        CatalogDropPlanRefusal(review.plan, review.context, review.geometry);
    const auto& stamp = review.plan.result.stamp;
    if (stamp.width > 0 && stamp.height > 0 && stamp.width <= 256 &&
        stamp.height <= 256 &&
        review.plan.rgba.size() == static_cast<size_t>(stamp.width) *
                                       kTile16Px * stamp.height * kTile16Px *
                                       4) {
      review.preview_valid = true;
      review.preview_width = stamp.width * kTile16Px;
      review.preview_height = stamp.height * kTile16Px;
    }
  }
  review.fingerprint = MakeFingerprint(review);
  return review;
}

absl::StatusOr<CatalogDropReview> RecheckCatalogDropReview(
    const CatalogDropReview& reviewed, ProjectGraphicsImportContext context,
    const CatalogDropServices& services) {
  if (reviewed.blocked)
    return absl::FailedPreconditionError(*reviewed.blocked);
  auto fresh = BuildCatalogDropReview(reviewed.payload, reviewed.target,
                                      std::move(context), services);
  if (!fresh.ok()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Stale preview: it can no longer be recomputed (%s). Drop the art "
        "again.",
        fresh.status().message()));
  }
  if (const auto stale =
          CatalogDropStaleReason(reviewed.fingerprint, fresh->fingerprint)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Stale preview: %s changed since you dropped the art. Nothing was "
        "placed; drop it again.",
        *stale));
  }
  if (fresh->blocked)
    return absl::FailedPreconditionError(*fresh->blocked);
  return fresh;
}

absl::StatusOr<std::vector<CatalogDropCell>> BuildCatalogDropStencil(
    const CatalogDropReview& review) {
  if (review.blocked)
    return absl::FailedPreconditionError(*review.blocked);
  const auto& stamp = review.plan.result.stamp;
  const auto& g = review.geometry;
  const auto& context = review.context;
  if (!stamp.valid() || stamp.width != g.cells_w || stamp.height != g.cells_h)
    return absl::FailedPreconditionError("The reviewed stamp is invalid.");
  std::vector<CatalogDropCell> cells;
  for (int sy = 0; sy < stamp.height; ++sy) {
    for (int sx = 0; sx < stamp.width; ++sx) {
      const int id = stamp.at(sx, sy);
      if (zelda3::TileBrush::IsTransparent(id))
        continue;
      const int ax = g.anchor_x + sx;
      const int ay = g.anchor_y + sy;
      if (ax < 0 || ay < 0 || ax >= context.grid_width ||
          ay >= context.grid_height || id < 0 || id > 0xFFFF) {
        return absl::OutOfRangeError("A reviewed cell is outside its area.");
      }
      const int world_x = g.origin_x + ax;
      const int world_y = g.origin_y + ay;
      CatalogDropCell cell;
      cell.map_id = g.world * kMapsPerWorld +
                    (world_y / kCellsPerMap) * kMapsPerWorldRow +
                    world_x / kCellsPerMap;
      cell.cell.x = world_x % kCellsPerMap;
      cell.cell.y = world_y % kCellsPerMap;
      cell.cell.expected =
          context.grid[static_cast<size_t>(ay) * context.grid_width + ax];
      cell.cell.proposed = static_cast<uint16_t>(id);
      cells.push_back(cell);
    }
  }
  if (cells.empty())
    return absl::InvalidArgumentError("The art has no opaque cell to place.");
  return cells;
}

std::string CatalogDropCountsLine(const CatalogDropPlan& plan) {
  return absl::StrFormat(
      "reused cells %d | reused characters %d | new characters %d | new "
      "definitions %d",
      plan.reused_cells, plan.reused_characters, plan.new_characters,
      plan.new_definitions);
}

}  // namespace yaze::editor
