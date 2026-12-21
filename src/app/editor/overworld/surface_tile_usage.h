#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_edit_context.h"
#include "app/editor/overworld/surface_binding.h"
#include "core/gfx_sheet_source.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::editor::surface_usage {

// Save synchronizes aliases by file path. Equal pixels or equal sheet IDs
// alone do not make two worlds share an edit.
class SourceWorlds {
 public:
  using World = zelda3::GfxSheetWindowWorld;

  SourceWorlds(const std::optional<core::GfxSheetSource>& source,
               uint16_t sheet, std::optional<World> plane) {
    if (!plane)
      return;  // Shared graphics already scan every loaded map.
    worlds_.insert(*plane);
    if (!source)
      return;
    const auto& rows = source->world_sheets();
    const auto active = rows.find({static_cast<uint8_t>(*plane), sheet});
    if (active == rows.end() || active->second.path.empty())
      return;
    for (const auto& [key, row] : rows) {
      if (row.path != active->second.path)
        continue;
      if (key.second == sheet)
        worlds_.insert(static_cast<World>(key.first));
      else
        other_sheets_.insert(key.second);
    }
  }

  bool Includes(std::optional<World> world) const {
    return worlds_.empty() || (world && worlds_.contains(*world));
  }

  std::string Warning() const {
    std::string message;
    if (worlds_.size() > 1) {
      message = "These worlds share one source file. Saving affects ";
      const char* separator = "";
      for (World world : worlds_) {
        message += separator;
        switch (world) {
          case World::kLightWorld:
            message += "Light World";
            break;
          case World::kDarkWorld:
            message += "Dark World";
            break;
          case World::kSpecialWorld:
            message += "Special World";
            break;
          case World::kDungeon:
            message += "Dungeon";
            break;
          case World::kMinish:
            message += "World 4";
            break;
        }
        separator = ", ";
      }
      message += ".\n";
    }
    for (uint16_t id : other_sheets_)
      message += absl::StrFormat(
          "Sheet $%02X shares this file. Its uses are excluded.\n", id);
    return message;
  }

 private:
  std::set<World> worlds_;
  std::set<uint16_t> other_sheets_;
};

struct Hits {
  int count = 0;
  int first = -1;
  int quadrant = -1;
  int unknown = 0;
};

// Resolve each slot once, including slot 7's animated upper rows. Count
// actual rendered quadrant placements, not just references in definitions.
template <typename Cells>
Hits Count(const zelda3::OverworldMap& map,
           std::span<const gfx::Tile16> definitions, const Cells& cells,
           int sheet, int tile, bool minish) {
  Hits hits;
  if (cells.size() != 1024 || tile < 0 || tile >= 64) {
    hits.unknown = 1;
    return hits;
  }
  std::array<bool, 8> matches{}, unavailable{};
  using Kind = zelda3::OverworldMap::GraphicsCharacterSource::Kind;
  for (int slot = 0; slot < 8; ++slot) {
    const auto src = map.GraphicsSourceForCharacter(slot * 64 + tile);
    if (src.kind == Kind::kGraphicsPreview)
      continue;
    if (src.kind == Kind::kNone || (src.sheet_override && !minish)) {
      unavailable[slot] = true;
      continue;
    }
    matches[slot] = src.sheet == sheet;
  }
  const auto& overrides = map.graphics_display_override().display_words;
  for (int i = 0; i < 1024; ++i) {
    const int id = cells[i];
    if (id < 0 || static_cast<size_t>(id) >= definitions.size() ||
        overrides.contains(static_cast<uint16_t>(id))) {
      ++hits.unknown;
      continue;
    }
    for (int q = 0; q < 4; ++q) {
      const int ch = definitions[id].tiles_info[q].id_;
      if (ch >= 512 || ch < 0) {
        ++hits.unknown;
        continue;
      }
      if (ch % 64 != tile)
        continue;
      if (unavailable[ch / 64])
        ++hits.unknown;
      if (matches[ch / 64]) {
        if (hits.count++ == 0) {
          hits.first = i;
          hits.quadrant = q;
        }
      }
    }
  }
  return hits;
}

