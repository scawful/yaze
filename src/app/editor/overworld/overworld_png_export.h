#ifndef YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_PNG_EXPORT_H_
#define YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_PNG_EXPORT_H_

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/overworld/minish_terrain.h"
#include "app/gfx/types/snes_palette.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::editor {

/// Export targets supported by the Overworld Editor PNG exporter.
enum class OverworldPngExportTarget {
  kKalyxo = 0,                 // $00-$3F (8x8 screens -> 4096x4096)
  kEonAbyss = 1,               // $40-$7F (8x8 screens -> 4096x4096)
  kSpecialOverworld = 2,       // $80-$BF (4096x4096) or $80-$9F (4096x2048)
  kStitchedKalyxoSpecial = 3,  // $00-$3F + $80-$BF edge-to-edge (8192x4096)
  kMinishWorld = 4,            // All populated Minish pages packed in a grid
  kCurrentMinishPage = 5,      // Selected Minish page (512x512)
};

/// Per-screen override for background/foreground subscreen overlay display.
/// Unset optionals inherit from the master toggle.
struct ScreenSubscreenOverride {
  std::optional<bool> show_background;
  std::optional<bool> show_foreground;

  bool empty() const {
    return !show_background.has_value() && !show_foreground.has_value();
  }
  bool operator==(const ScreenSubscreenOverride&) const = default;
};

/// Effective background/foreground subscreen overlay visibility state across
/// master toggles and per-screen overrides.
struct OverworldSubscreenVisibility {
  bool show_background = true;
  bool show_foreground = true;
  std::map<int, ScreenSubscreenOverride> per_screen;

  bool BackgroundEnabledFor(int map_id) const;
  bool ForegroundEnabledFor(int map_id) const;
  bool HasOverride(int map_id) const;
  void SetBackgroundFor(int map_id, bool enabled);
  void SetForegroundFor(int map_id, bool enabled);
  void ClearOverride(int map_id);
  void ClearBackgroundOverrides();
  void ClearForegroundOverrides();
  void ClearOverrides();
};

/// Metadata describing a screen in an export target that has an active
/// subscreen overlay binding.
struct OverworldScreenOverlayInfo {
  int map_id = -1;
  uint16_t overlay_id = 0x00FF;
  int overlay_screen = -1;
  bool background = false;
  bool additive = false;
  zelda3::SubscreenLayerPlacement placement =
      zelda3::SubscreenLayerPlacement::kAuto;
};

/// One 512x512 screen or Minish page placement in an exported canvas.
struct OverworldPngPlacement {
  int map_id = -1;
  int dst_x = 0;
  int dst_y = 0;
};

/// Full output pixel geometry and placements for a target.
struct OverworldPngLayoutPlan {
  int width = 0;
  int height = 0;
  std::vector<OverworldPngPlacement> placements;
};

/// Rendered RGBA8888 overworld image ready for PNG encoding.
struct OverworldPngImage {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> rgba;
  std::vector<int> rendered_screens;
  std::vector<std::string> warnings;
};

/// Options controlling what and how an overworld PNG export renders.
struct OverworldPngExportOptions {
  OverworldPngExportTarget target = OverworldPngExportTarget::kKalyxo;
  OverworldSubscreenVisibility subscreen;
  int selected_minish_index = 0;
  bool include_native_minish_pages = true;
};

const char* OverworldPngExportTargetLabel(OverworldPngExportTarget target);
std::string OverworldPngDefaultFilename(OverworldPngExportTarget target,
                                        int selected_minish_index = 0);

/// Pure layout planner shared by export rendering, overlay listing, and tests.
/// Stitched Kalyxo + Special places $00-$3F at (0, 0) and $80-$BF at (4096, 0)
/// with 0 px gutter so seam pairs ($1F/$98, $27/$A0, $2F/$A8, $37/$B0, $3F/$B8)
/// meet edge to edge.
OverworldPngLayoutPlan BuildOverworldPngLayoutPlan(
    OverworldPngExportTarget target, int materialized_map_count,
    const std::vector<int>& minish_slots = {}, int selected_minish_index = 0);

/// Lists every screen in `target` that currently resolves to an active
/// background or foreground subscreen overlay, sorted by map ID.
std::vector<OverworldScreenOverlayInfo> CollectTargetSubscreenOverlays(
    const zelda3::Overworld& overworld, OverworldPngExportTarget target);

/// Composites one 512x512 overworld screen (base terrain + optional background
/// and/or foreground subscreen overlay) into `dst_rgba` at `(dst_x, dst_y)`.
/// Matches RenderService::RenderOverworldArea and OverworldCanvasRenderer:
///   - Background overlays replace backdrop pixels only (opaque).
///   - Additive foreground overlays add light RGB clamped to 255.
///   - Standard foreground overlays blend at 50% strength.
absl::Status CompositeOverworldScreenRgba(zelda3::Overworld& overworld,
                                          int screen_id,
                                          bool include_bg_subscreen,
                                          bool include_fg_subscreen,
                                          uint8_t* dst_rgba, int dst_width,
                                          int dst_height, int dst_x, int dst_y);

/// Renders one 512x512 screen's pixels directly from a prebuilt 8bpp indexed
/// terrain buffer, palette, and optional overlay pixels/additive RGBA buffer.
/// Exposed for focused unit tests without requiring a full ROM fixture.
void CompositeScreenBuffersRgba(const std::vector<uint8_t>& terrain_pixels,
                                const gfx::SnesPalette& palette,
                                const std::vector<uint8_t>& overlay_pixels,
                                const gfx::SnesPalette& overlay_palette,
                                bool overlay_is_background,
                                const std::vector<uint8_t>& additive_light_rgba,
                                uint8_t* dst_rgba, int dst_width,
                                int dst_height, int dst_x, int dst_y);

/// Renders one 32x32-tile (512x512 px) Minish page from a built Tile16 8bpp
/// blockset (128px wide) and palette into `dst_rgba` at `(dst_x, dst_y)`.
absl::Status CompositeMinishPageRgba(const std::vector<uint8_t>& blockset,
                                     const gfx::SnesPalette& palette,
                                     int tile_count,
                                     const MinishTerrain::Page& page,
                                     uint8_t* dst_rgba, int dst_width,
                                     int dst_height, int dst_x, int dst_y);

/// Renders a standard single-world or stitched Kalyxo+Special target from the
/// live `Overworld` model (preserving unsaved tile, palette, and subscreen
/// placement edits).
absl::StatusOr<OverworldPngImage> RenderOverworldPngTarget(
    zelda3::Overworld& overworld, const OverworldPngExportOptions& options);

/// Encodes an image to PNG bytes (8-bit RGBA).
absl::StatusOr<std::vector<uint8_t>> EncodeOverworldPng(
    const OverworldPngImage& image);

/// Encodes and writes an image as PNG to `path` (appending `.png` if `path`
/// has no extension).
absl::Status SaveOverworldPngToFile(const OverworldPngImage& image,
                                    const std::string& path);

/// Encodes and writes an image as PNG to the system clipboard (or named
/// private pasteboard in tests).
absl::Status CopyOverworldPngToClipboard(const OverworldPngImage& image,
                                         const std::string& pasteboard = "");

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_PNG_EXPORT_H_
