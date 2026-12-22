#ifndef YAZE_APP_EDITOR_GRAPHICS_CUSTOM_GFX_PREVIEW_CACHE_H_
#define YAZE_APP_EDITOR_GRAPHICS_CUSTOM_GFX_PREVIEW_CACHE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/gfx/core/bitmap.h"
#include "core/custom_gfx_manifest.h"
#include "imgui/imgui.h"

namespace yaze::editor {

// Decoded 128x32 (or sheet-sized) read-only preview of one page in a
// CustomGfxManifest asset, including its resolved BGR555 palette and GPU
// bitmap handle managed through gfx::Arena.
struct CustomGfxPagePreview {
  gfx::Bitmap bitmap;
  std::vector<uint8_t> pixels;
  int width = 128;
  int height = 32;
  int bpp = 4;
  std::array<uint16_t, 16> palette{};
  bool has_palette_file = false;
  bool loaded = false;
  bool failed = false;
  std::string error;
};

// Shared lazy thumbnail cache for custom planar graphics manifest pages.
// Keeps decode work bounded per frame so large manifests (60+ assets) scroll
// smoothly, and safely retires all Arena textures on invalidation/destruction.
class CustomGfxPreviewCache {
 public:
  CustomGfxPreviewCache() = default;
  ~CustomGfxPreviewCache();

  CustomGfxPreviewCache(const CustomGfxPreviewCache&) = delete;
  CustomGfxPreviewCache& operator=(const CustomGfxPreviewCache&) = delete;

  // Resets the per-frame decode budget. Call once at the start of a draw pass.
  void BeginFrame(int max_decodes_per_frame = 8);

  // Returns an existing cached preview or decodes it if per-frame budget
  // permits. Returns nullptr only when the decode was deferred to a later
  // frame due to the per-frame budget.
  const CustomGfxPagePreview* GetOrLoad(const core::CustomGfxManifest& manifest,
                                        const core::CustomGfxAsset& asset,
                                        size_t page_index);

  // Lookup without triggering disk IO or decoding.
  const CustomGfxPagePreview* Find(const std::string& asset_id,
                                   size_t page_index) const;

  // Colors for "primary" or a companion_pals key. Returns nullptr when the
  // palette file cannot be read. Kept until the asset or a page is invalidated.
  const std::array<uint16_t, 16>* GetOrLoadPalette(
      const core::CustomGfxManifest& manifest,
      const core::CustomGfxAsset& asset, const std::string& palette_key);

  void InvalidateAsset(const std::string& asset_id);
  void InvalidatePage(const std::string& asset_id, size_t page_index);
  void Clear();

  bool had_deferred_loads() const { return deferred_loads_; }
  size_t size() const { return entries_.size(); }

 private:
  using CacheKey = std::pair<std::string, size_t>;

  void LoadEntry(const core::CustomGfxManifest& manifest,
                 const core::CustomGfxAsset& asset, size_t page_index,
                 CustomGfxPagePreview* entry);

  // std::map guarantees reference/address stability for gfx::Bitmap entries
  // queued with gfx::Arena::QueueTextureCommand.
  std::map<CacheKey, CustomGfxPagePreview> entries_;
  std::map<std::pair<std::string, std::string>,
           std::optional<std::array<uint16_t, 16>>>
      palettes_;
  int decodes_remaining_ = 8;
  bool deferred_loads_ = false;
};

// Converts a 15-bit SNES BGR555 word into an ImGui ABGR8888 color.
ImU32 Bgr555ToImU32(uint16_t bgr555, uint8_t alpha = 255);

// Draws a subtle neutral checkerboard backdrop for transparent sprite sheets.
void DrawCheckerboardBackdrop(ImDrawList* draw, ImVec2 min, ImVec2 max,
                              float cell = 5.0f);

// Centered, aspect-preserving display rectangle inside a bounding frame.
struct AspectFittedRect {
  ImVec2 min{};
  ImVec2 max{};
  float scale = 1.0f;
};

// Computes an aspect-preserving rect centered inside `[frame_min, frame_max]`
// for an image of `(source_width x source_height)`. When `fixed_scale <= 0.0f`,
// computes the maximum uniform fit scale inside the frame; otherwise uses
// `fixed_scale` and centers along any axis smaller than the frame.
AspectFittedRect ComputeAspectFittedRect(ImVec2 frame_min, ImVec2 frame_max,
                                         int source_width, int source_height,
                                         float fixed_scale = 0.0f);

// Renders a decoded custom page preview onto `draw` within `[min, max]`,
// preserving exact source aspect ratio centered inside the frame with nearest-
// neighbor sampling, using the GPU texture when uploaded and falling back to
// CPU indexed sampling on first frame or headless runs.
void DrawCustomPageThumbnail(ImDrawList* draw,
                             const CustomGfxPagePreview* preview, ImVec2 min,
                             ImVec2 max, bool loading_hint = true);

// Draws a compact horizontal palette swatch strip for indices 1..(1<<bpp)-1,
// muting entries forbidden by `allowed_index_mask`.
void DrawPaletteSwatchStrip(ImDrawList* draw,
                            const std::array<uint16_t, 16>& palette, int bpp,
                            uint16_t allowed_index_mask, ImVec2 min,
                            ImVec2 max);

// Formats a manifest category slug (e.g. "dungeon_kits", "npcs") into a clean
// display label ("Dungeon Kits", "NPCs").
std::string FormatCustomCategoryDisplayName(std::string_view raw_category);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_CUSTOM_GFX_PREVIEW_CACHE_H_