// Draw just this layer, including covered squares. The detached map already
// contains the host's exact slots. Replace the selected physical tile wherever
// it supplies a BG character, then run the normal Tile16 renderer.
inline absl::StatusOr<usage_preview::PreviewImage> StageLayer(
    zelda3::OverworldMap& copy, std::vector<gfx::Tile16> definitions,
    const plan_art::SurfacePlane& layer, const GraphicsEditTarget& target,
    const std::map<uint16_t, std::vector<uint8_t>>& staged) {
  const auto it = staged.find(target.sheet_id);
  if (!layer.Ready() || target.tile_index >= 64 || target.is_4bpp_preview ||
      staged.size() != 1 || it == staged.end() || it->second.size() != 4096 ||
      copy.current_graphics().size() < 65536 || copy.current_palette().size() < 128)
    return absl::FailedPreconditionError("Incomplete layer or tile preview");
  if (!copy.graphics_display_override().display_words.empty() ||
      !copy.graphics_preview().empty())
    return absl::FailedPreconditionError("Resolve host display overrides first");
  const bool minish = layer.target.kind == plan_art::Surface::Kind::kMinish;
  const auto hits = Count(copy, definitions, layer.tiles, target.sheet_id,
                          target.tile_index, minish);
  if (hits.unknown)
    return absl::FailedPreconditionError("Layer contains unresolved graphics");
  if (!hits.count)
    return absl::FailedPreconditionError("Pick a tile placed on this layer first");
  const auto& pixels = it->second;
  auto& graphics = *copy.mutable_current_graphics();
  using Kind = zelda3::OverworldMap::GraphicsCharacterSource::Kind;
  for (int slot = 0; slot < 8; ++slot) {
    const auto source = copy.GraphicsSourceForCharacter(slot * 64 + target.tile_index);
    if (source.sheet != target.sheet_id ||
        (source.kind != Kind::kSheet && source.kind != Kind::kAnimatedSheet))
      continue;
    if (source.sheet_override && !minish)
      return absl::FailedPreconditionError("Host has a detached sheet override");
    for (int y = 0; y < 8; ++y) {
      const int offset = (target.tile_index / 16 * 8 + y) * 128 +
                         target.tile_index % 16 * 8;
      for (int x = 0; x < 8; ++x) {
        const auto index = pixels[offset + x];
        if (index > 7)
          return absl::InvalidArgumentError("Expected 3bpp artwork");
        graphics[slot * 4096 + offset + x] =
            index + (source.high_palette_half ? 0x88 : 0);
      }
    }
  }
  const auto status = copy.BuildTiles16Gfx(definitions, static_cast<int>(definitions.size()));
  if (!status.ok())
    return status;
  usage_preview::PreviewImage image;
  image.width = image.height = 512;
  image.pixels.resize(512 * 512);
  const auto& blocks = copy.current_tile16_blockset();
  for (int i = 0; i < 1024; ++i) {
    const size_t id = layer.tiles[i];
    const size_t src = id / 8 * 2048 + id % 8 * 16;
    if (id >= definitions.size() || src + 1936 > blocks.size())
      return absl::DataLossError("Layer contains an unavailable Tile16");
    const size_t dst = i / 32 * 8192 + i % 32 * 16;
    for (int y = 0; y < 16; ++y)
      std::copy_n(blocks.begin() + src + y * 128, 16,
                  image.pixels.begin() + dst + y * 512);
  }
  for (size_t i = 0; i < std::min<size_t>(image.colors.size(), copy.current_palette().size()); ++i) {
    const auto rgb = copy.current_palette()[i].rgb();
    image.colors[i] = SDL_Color{static_cast<uint8_t>(rgb.x),
                                static_cast<uint8_t>(rgb.y),
                                static_cast<uint8_t>(rgb.z), 255};
  }
  return image;
}

struct Report {
  int checked = 0;
  int partial = 0;
  int total = 0;
  std::string rows;
  void Add(const std::string& name, Hits hits) {
    ++checked;
    if (hits.unknown)
      ++partial;
    if (hits.count == 0)
      return;
    total += hits.count;
    rows += absl::StrFormat("\n%s · %d uses · first at (%d, %d)",
                            name, hits.count, hits.first % 32, hits.first / 32);
  }
  std::string Describe(int sheet, int tile) const {
    return absl::StrFormat(
        "Sheet $%02X / tile $%02X · %d known quadrant uses\n"
        "%d loaded views checked, %d partial, %d skipped. Coordinates are Tile16 cells."
        "%s\nCounts exclude other overlays, unopened pages, dungeon rooms, "
        "sprites and events. "
        "This check cannot establish free space.",
        sheet, tile, total, checked, partial, skipped, rows);
  }
  int skipped = 0;
};

}  // namespace yaze::editor::surface_usage
