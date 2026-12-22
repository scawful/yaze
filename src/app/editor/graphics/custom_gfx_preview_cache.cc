#include "app/editor/graphics/custom_gfx_preview_cache.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/draw_sampling.h"
#include "app/gui/core/theme_manager.h"
#include "zelda3/graphics/project_graphics_asset_catalog.h"

namespace yaze::editor {
namespace {

std::array<uint16_t, 16> BuildFallbackPalette(int bpp) {
  std::array<uint16_t, 16> pal{};
  const int count = std::clamp(1 << std::clamp(bpp, 2, 4), 4, 16);
  pal[0] = 0x0000;
  for (int i = 1; i < count; ++i) {
    const int level = (i * 31) / std::max(1, count - 1);
    pal[static_cast<size_t>(i)] = static_cast<uint16_t>(
        (level & 31) | ((level & 31) << 5) | ((level & 31) << 10));
  }
  return pal;
}

std::vector<SDL_Color> BuildSdlPalette(const std::array<uint16_t, 16>& words) {
  std::vector<SDL_Color> colors(16);
  for (int i = 0; i < 16; ++i) {
    const uint16_t c = words[static_cast<size_t>(i)];
    colors[static_cast<size_t>(i)] = {
        static_cast<Uint8>((c & 31) * 255 / 31),
        static_cast<Uint8>(((c >> 5) & 31) * 255 / 31),
        static_cast<Uint8>(((c >> 10) & 31) * 255 / 31),
        static_cast<Uint8>(i == 0 ? 0 : 255),
    };
  }
  return colors;
}

}  // namespace

CustomGfxPreviewCache::~CustomGfxPreviewCache() {
  Clear();
}

void CustomGfxPreviewCache::BeginFrame(int max_decodes_per_frame) {
  decodes_remaining_ = std::max(1, max_decodes_per_frame);
  deferred_loads_ = false;
}

const CustomGfxPagePreview* CustomGfxPreviewCache::GetOrLoad(
    const core::CustomGfxManifest& manifest, const core::CustomGfxAsset& asset,
    size_t page_index) {
  const CacheKey key{asset.id, page_index};
  if (auto it = entries_.find(key); it != entries_.end()) {
    return &it->second;
  }
  if (decodes_remaining_ <= 0) {
    deferred_loads_ = true;
    return nullptr;
  }
  --decodes_remaining_;
  auto& entry = entries_[key];
  LoadEntry(manifest, asset, page_index, &entry);
  return &entry;
}

const CustomGfxPagePreview* CustomGfxPreviewCache::Find(
    const std::string& asset_id, size_t page_index) const {
  auto it = entries_.find(CacheKey{asset_id, page_index});
  return it == entries_.end() ? nullptr : &it->second;
}

const std::array<uint16_t, 16>* CustomGfxPreviewCache::GetOrLoadPalette(
    const core::CustomGfxManifest& manifest, const core::CustomGfxAsset& asset,
    const std::string& palette_key) {
  auto [it, inserted] = palettes_.try_emplace({asset.id, palette_key});
  if (inserted) {
    core::CustomGfxPage page;
    page.palette_key = palette_key;
    const auto path = core::ResolveCustomGfxPalettePath(manifest, asset, page);
    if (path.ok()) {
      if (const auto words = core::LoadBgr555PaletteFile(*path); words.ok()) {
        it->second = *words;
      }
    }
  }
  return it->second.has_value() ? &*it->second : nullptr;
}

void CustomGfxPreviewCache::InvalidateAsset(const std::string& asset_id) {
  std::erase_if(palettes_, [&](const auto& entry) {
    return entry.first.first == asset_id;
  });
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (it->first.first == asset_id) {
      gfx::Arena::Get().RetireBitmap(it->second.bitmap);
      it = entries_.erase(it);
    } else {
      ++it;
    }
  }
}

void CustomGfxPreviewCache::InvalidatePage(const std::string& asset_id,
                                           size_t page_index) {
  std::erase_if(palettes_, [&](const auto& entry) {
    return entry.first.first == asset_id;
  });
  auto it = entries_.find(CacheKey{asset_id, page_index});
  if (it != entries_.end()) {
    gfx::Arena::Get().RetireBitmap(it->second.bitmap);
    entries_.erase(it);
  }
}

