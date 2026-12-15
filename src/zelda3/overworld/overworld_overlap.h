#ifndef YAZE_ZELDA3_OVERWORLD_OVERWORLD_OVERLAP_H_
#define YAZE_ZELDA3_OVERWORLD_OVERWORLD_OVERLAP_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "absl/status/statusor.h"
#include "app/gfx/types/snes_tile.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::zelda3::overlap {

// A placement diagnostic, not an emulated pose. The anchor is the center of
// the foot contact line. Both forms retain the same 16px movement probes.
enum class Form { kLink, kMinish };
enum class Ink { kBody, kCovered, kOpenFoot, kBlockedFoot, kUnknownFoot };

struct Pixel {
  int x, y;
  Ink ink;
};

struct Coverage {
  int body_open = 0, body_blocked = 0, body_unknown = 0;
  int covered_open = 0, covered_blocked = 0, covered_unknown = 0;
  int backdrop_matches = 0, open_backdrop_matches = 0, unresolved_colors = 0;

  void Add(int terrain, bool open, bool covered, int shade, int backdrop) {
    if (terrain < 0) {
      ++body_unknown;
      covered_unknown += covered;
    } else if (open) {
      ++body_open;
      covered_open += covered;
    } else {
      ++body_blocked;
      covered_blocked += covered;
    }
    if (!covered)
      return;
    if (shade < 0 || backdrop < 0) {
      ++unresolved_colors;
    } else if (shade == backdrop) {
      ++backdrop_matches;
      if (terrain >= 0 && open)
        ++open_backdrop_matches;
    }
  }
};

struct Source {
  int screen, x, y;  // Area-local Tile8 origin in pixels.
  int tile16, tile8, sheet, palette;
  int ground_tile8, terrain;
  bool priority, display_override;
  int covered = 0;
  int transparent = 0;
  int probes = 0;
  int page_uses = 0;
  bool page_override = false;
  bool sheet_override = false;
  const char* graphics_source = "unavailable";
  bool mirrored_donor = false;
  int backdrop = -1;
  Coverage coverage{};
};

struct Report {
  int area_width = 0;
  int area_height = 0;
  int parent = -1;
  int screen = -1;
  int backdrop = -1;
  Coverage coverage{};
  int covered = 0;
  int visible = 0;
  int clipped = 0;
  int blocked = 0;
  int unknown = 0;
  std::vector<Pixel> pixels;
  std::vector<Source> sources;
};

// A user-supplied Tile16 landmark, independent of any script or trigger.
struct Anchor {
  int tile_x, tile_y;
  int dx, dy, pixels;
};

inline absl::StatusOr<Anchor> MeasureAnchor(const Report& area, int x, int y,
                                            int tile_x, int tile_y) {
  if (tile_x < 0 || tile_y < 0 || tile_x >= area.area_width / 16 ||
      tile_y >= area.area_height / 16)
    return absl::InvalidArgumentError("Anchor outside selected area");
  const double distance = std::hypot(tile_x * 16 + 8 - x, tile_y * 16 + 8 - y);
  return Anchor{tile_x, tile_y, tile_x - x / 16, tile_y - y / 16,
                static_cast<int>(std::lround(distance))};
}

// Row half-widths create a neutral head, shoulders, torso and two boots.
// Small art does not grant the player a narrower collision footprint.
inline bool Silhouette(Form form, int dx, int dy) {
  constexpr int widths[] = {3, 5, 6, 7, 7, 7, 7, 7, 6, 5, 4, 6,
                            7, 8, 8, 8, 7, 6, 5, 5, 5, 6, 6, 6};
  constexpr int small[] = {2, 3, 4, 5, 5, 5, 4, 3, 5, 5, 4, 3, 4, 4};
  const int row = dy + (form == Form::kLink ? 21 : 11);
  if (row < 0 || dy > 2)
    return false;
  const int half = form == Form::kLink ? widths[row] : small[row];
  return dx >= -half && dx < half && !(dy >= 0 && dx >= -1 && dx < 1);
}

inline bool OpenGround(uint8_t type, Form form,
                       const std::array<uint8_t, 4>& quadrants) {
  if (type != 0x65)
    return type == 0 || type == 0x22 || type == 0x48 || type == 0x64;
  if (form != Form::kMinish)
    return false;
  // Same shared-cell test as overworld-walk. A lone corner is insufficient.
  int open = 0;
  for (auto t : quadrants) {
    if (t == 0 || t == 0x48 || t == 0x65)
      ++open;
    else if (t != 1 && t != 2)
      return false;
  }
  return open >= 2;
}

