#include "app/editor/overworld/overworld_png_export.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/gfx/types/snes_tile.h"
#include "util/image_clipboard.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::editor {

namespace {

constexpr int kScreenPx = kOverworldMapSizePx;    // 512
constexpr int kWorldCols = kOverworldGridCols;    // 8
constexpr int kWorldRows = kOverworldGridRows;    // 8
constexpr int kWorldPx = kOverworldWorldBlockPx;  // 4096
constexpr int kBlocksetTileBytes = 16 * 16;

void PaletteRgb(const gfx::SnesPalette& palette, uint8_t idx, uint8_t& r,
                uint8_t& g, uint8_t& b) {
  r = g = b = 0;
  if (idx < palette.size()) {
    const auto rgb = palette[idx].rgb();
    r = static_cast<uint8_t>(std::clamp(rgb.x, 0.0f, 255.0f));
    g = static_cast<uint8_t>(std::clamp(rgb.y, 0.0f, 255.0f));
    b = static_cast<uint8_t>(std::clamp(rgb.z, 0.0f, 255.0f));
  }
}

void RefreshIfSourceSheetsChanged(zelda3::Overworld& overworld, int map_id) {
  const auto* map = overworld.overworld_map(map_id);
  if (map && map->is_built() && map->SourceSheetsChanged()) {
    overworld.InvalidateMapCache(map_id);
  }
}

void CopyTile16IndexedToRgba(const std::vector<uint8_t>& blockset,
                             int max_tiles, const gfx::SnesPalette& palette,
                             int tile_id, uint8_t* dst_rgba, int dst_width,
                             int dst_x, int dst_y) {
  if (tile_id < 0 || tile_id >= max_tiles) {
    uint8_t r = 0, g = 0, b = 0;
    PaletteRgb(palette, 0, r, g, b);
    for (int py = 0; py < 16; ++py) {
      uint8_t* row =
          dst_rgba + (static_cast<size_t>(dst_y + py) * dst_width + dst_x) * 4;
      for (int px = 0; px < 16; ++px) {
        row[px * 4 + 0] = r;
        row[px * 4 + 1] = g;
        row[px * 4 + 2] = b;
        row[px * 4 + 3] = 255;
      }
    }
    return;
  }

  constexpr int kAtlasWidth = 128;
  const int tile_x = (tile_id % 8) * 16;
  const int tile_y = (tile_id / 8) * 16;
  for (int py = 0; py < 16; ++py) {
    const size_t src_row =
        static_cast<size_t>(tile_y + py) * kAtlasWidth + tile_x;
    uint8_t* row =
        dst_rgba + (static_cast<size_t>(dst_y + py) * dst_width + dst_x) * 4;
    for (int px = 0; px < 16; ++px) {
      uint8_t r = 0, g = 0, b = 0;
      PaletteRgb(palette, blockset[src_row + px], r, g, b);
      row[px * 4 + 0] = r;
      row[px * 4 + 1] = g;
      row[px * 4 + 2] = b;
      row[px * 4 + 3] = 255;
    }
  }
}

void PruneOverrideIfDefault(std::map<int, ScreenSubscreenOverride>& per_screen,
                            int map_id, bool show_background,
                            bool show_foreground) {
  auto it = per_screen.find(map_id);
  if (it == per_screen.end()) {
    return;
  }
  if (it->second.show_background.has_value() &&
      *it->second.show_background == show_background) {
    it->second.show_background.reset();
  }
  if (it->second.show_foreground.has_value() &&
      *it->second.show_foreground == show_foreground) {
    it->second.show_foreground.reset();
  }
  if (it->second.empty()) {
    per_screen.erase(it);
  }
}

}  // namespace

bool OverworldSubscreenVisibility::BackgroundEnabledFor(int map_id) const {
  if (auto it = per_screen.find(map_id);
      it != per_screen.end() && it->second.show_background.has_value()) {
    return *it->second.show_background;
  }
  return show_background;
}

bool OverworldSubscreenVisibility::ForegroundEnabledFor(int map_id) const {
  if (auto it = per_screen.find(map_id);
      it != per_screen.end() && it->second.show_foreground.has_value()) {
    return *it->second.show_foreground;
  }
  return show_foreground;
}

bool OverworldSubscreenVisibility::HasOverride(int map_id) const {
  auto it = per_screen.find(map_id);
  return it != per_screen.end() && !it->second.empty();
}