void CustomGfxPreviewCache::Clear() {
  for (auto& [key, entry] : entries_) {
    gfx::Arena::Get().RetireBitmap(entry.bitmap);
  }
  entries_.clear();
  palettes_.clear();
  deferred_loads_ = false;
}

void CustomGfxPreviewCache::LoadEntry(const core::CustomGfxManifest& manifest,
                                      const core::CustomGfxAsset& asset,
                                      size_t page_index,
                                      CustomGfxPagePreview* entry) {
  entry->bpp = std::clamp(asset.bpp, 2, 4);
  entry->palette = BuildFallbackPalette(entry->bpp);
  if (page_index >= asset.pages.size()) {
    entry->failed = true;
    entry->error = "Page index out of range";
    return;
  }
  const auto& page = asset.pages[page_index];

  auto bin_path = core::ResolveCustomGfxAssetPath(
      std::filesystem::path(manifest.code_root), asset.yaze_4bpp_bin);
  if (!bin_path.ok()) {
    entry->failed = true;
    entry->error = std::string(bin_path.status().message());
    return;
  }

  const size_t page_bytes = static_cast<size_t>(64 * 8 * entry->bpp);
  std::ifstream input(*bin_path, std::ios::binary);
  if (!input) {
    entry->failed = true;
    entry->error = "Cannot open BIN: " + bin_path->filename().string();
    return;
  }
  input.seekg(static_cast<std::streamoff>(page.offset), std::ios::beg);
  std::vector<uint8_t> chunk(page_bytes, 0);
  input.read(reinterpret_cast<char*>(chunk.data()),
             static_cast<std::streamsize>(chunk.size()));
  const auto read_count = static_cast<size_t>(input.gcount());
  if (read_count < page_bytes) {
    entry->failed = true;
    entry->error = absl::StrFormat("Truncated page %s (%zu/%zu B)", page.hex,
                                   read_count, page_bytes);
    return;
  }

  const int tiles_per_row =
      asset.sheet_width >= 8 ? std::clamp(asset.sheet_width / 8, 1, 64) : 16;
  auto decoded =
      zelda3::DecodePlanarSnesGraphics(chunk, entry->bpp, tiles_per_row);
  if (!decoded.ok()) {
    entry->failed = true;
    entry->error = std::string(decoded.status().message());
    return;
  }

  auto pal_path = core::ResolveCustomGfxPalettePath(manifest, asset, page);
  if (pal_path.ok()) {
    auto words = core::LoadBgr555PaletteFile(*pal_path);
    if (words.ok()) {
      entry->palette = *words;
      entry->has_palette_file = true;
    }
  }

  entry->width = decoded->width;
  entry->height = decoded->height;
  entry->pixels = std::move(decoded->pixels);

  entry->bitmap.Create(entry->width, entry->height, 8, entry->pixels);
  entry->bitmap.metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;
  entry->bitmap.SetPalette(BuildSdlPalette(entry->palette));
  if (entry->bitmap.is_active() && entry->bitmap.surface() != nullptr) {
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, &entry->bitmap);
  }
  entry->loaded = true;
}

ImU32 Bgr555ToImU32(uint16_t bgr555, uint8_t alpha) {
  const int r = (bgr555 & 31) * 255 / 31;
  const int g = ((bgr555 >> 5) & 31) * 255 / 31;
  const int b = ((bgr555 >> 10) & 31) * 255 / 31;
  return (static_cast<ImU32>(alpha) << IM_COL32_A_SHIFT) |
         (static_cast<ImU32>(b) << IM_COL32_B_SHIFT) |
         (static_cast<ImU32>(g) << IM_COL32_G_SHIFT) |
         (static_cast<ImU32>(r) << IM_COL32_R_SHIFT);
}