inline void Sample(Report& out, Source& source, int x, int y, uint8_t color,
                   bool silhouette, bool foot, bool open, int shade = -1) {
  if (silhouette) {
    // Ordinary overworld sheets use two 3bpp halves. A resident 4bpp
    // replacement uses all four bits and only its zero index is transparent.
    const bool transparent = source.display_override && !source.mirrored_donor
                                 ? (color & 15) == 0
                                 : IsOverworldBackdropPixel(color);
    const bool covered = source.priority && !transparent;
    source.coverage.Add(source.terrain, open, covered, shade, source.backdrop);
    out.coverage.Add(source.terrain, open, covered, shade, source.backdrop);
    if (source.priority && transparent)
      ++source.transparent;
    if (covered) {
      ++out.covered;
      ++source.covered;
    } else {
      ++out.visible;
    }
    out.pixels.push_back({x, y, covered ? Ink::kCovered : Ink::kBody});
  }
  if (foot) {
    ++source.probes;
    if (source.terrain < 0)
      ++out.unknown;
    else if (!open)
      ++out.blocked;
    out.pixels.push_back({x, y,
                          source.terrain < 0 ? Ink::kUnknownFoot
                          : open             ? Ink::kOpenFoot
                                             : Ink::kBlockedFoot});
  }
}

inline constexpr std::array<uint8_t, 3> kAnchorColor = {255, 227, 79};

inline std::array<uint8_t, 3> Color(Ink ink) {
  switch (ink) {
    case Ink::kBody:
      return {49, 219, 255};
    case Ink::kCovered:
      return {255, 155, 40};
    case Ink::kOpenFoot:
      return {89, 255, 105};
    case Ink::kBlockedFoot:
      return {255, 47, 89};
    default:
      return {235, 235, 235};
  }
}

inline int PhysicalPage(int parent, int x, int y) {
  return parent + x / 512 + (y / 512) * 8;
}