void OverworldSubscreenVisibility::SetBackgroundFor(int map_id, bool enabled) {
  per_screen[map_id].show_background = enabled;
  PruneOverrideIfDefault(per_screen, map_id, show_background, show_foreground);
}

void OverworldSubscreenVisibility::SetForegroundFor(int map_id, bool enabled) {
  per_screen[map_id].show_foreground = enabled;
  PruneOverrideIfDefault(per_screen, map_id, show_background, show_foreground);
}

void OverworldSubscreenVisibility::ClearOverride(int map_id) {
  per_screen.erase(map_id);
}

void OverworldSubscreenVisibility::ClearBackgroundOverrides() {
  for (auto it = per_screen.begin(); it != per_screen.end();) {
    it->second.show_background.reset();
    if (it->second.empty()) {
      it = per_screen.erase(it);
    } else {
      ++it;
    }
  }
}

void OverworldSubscreenVisibility::ClearForegroundOverrides() {
  for (auto it = per_screen.begin(); it != per_screen.end();) {
    it->second.show_foreground.reset();
    if (it->second.empty()) {
      it = per_screen.erase(it);
    } else {
      ++it;
    }
  }
}

void OverworldSubscreenVisibility::ClearOverrides() {
  per_screen.clear();
}

const char* OverworldPngExportTargetLabel(OverworldPngExportTarget target) {
  switch (target) {
    case OverworldPngExportTarget::kKalyxo:
      return "Kalyxo ($00-$3F)";
    case OverworldPngExportTarget::kEonAbyss:
      return "Eon Abyss ($40-$7F)";
    case OverworldPngExportTarget::kSpecialOverworld:
      return "Special Overworld ($80-$BF)";
    case OverworldPngExportTarget::kStitchedKalyxoSpecial:
      return "Stitched Kalyxo + Special";
    case OverworldPngExportTarget::kMinishWorld:
      return "Minish World Maps";
    case OverworldPngExportTarget::kCurrentMinishPage:
      return "Current Minish Page";
  }
  return "Kalyxo ($00-$3F)";
}

std::string OverworldPngDefaultFilename(OverworldPngExportTarget target,
                                        int selected_minish_index) {
  switch (target) {
    case OverworldPngExportTarget::kKalyxo:
      return "kalyxo.png";
    case OverworldPngExportTarget::kEonAbyss:
      return "eon_abyss.png";
    case OverworldPngExportTarget::kSpecialOverworld:
      return "special_overworld.png";
    case OverworldPngExportTarget::kStitchedKalyxoSpecial:
      return "kalyxo_special_stitched.png";
    case OverworldPngExportTarget::kMinishWorld:
      return "minish_world.png";
    case OverworldPngExportTarget::kCurrentMinishPage:
      return absl::StrFormat(
          "minish_0x%02X.png",
          zelda3::kMinishFirstArea + std::clamp(selected_minish_index, 0,
                                                zelda3::kMinishAreaCount - 1));
  }
  return "overworld.png";
}