void DrawCheckerboardBackdrop(ImDrawList* draw, ImVec2 min, ImVec2 max,
                              float cell) {
  if (!draw || max.x <= min.x || max.y <= min.y) {
    return;
  }
  const float step = std::max(3.0f, cell);
  const auto& tm = gui::ThemeManager::Get();
  const auto& theme = tm.GetCurrentTheme();
  const bool is_light = tm.IsLightAppearance();
  const gui::Color base = theme.child_bg.WithAlpha(1.0f);
  const gui::Color alt =
      gui::AdjustPerceptualLightness(base, is_light ? -0.06f : 0.06f);
  const ImU32 dark =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(base));
  const ImU32 light =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(alt));
  draw->AddRectFilled(min, max, dark);
  draw->PushClipRect(min, max, true);
  int row = 0;
  for (float y = min.y; y < max.y; y += step, ++row) {
    int col = row & 1;
    for (float x = min.x + (col ? step : 0.0f); x < max.x; x += step * 2.0f) {
      draw->AddRectFilled(
          ImVec2(x, y),
          ImVec2(std::min(x + step, max.x), std::min(y + step, max.y)), light);
    }
  }
  draw->PopClipRect();
}

AspectFittedRect ComputeAspectFittedRect(ImVec2 frame_min, ImVec2 frame_max,
                                         int source_width, int source_height,
                                         float fixed_scale) {
  const float frame_w = std::max(0.0f, frame_max.x - frame_min.x);
  const float frame_h = std::max(0.0f, frame_max.y - frame_min.y);
  if (frame_w <= 0.0f || frame_h <= 0.0f || source_width <= 0 ||
      source_height <= 0) {
    return {frame_min, frame_min, 0.0f};
  }
  const float src_w = static_cast<float>(source_width);
  const float src_h = static_cast<float>(source_height);
  const float scale = (fixed_scale > 0.0f)
                          ? fixed_scale
                          : std::min(frame_w / src_w, frame_h / src_h);
  const float draw_w = std::max(1.0f, src_w * scale);
  const float draw_h = std::max(1.0f, src_h * scale);
  const float offset_x = std::floor(std::max(0.0f, (frame_w - draw_w) * 0.5f));
  const float offset_y = std::floor(std::max(0.0f, (frame_h - draw_h) * 0.5f));
  const ImVec2 img_min(frame_min.x + offset_x, frame_min.y + offset_y);
  const ImVec2 img_max(img_min.x + draw_w, img_min.y + draw_h);
  return {img_min, img_max, scale};
}

void DrawCustomPageThumbnail(ImDrawList* draw,
                             const CustomGfxPagePreview* preview, ImVec2 min,
                             ImVec2 max, bool loading_hint) {
  if (!draw || max.x <= min.x || max.y <= min.y) {
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  if (preview == nullptr) {
    DrawCheckerboardBackdrop(draw, min, max, 5.0f);
    if (loading_hint) {
      const char* text = "Loading...";
      const ImVec2 sz = ImGui::CalcTextSize(text);
      draw->AddText(ImVec2(min.x + (max.x - min.x - sz.x) * 0.5f,
                           min.y + (max.y - min.y - sz.y) * 0.5f),
                    ImGui::ColorConvertFloat4ToU32(
                        gui::ConvertColorToImVec4(theme.text_secondary)),
                    text);
    }
    return;
  }
  if (preview->failed || !preview->loaded || preview->width <= 0 ||
      preview->height <= 0) {
    DrawCheckerboardBackdrop(draw, min, max, 5.0f);
    draw->AddRectFilled(
        min, max,
        ImGui::ColorConvertFloat4ToU32(
            gui::ConvertColorToImVec4(theme.background.WithAlpha(0.65f))));
    const char* text = "Preview unavailable";
    const ImVec2 sz = ImGui::CalcTextSize(text);
    draw->AddText(ImVec2(min.x + (max.x - min.x - sz.x) * 0.5f,
                         min.y + (max.y - min.y - sz.y) * 0.5f),
                  ImGui::ColorConvertFloat4ToU32(
                      gui::ConvertColorToImVec4(theme.warning)),
                  text);
    return;
  }

  // Fill letterbox margins with surface backdrop so true sheet bounds stay distinct.
  draw->AddRectFilled(min, max,
                      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(
                          theme.background.WithAlpha(1.0f))));
  const AspectFittedRect fitted =
      ComputeAspectFittedRect(min, max, preview->width, preview->height);
  DrawCheckerboardBackdrop(draw, fitted.min, fitted.max, 5.0f);

  if (preview->bitmap.texture() != nullptr) {
    gui::ScopedNearestSampling nearest_sampling(draw);
    draw->AddImage((ImTextureID)(intptr_t)preview->bitmap.texture(), fitted.min,
                   fitted.max, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE);
  } else if (preview->pixels.size() >=
             static_cast<size_t>(preview->width) * preview->height) {
    const float sx =
        (fitted.max.x - fitted.min.x) / static_cast<float>(preview->width);
    const float sy =
        (fitted.max.y - fitted.min.y) / static_cast<float>(preview->height);
    constexpr int stride = 2;
    for (int y = 0; y < preview->height; y += stride) {
      const int y1 = std::min(preview->height, y + stride);
      for (int x = 0; x < preview->width; x += stride) {
        const uint8_t idx =
            preview->pixels[static_cast<size_t>(y) * preview->width + x];
        if (idx == 0) {
          continue;
        }
        const int x1 = std::min(preview->width, x + stride);
        const ImU32 color =
            Bgr555ToImU32(preview->palette[idx & 0x0F], /*alpha=*/255);
        draw->AddRectFilled(
            ImVec2(fitted.min.x + x * sx, fitted.min.y + y * sy),
            ImVec2(fitted.min.x + x1 * sx, fitted.min.y + y1 * sy), color);
      }
    }
  }

  if (fitted.min.x > min.x + 0.5f || fitted.min.y > min.y + 0.5f ||
      fitted.max.x < max.x - 0.5f || fitted.max.y < max.y - 0.5f) {
    draw->AddRect(fitted.min, fitted.max,
                  ImGui::ColorConvertFloat4ToU32(
                      gui::ConvertColorToImVec4(theme.border.WithAlpha(0.70f))),
                  0.0f, 1.0f);
  }
}