// Never look up a neighbor outside the selected parent. A crossed seam
// inside a large area uses the other page's bindings and rendered pixels.
inline absl::StatusOr<Report> Inspect(Overworld& ow, int map_id, int x, int y,
                                      Form form) {
  const auto* selected = ow.overworld_map(map_id);
  if (!selected || map_id < 0 || map_id >= ow.materialized_map_count())
    return absl::InvalidArgumentError("Map is not loaded");
  Report out;
  out.parent = selected->parent();
  const auto* root = ow.overworld_map(out.parent);
  if (!root)
    return absl::FailedPreconditionError("Missing area parent");
  const auto size = root->area_size();
  const bool large = size == AreaSizeEnum::LargeArea ||
                     (size == AreaSizeEnum::SmallArea && root->is_large_map());
  const int width = large || size == AreaSizeEnum::WideArea ? 1024 : 512;
  const int height = large || size == AreaSizeEnum::TallArea ? 1024 : 512;
  out.area_width = width;
  out.area_height = height;
  if (x < 0 || y < 0 || x >= width || y >= height)
    return absl::InvalidArgumentError("Feet outside selected area");
  out.screen = PhysicalPage(out.parent, x, y);
  out.pixels.reserve(390);
  for (int dy = -21; dy <= 2; ++dy) {
    for (int dx = -8; dx < 8; ++dx) {
      const int px = x + dx, py = y + dy;
      if (px >= 0 && px < width && py >= 0 && py < height)
        continue;
      if (Silhouette(form, dx, dy))
        ++out.clipped;
      if (dy == 0 && (dx == -8 || dx == 0 || dx == 7))
        ++out.unknown;
    }
  }
  for (int sy = std::max(0, y - 21) / 512;
       sy <= std::min(height - 1, y + 2) / 512; ++sy) {
    for (int sx = std::max(0, x - 8) / 512;
         sx <= std::min(width - 1, x + 7) / 512; ++sx) {
      const int page = out.parent + sx + sy * 8;
      if (page >= ow.materialized_map_count())
        return absl::FailedPreconditionError("Missing area page");
      const auto status = ow.EnsureMapBuilt(page);
      if (!status.ok())
        return status;
      const auto* map = ow.overworld_map(page);
      if (!map || map->parent() != out.parent ||
          map->bitmap_data().size() != 512 * 512)
        return absl::FailedPreconditionError("Incomplete terrain bitmap");
      if (!map->graphics_warning().empty())
        return absl::FailedPreconditionError(map->graphics_warning());
      // Palette entry zero includes world defaults and any display overrides.
      const auto& palette = map->current_palette();
      const int backdrop = palette.size() ? palette[0].snes() & 0x7fff : -1;
      if (page == out.screen)
        out.backdrop = backdrop;
      const auto& grid = ow.GetMapTiles(WorldForOverworldMap(page));
      const auto& tiles = ow.tiles16_for_map_base(page);
      const auto types = ow.GetTile8CollisionTypes(page);
      const auto& display = map->graphics_display_override().display_words;
      const int ox = sx * 512, oy = sy * 512;
      for (int cy = std::max(oy, y - 21) / 8;
           cy <= std::min(oy + 511, y + 2) / 8; ++cy) {
        for (int cx = std::max(ox, x - 8) / 8;
             cx <= std::min(ox + 511, x + 7) / 8; ++cx) {
          int tx = (page % 8) * 32 + (cx % 64) / 2;
          int ty = ((page % 64) / 8) * 32 + (cy % 64) / 2;
          if (tx >= static_cast<int>(grid.size()) ||
              ty >= static_cast<int>(grid[tx].size()))
            return absl::FailedPreconditionError("Missing terrain cell");
          const uint16_t id = grid[tx][ty];
          if (id >= tiles.size())
            return absl::FailedPreconditionError("Missing Tile16 definition");
          const int q = (cx & 1) + 2 * (cy & 1);
          const auto override_tile = ow.FindPageTile16Definition(page, id);
          const auto& parts =
              (override_tile ? *override_tile : tiles[id]).tiles_info;
          auto it = display.find(id);
          auto visual = it == display.end()
                            ? parts[q]
                            : gfx::WordToTileInfo(it->second[q]);
          const auto binding = map->GraphicsSourceForCharacter(visual.id_);
          std::array<uint8_t, 4> quad{};
          if (types.ok()) {
            for (int i = 0; i < 4; ++i)
              quad[i] = (*types)[parts[i].id_ & 511];
          }
          Source source{page,
                        cx * 8,
                        cy * 8,
                        id,
                        visual.id_,
                        binding.sheet,
                        visual.palette_,
                        parts[q].id_,
                        types.ok() ? quad[q] : -1,
                        visual.over_ != 0,
                        it != display.end()};
          source.page_override = override_tile.has_value();
          source.backdrop = backdrop;
          source.sheet_override = binding.sheet_override;
          // Physical-page donor rules mirror ordinary 3bpp words. A mirrored
          // word alone does not make the underlying character four-bit.
          const auto& pages = map->graphics_display_override().physical_pages;
          const auto donor = pages.find(page);
          source.mirrored_donor =
              donor != pages.end() && donor->second.contains(id);
          using Kind = OverworldMap::GraphicsCharacterSource::Kind;
          switch (binding.kind) {
            case Kind::kAnimatedSheet:
              source.graphics_source = "animated";
              break;
            case Kind::kSheet:
              source.graphics_source = "sheet";
              break;
            case Kind::kGraphicsPreview:
              source.graphics_source = "preview";
              break;
            case Kind::kNone:
              break;
          }
          // Count placements on this physical page, not other pages whose
          // definitions or sheet bindings can differ despite an identical ID.
          const int top = ((page % 64) / 8) * 32;
          for (int col = (page % 8) * 32; col < (page % 8 + 1) * 32; ++col) {
            if (col >= static_cast<int>(grid.size()) ||
                top + 32 > static_cast<int>(grid[col].size()))
              return absl::FailedPreconditionError("Incomplete map grid");
            source.page_uses += std::count(grid[col].begin() + top,
                                           grid[col].begin() + top + 32, id);
          }
          const auto before = out.pixels.size();
          for (int py = std::max(cy * 8, y - 21);
               py <= std::min(cy * 8 + 7, y + 2); ++py) {
            for (int px = std::max(cx * 8, x - 8);
                 px <= std::min(cx * 8 + 7, x + 7); ++px) {
              const auto index = map->bitmap_data()[(py - oy) * 512 + px - ox];
              const int shade =
                  index < palette.size() ? palette[index].snes() & 0x7fff : -1;
              Sample(out, source, px, py, index,
                     Silhouette(form, px - x, py - y),
                     py == y && (px == x - 8 || px == x || px == x + 7),
                     types.ok() && OpenGround(quad[q], form, quad), shade);
            }
          }
          if (before != out.pixels.size())
            out.sources.push_back(source);
        }
      }
    }
  }
  return out;
}
}  // namespace yaze::zelda3::overlap
#endif