OverworldPngLayoutPlan BuildOverworldPngLayoutPlan(
    OverworldPngExportTarget target, int materialized_map_count,
    const std::vector<int>& minish_slots, int selected_minish_index) {
  OverworldPngLayoutPlan plan;
  auto push_world_block = [&](int world_start, int rows, int offset_x,
                              int offset_y) {
    for (int row = 0; row < rows; ++row) {
      for (int col = 0; col < kWorldCols; ++col) {
        const int map_id = world_start + row * kWorldCols + col;
        if (map_id < materialized_map_count) {
          plan.placements.push_back(
              {map_id, offset_x + col * kScreenPx, offset_y + row * kScreenPx});
        }
      }
    }
  };

  switch (target) {
    case OverworldPngExportTarget::kKalyxo:
      plan.width = kWorldPx;
      plan.height = kWorldPx;
      push_world_block(0x00, kWorldRows, 0, 0);
      break;
    case OverworldPngExportTarget::kEonAbyss:
      plan.width = kWorldPx;
      plan.height = kWorldPx;
      push_world_block(0x40, kWorldRows, 0, 0);
      break;
    case OverworldPngExportTarget::kSpecialOverworld: {
      const bool has_tail = materialized_map_count > 0xA0;
      const int rows = has_tail ? kWorldRows : 4;
      plan.width = kWorldPx;
      plan.height = rows * kScreenPx;
      push_world_block(0x80, rows, 0, 0);
      break;
    }
    case OverworldPngExportTarget::kStitchedKalyxoSpecial: {
      // Edge-to-edge 16x8 grid (0 px gutter) so cross-world seams line up:
      // $1F/$98, $27/$A0, $2F/$A8, $37/$B0, $3F/$B8.
      plan.width = kWorldPx * 2;
      plan.height = kWorldPx;
      push_world_block(0x00, kWorldRows, 0, 0);
      const bool has_tail = materialized_map_count > 0xA0;
      push_world_block(0x80, has_tail ? kWorldRows : 4, kWorldPx, 0);
      break;
    }
    case OverworldPngExportTarget::kMinishWorld: {
      if (minish_slots.empty()) {
        return plan;
      }
      const int count = static_cast<int>(minish_slots.size());
      int cols = 1;
      while (cols * cols < count) {
        ++cols;
      }
      const int rows = (count + cols - 1) / cols;
      plan.width = cols * kScreenPx;
      plan.height = rows * kScreenPx;
      for (int i = 0; i < count; ++i) {
        plan.placements.push_back({zelda3::kMinishFirstArea + minish_slots[i],
                                   (i % cols) * kScreenPx,
                                   (i / cols) * kScreenPx});
      }
      break;
    }
    case OverworldPngExportTarget::kCurrentMinishPage: {
      if (selected_minish_index < 0 ||
          selected_minish_index >= zelda3::kMinishAreaCount) {
        return plan;
      }
      plan.width = kScreenPx;
      plan.height = kScreenPx;
      plan.placements.push_back(
          {zelda3::kMinishFirstArea + selected_minish_index, 0, 0});
      break;
    }
  }
  return plan;
}

std::vector<OverworldScreenOverlayInfo> CollectTargetSubscreenOverlays(
    const zelda3::Overworld& overworld, OverworldPngExportTarget target) {
  std::vector<OverworldScreenOverlayInfo> result;
  if (target == OverworldPngExportTarget::kMinishWorld ||
      target == OverworldPngExportTarget::kCurrentMinishPage) {
    return result;
  }
  const int map_count = overworld.materialized_map_count();
  const auto plan = BuildOverworldPngLayoutPlan(target, map_count);
  const auto* header = overworld.oosv_header_ptr();
  for (const auto& placement : plan.placements) {
    const auto* map = overworld.overworld_map(placement.map_id);
    if (!map) {
      continue;
    }
    const auto binding = overworld.SubscreenBinding(placement.map_id);
    if (!zelda3::HasSubscreenSource(header, binding.overlay_id,
                                    placement.map_id, map_count)) {
      continue;
    }
    OverworldScreenOverlayInfo info;
    info.map_id = placement.map_id;
    info.overlay_id = binding.overlay_id;
    info.overlay_screen =
        zelda3::SubscreenOverlayScreen(binding.overlay_id, header);
    info.background = binding.background;
    info.additive = binding.additive;
    info.placement = map->subscreen_layer_placement();
    result.push_back(info);
  }
  std::sort(result.begin(), result.end(),
            [](const auto& a, const auto& b) { return a.map_id < b.map_id; });
  return result;
}