void DrawPaletteSwatchStrip(ImDrawList* draw,
                            const std::array<uint16_t, 16>& palette, int bpp,
                            uint16_t allowed_index_mask, ImVec2 min,
                            ImVec2 max) {
  if (!draw || max.x <= min.x || max.y <= min.y) {
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const int color_count = std::clamp(1 << std::clamp(bpp, 2, 4), 4, 16);
  const int visible_slots = std::max(1, color_count - 1);
  const float slot_w = (max.x - min.x) / static_cast<float>(visible_slots);
  draw->AddRectFilled(min, max,
                      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(
                          theme.background.WithAlpha(1.0f))));
  const ImU32 disallowed_col = ImGui::ColorConvertFloat4ToU32(
      gui::ConvertColorToImVec4(theme.error.WithAlpha(0.70f)));
  for (int i = 1; i < color_count; ++i) {
    const float x0 = min.x + static_cast<float>(i - 1) * slot_w;
    const float x1 = (i == color_count - 1) ? max.x : (x0 + slot_w);
    const bool allowed = core::IsCustomGfxIndexAllowed(allowed_index_mask, i);
    const uint8_t alpha = allowed ? 255 : 65;
    draw->AddRectFilled(ImVec2(x0, min.y), ImVec2(x1, max.y),
                        Bgr555ToImU32(palette[static_cast<size_t>(i)], alpha));
    if (!allowed) {
      draw->AddLine(ImVec2(x0, max.y), ImVec2(x1, min.y), disallowed_col, 1.0f);
    }
  }
  draw->AddRect(min, max,
                ImGui::ColorConvertFloat4ToU32(
                    gui::ConvertColorToImVec4(theme.border.WithAlpha(0.75f))));
}

std::string FormatCustomCategoryDisplayName(std::string_view raw_category) {
  if (raw_category.empty()) {
    return "General";
  }
  std::string lower(raw_category);
  std::transform(
      lower.begin(), lower.end(), lower.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (lower == "npcs") {
    return "NPCs";
  }
  if (lower == "npc") {
    return "NPC";
  }
  if (lower == "hud" || lower == "ui" || lower == "bg" || lower == "fx" ||
      lower == "ow") {
    std::string upper = lower;
    std::transform(
        upper.begin(), upper.end(), upper.begin(),
        [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return upper;
  }

  std::string out;
  out.reserve(raw_category.size());
  bool cap_next = true;
  for (char ch : raw_category) {
    if (ch == '_' || ch == '-' || ch == ' ') {
      if (!out.empty() && out.back() != ' ') {
        out.push_back(' ');
      }
      cap_next = true;
      continue;
    }
    if (cap_next) {
      out.push_back(
          static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
      cap_next = false;
    } else {
      out.push_back(
          static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
  }
  return out.empty() ? std::string(raw_category) : out;
}

}  // namespace yaze::editor