void CompositeScreenBuffersRgba(const std::vector<uint8_t>& terrain_pixels,
                                const gfx::SnesPalette& palette,
                                const std::vector<uint8_t>& overlay_pixels,
                                const gfx::SnesPalette& overlay_palette,
                                bool overlay_is_background,
                                const std::vector<uint8_t>& additive_light_rgba,
                                uint8_t* dst_rgba, int dst_width,
                                int dst_height, int dst_x, int dst_y) {
  if (!dst_rgba || dst_x < 0 || dst_y < 0 || dst_x + kScreenPx > dst_width ||
      dst_y + kScreenPx > dst_height ||
      terrain_pixels.size() < static_cast<size_t>(kScreenPx) * kScreenPx) {
    return;
  }
  for (int y = 0; y < kScreenPx; ++y) {
    uint8_t* row =
        dst_rgba + (static_cast<size_t>(dst_y + y) * dst_width + dst_x) * 4;
    for (int x = 0; x < kScreenPx; ++x) {
      const size_t idx_pos = static_cast<size_t>(y) * kScreenPx + x;
      uint8_t r = 0, g = 0, b = 0;
      PaletteRgb(palette, terrain_pixels[idx_pos], r, g, b);
      const size_t lit = idx_pos * 4;
      if (lit + 3 < additive_light_rgba.size() &&
          additive_light_rgba[lit + 3] != 0) {
        r = additive_light_rgba[lit + 0];
        g = additive_light_rgba[lit + 1];
        b = additive_light_rgba[lit + 2];
      } else if (idx_pos < overlay_pixels.size()) {
        const uint8_t oidx = overlay_pixels[idx_pos];
        if (oidx != 0) {
          uint8_t orr = 0, og = 0, ob = 0;
          PaletteRgb(overlay_palette, oidx, orr, og, ob);
          if (overlay_is_background) {
            r = orr;
            g = og;
            b = ob;
          } else {
            r = static_cast<uint8_t>((int(r) + int(orr)) / 2);
            g = static_cast<uint8_t>((int(g) + int(og)) / 2);
            b = static_cast<uint8_t>((int(b) + int(ob)) / 2);
          }
        }
      }
      row[x * 4 + 0] = r;
      row[x * 4 + 1] = g;
      row[x * 4 + 2] = b;
      row[x * 4 + 3] = 255;
    }
  }
}

absl::Status CompositeOverworldScreenRgba(
    zelda3::Overworld& overworld, int screen_id, bool include_bg_subscreen,
    bool include_fg_subscreen, uint8_t* dst_rgba, int dst_width, int dst_height,
    int dst_x, int dst_y) {
  if (!dst_rgba) {
    return absl::InvalidArgumentError("Destination RGBA buffer is null");
  }
  if (screen_id < 0 || screen_id >= overworld.materialized_map_count()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid overworld screen 0x%02X", screen_id));
  }
  if (dst_x < 0 || dst_y < 0 || dst_x + kScreenPx > dst_width ||
      dst_y + kScreenPx > dst_height) {
    return absl::InvalidArgumentError("Screen placement exceeds output image");
  }

  std::vector<uint8_t> overlay_pixels;
  std::vector<uint8_t> additive_light_rgba;
  gfx::SnesPalette overlay_palette;
  bool overlay_is_background = false;

  if (include_bg_subscreen || include_fg_subscreen) {
    RefreshIfSourceSheetsChanged(overworld, screen_id);
    const auto binding = overworld.SubscreenBinding(screen_id);
    if (binding.graphics_source >= 0) {
      RefreshIfSourceSheetsChanged(overworld, binding.graphics_source);
    }
    const bool want_layer =
        binding.background ? include_bg_subscreen : include_fg_subscreen;
    if (want_layer) {
      ASSIGN_OR_RETURN(auto layer,
                       overworld.BuildSubscreenOverlayLayer(screen_id));
      if (layer.overlay_screen >= 0) {
        overlay_is_background = layer.background;
        const bool draw_layer =
            overlay_is_background ? include_bg_subscreen : include_fg_subscreen;
        if (draw_layer) {
          const int overlay_source =
              layer.graphics_source >= 0 ? layer.graphics_source : screen_id;
          const auto* host_map = overworld.overworld_map(screen_id);
          const auto* source_map = overworld.overworld_map(overlay_source);
          if (!host_map || !source_map) {
            return absl::InternalError(absl::StrFormat(
                "Subscreen source map missing for screen 0x%02X", screen_id));
          }
          if (layer.additive) {
            additive_light_rgba = layer.AdditivePixels(*host_map, *source_map);
          } else {
            overlay_pixels = std::move(layer.pixels);
            overlay_palette = source_map->current_palette();
          }
        }
      }
    }
  }

  RefreshIfSourceSheetsChanged(overworld, screen_id);
  RETURN_IF_ERROR(overworld.EnsureMapBuilt(screen_id));
  const auto* map = overworld.overworld_map(screen_id);
  if (!map) {
    return absl::InternalError(
        absl::StrFormat("Overworld map 0x%02X missing after build", screen_id));
  }
  const auto& pixels = map->bitmap_data();
  if (pixels.size() < static_cast<size_t>(kScreenPx) * kScreenPx) {
    return absl::InternalError(absl::StrFormat(
        "Overworld map 0x%02X has no bitmap after build", screen_id));
  }
  CompositeScreenBuffersRgba(pixels, map->current_palette(), overlay_pixels,
                             overlay_palette, overlay_is_background,
                             additive_light_rgba, dst_rgba, dst_width,
                             dst_height, dst_x, dst_y);
  return absl::OkStatus();
}

absl::Status CompositeMinishPageRgba(const std::vector<uint8_t>& blockset,
                                     const gfx::SnesPalette& palette,
                                     int tile_count,
                                     const MinishTerrain::Page& page,
                                     uint8_t* dst_rgba, int dst_width,
                                     int dst_height, int dst_x, int dst_y) {
  if (!dst_rgba) {
    return absl::InvalidArgumentError("Destination RGBA buffer is null");
  }
  if (dst_x < 0 || dst_y < 0 || dst_x + kScreenPx > dst_width ||
      dst_y + kScreenPx > dst_height) {
    return absl::InvalidArgumentError("Minish page exceeds output image");
  }
  if (tile_count <= 0) {
    return absl::FailedPreconditionError("Tile16 definitions are unavailable");
  }
  const int blockset_tiles =
      static_cast<int>(blockset.size() / kBlocksetTileBytes);
  const int max_tiles = std::min(tile_count, blockset_tiles);
  if (max_tiles <= 0) {
    return absl::DataLossError("Minish Tile16 blockset is empty");
  }
  for (int ty = 0; ty < MinishTerrain::kSide; ++ty) {
    for (int tx = 0; tx < MinishTerrain::kSide; ++tx) {
      const uint16_t tile_id =
          page.tiles[static_cast<size_t>(ty) * MinishTerrain::kSide + tx];
      CopyTile16IndexedToRgba(blockset, max_tiles, palette, tile_id, dst_rgba,
                              dst_width, dst_x + tx * 16, dst_y + ty * 16);
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<OverworldPngImage> RenderOverworldPngTarget(
    zelda3::Overworld& overworld, const OverworldPngExportOptions& options) {
  if (!overworld.is_loaded()) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }
  if (options.target == OverworldPngExportTarget::kMinishWorld ||
      options.target == OverworldPngExportTarget::kCurrentMinishPage) {
    return absl::InvalidArgumentError(
        "Use the Minish World exporter for Minish targets");
  }

  const auto plan = BuildOverworldPngLayoutPlan(
      options.target, overworld.materialized_map_count());
  if (plan.width <= 0 || plan.height <= 0) {
    return absl::FailedPreconditionError("No maps available to export");
  }

  OverworldPngImage image;
  image.width = plan.width;
  image.height = plan.height;
  image.rgba.assign(static_cast<size_t>(plan.width) * plan.height * 4, 0);

  for (const auto& placement : plan.placements) {
    const bool bg_on = options.subscreen.BackgroundEnabledFor(placement.map_id);
    const bool fg_on = options.subscreen.ForegroundEnabledFor(placement.map_id);
    RETURN_IF_ERROR(CompositeOverworldScreenRgba(
        overworld, placement.map_id, bg_on, fg_on, image.rgba.data(),
        image.width, image.height, placement.dst_x, placement.dst_y));
    image.rendered_screens.push_back(placement.map_id);
  }

  return image;
}

absl::StatusOr<std::vector<uint8_t>> EncodeOverworldPng(
    const OverworldPngImage& image) {
  return util::EncodeRgbaPng(image.width, image.height, image.rgba);
}

absl::Status SaveOverworldPngToFile(const OverworldPngImage& image,
                                    const std::string& path) {
  if (path.empty()) {
    return absl::InvalidArgumentError("Export path is empty");
  }
  std::filesystem::path out_path(path);
  if (out_path.extension().empty()) {
    out_path.replace_extension(".png");
  }
  ASSIGN_OR_RETURN(const auto png, EncodeOverworldPng(image));
  return util::WriteBinaryFile(out_path.string(), png);
}

absl::Status CopyOverworldPngToClipboard(const OverworldPngImage& image,
                                         const std::string& pasteboard) {
  if (!util::ImageClipboardSupported()) {
    return absl::UnimplementedError("Image clipboard is not available here");
  }
  ASSIGN_OR_RETURN(const auto png, EncodeOverworldPng(image));
  return util::SetClipboardPng(png, pasteboard);
}

}  // namespace yaze::editor
