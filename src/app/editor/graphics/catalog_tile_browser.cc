#include "app/editor/graphics/catalog_tile_browser.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_association_links.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/palette_controls_panel.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "app/platform/asset_loader.h"
#include "app/platform/sdl_compat.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/file_util.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/graphics_sheet_store.h"

namespace yaze::editor {
namespace {
using Colors = std::array<ImU32, 16>;

std::mutex& FocusRequestMutex() {
  static auto* mutex = new std::mutex();
  return *mutex;
}

std::optional<CatalogTileBrowserFocusRequest>& PendingFocusRequest() {
  static auto* request = new std::optional<CatalogTileBrowserFocusRequest>();
  return *request;
}

std::string ToLowerAscii(std::string value) {
  std::transform(
      value.begin(), value.end(), value.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

struct CheckerPair {
  ImU32 light;
  ImU32 dark;
};

CheckerPair ThemeCheckerColors() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const bool light_surface = theme.surface.ToHSL().l > 0.5f;
  const gui::Color base_cell = theme.surface;
  const gui::Color alt_cell =
      light_surface ? base_cell.Darker(0.10f) : base_cell.Lighter(0.10f);
  return {
      ImGui::GetColorU32(gui::ConvertColorToImVec4(base_cell)),
      ImGui::GetColorU32(gui::ConvertColorToImVec4(alt_cell)),
  };
}

bool SameRect(const CatalogArtRect& a, const CatalogArtRect& b) {
  return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

const CatalogSheetSource* SelectedSource(
    const CatalogTileBrowserState& browser) {
  return browser.source >= 0 && size_t(browser.source) < browser.sources.size()
             ? &browser.sources[browser.source]
             : nullptr;
}

CatalogSheetSource* MutableSelectedSource(CatalogTileBrowserState& browser) {
  return browser.source >= 0 && size_t(browser.source) < browser.sources.size()
             ? &browser.sources[browser.source]
             : nullptr;
}

std::mutex& PayloadCacheMutex() {
  static auto* mutex = new std::mutex();
  return *mutex;
}

struct PayloadCacheState {
  std::string path;
  int64_t mtime = 0;
  std::vector<CatalogSheetSource> sources;
};

PayloadCacheState& SharedPayloadCache() {
  static auto* state = new PayloadCacheState();
  return *state;
}

void InvalidateCatalogArtPayloadCache() {
  std::lock_guard<std::mutex> lock(PayloadCacheMutex());
  SharedPayloadCache().path.clear();
  SharedPayloadCache().mtime = 0;
  SharedPayloadCache().sources.clear();
}

std::string EffectiveSymmetryMode(const CatalogTileBrowserState& browser,
                                  const CatalogSheetSource& source) {
  if (browser.mirror_h_preview && !browser.mirror_v_preview)
    return "mirror_h_half";
  if (browser.mirror_v_preview && !browser.mirror_h_preview)
    return "mirror_v_half";
  if (!browser.mirror_h_preview && !browser.mirror_v_preview) {
    if (source.symmetry_mode == "subtile_8px")
      return "subtile_8px";
    return "full";
  }
  if (source.symmetry_mode == "mirror_v_half")
    return "mirror_v_half";
  return "mirror_h_half";
}

absl::Status RebuildLivePreview(CatalogTileBrowserState& browser) {
  const auto* source = SelectedSource(browser);
  if (!source)
    return absl::FailedPreconditionError("Select a catalog asset");
  const auto id = source->asset_id.empty() ? source->id : source->asset_id;

  CatalogAssetPreview image;
  if (source->is_mcgfx_entry) {
    const std::string sym = EffectiveSymmetryMode(browser, *source);
    const bool both_mirrors =
        browser.mirror_h_preview && browser.mirror_v_preview;
    const std::string build_sym = both_mirrors ? "full" : sym;
    ASSIGN_OR_RETURN(
        image, BuildMcgfxAssetPreview(*source, browser.nudge_bbox, build_sym,
                                      /*use_assembly_parts=*/true));
    if (both_mirrors) {
      ApplyCatalogPreviewMirror(image, /*mirror_h=*/true, /*mirror_v=*/true);
    }
    browser.nudge_symmetry_mode = sym;
  } else {
    ASSIGN_OR_RETURN(image, AssembleCatalogAsset(browser.sources, id));
    if (browser.mirror_h_preview || browser.mirror_v_preview) {
      ApplyCatalogPreviewMirror(image, browser.mirror_h_preview,
                                browser.mirror_v_preview);
    }
  }

  CancelCatalogArtPreview(browser);
  browser.asset_cache_id = id;
  browser.asset_preview = std::move(image);
  if (source->is_mcgfx_entry) {
    browser.art_selection = {0, 0, browser.asset_preview->width,
                             browser.asset_preview->height};
  } else {
    const bool valid_sel =
        browser.art_selection.width > 0 && browser.art_selection.height > 0 &&
        browser.art_selection.x >= 0 && browser.art_selection.y >= 0 &&
        browser.art_selection.x + browser.art_selection.width <=
            browser.asset_preview->width &&
        browser.art_selection.y + browser.art_selection.height <=
            browser.asset_preview->height;
    if (!valid_sel) {
      browser.art_selection = {0, 0, browser.asset_preview->width,
                               browser.asset_preview->height};
    }
  }
  browser.art_drag_x = browser.art_drag_y = -1;
  return absl::OkStatus();
}

absl::Status EnsureAssetPreview(CatalogTileBrowserState& browser) {
  const auto* source = SelectedSource(browser);
  if (!source)
    return absl::FailedPreconditionError("Select a catalog asset");
  const auto id = source->asset_id.empty() ? source->id : source->asset_id;
  if (browser.asset_preview && browser.asset_cache_id == id)
    return absl::OkStatus();
  browser.nudge_bbox =
      source->is_mcgfx_entry ? source->source_bbox : CatalogArtRect{};
  browser.nudge_symmetry_mode = source->symmetry_mode;
  browser.mirror_h_preview = (source->symmetry_mode == "mirror_h_half");
  browser.mirror_v_preview = (source->symmetry_mode == "mirror_v_half");
  browser.active_sheet_size = source->is_mcgfx_entry
                                  ? InspectMcgfxSourceSheetSize(*source)
                                  : std::nullopt;
  browser.art_selection = {};
  return RebuildLivePreview(browser);
}

void ResetSourceSelection(CatalogTileBrowserState& browser, int source) {
  browser.source = source;
  browser.selected.clear();
  browser.last_source_tile = browser.drag_start = -1;
  browser.pending.reset();
  browser.asset_cache_id.clear();
  browser.asset_preview.reset();
  browser.nudge_bbox = {};
  browser.nudge_symmetry_mode.clear();
  browser.mirror_h_preview = false;
  browser.mirror_v_preview = false;
  browser.active_sheet_size.reset();
  CancelCatalogArtPreview(browser);
  if (SelectedSource(browser)) {
    const auto status = EnsureAssetPreview(browser);
    if (!status.ok())
      browser.status = std::string(status.message());
  }
}

bool SameSourcePattern(const GraphicsEditContext& a,
                       const GraphicsEditContext& b) {
  if (a.owner != b.owner || a.resolved.surface != b.resolved.surface ||
      a.resolved.id != b.resolved.id ||
      a.resolved.parent_id != b.resolved.parent_id ||
      a.pattern_width != b.pattern_width ||
      a.pattern_height != b.pattern_height ||
      a.targets.size() != b.targets.size() ||
      a.pattern_cells.size() != b.pattern_cells.size())
    return false;
  for (size_t i = 0; i < a.targets.size(); ++i)
    if (a.targets[i].sheet_id != b.targets[i].sheet_id ||
        a.targets[i].tile_index != b.targets[i].tile_index)
      return false;
  for (size_t i = 0; i < a.pattern_cells.size(); ++i) {
    const auto& x = a.pattern_cells[i];
    const auto& y = b.pattern_cells[i];
    if (x.x != y.x || x.y != y.y || x.target != y.target ||
        x.hflip != y.hflip || x.vflip != y.vflip)
      return false;
  }
  return true;
}

bool Matches(std::string value, std::string filter) {
  const auto lower = [](unsigned char c) {
    return std::tolower(c);
  };
  std::transform(value.begin(), value.end(), value.begin(), lower);
  std::transform(filter.begin(), filter.end(), filter.begin(), lower);
  return value.find(filter) != std::string::npos;
}

// Draw from the immutable source or owning store; never from the global Arena.
int DrawSheet(const char* id, const std::vector<uint8_t>& pixels,
              const Colors& colors, const std::set<int>& selected = {},
              int* hovered_tile = nullptr, bool show_hover_details = false) {
  if (pixels.size() != 4096)
    return -1;
  const float scale =
      std::clamp(ImGui::GetContentRegionAvail().x / 128.f, 2.f, 5.f);
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton(id, ImVec2(128 * scale, 32 * scale));
  gui::AutoRegisterLastItem("canvas", id);
  auto* draw = ImGui::GetWindowDrawList();
  const CheckerPair checker = ThemeCheckerColors();
  for (int y = 0; y < 32; ++y) {
    for (int x = 0; x < 128; ++x) {
      const uint8_t index = pixels[y * 128 + x];
      const ImU32 color =
          index == 0 ? (((x / 4 + y / 4) % 2) ? checker.light : checker.dark)
                     : colors[index & 15];
      draw->AddRectFilled(
          ImVec2(origin.x + x * scale, origin.y + y * scale),
          ImVec2(origin.x + (x + 1) * scale, origin.y + (y + 1) * scale),
          color);
    }
  }
  const ImU32 selected_col = ImGui::GetColorU32(gui::GetSelectedColor());
  for (int tile : selected) {
    const ImVec2 a(origin.x + (tile % 16) * 8 * scale,
                   origin.y + (tile / 16) * 8 * scale);
    draw->AddRect(a, ImVec2(a.x + 8 * scale, a.y + 8 * scale), selected_col,
                  0.f, 2.f);
  }
  if (ImGui::IsItemHovered()) {
    const auto mouse = ImGui::GetIO().MousePos;
    const int x = std::clamp(int((mouse.x - origin.x) / (8 * scale)), 0, 15);
    const int y = std::clamp(int((mouse.y - origin.y) / (8 * scale)), 0, 3);
    const int tile_idx = y * 16 + x;
    if (hovered_tile)
      *hovered_tile = tile_idx;
    if (gui::TileSelectorWidget::ShouldShowHoverTooltip(
            show_hover_details, ImGui::GetIO().KeyAlt)) {
      ImGui::BeginTooltip();
      {
        gui::ScopedTabularFont tabular;
        ImGui::Text("Tile $%02X (%d, %d)", tile_idx, x, y);
      }
      constexpr float kPreviewZoom = 4.0f;
      const ImVec2 preview_origin = ImGui::GetCursorScreenPos();
      auto* tip_draw = ImGui::GetWindowDrawList();
      for (int py = 0; py < 8; ++py) {
        for (int px = 0; px < 8; ++px) {
          const uint8_t idx = pixels[(y * 8 + py) * 128 + (x * 8 + px)];
          const ImU32 col = idx == 0 ? (((px / 2 + py / 2) % 2) ? checker.light
                                                                : checker.dark)
                                     : colors[idx & 15];
          tip_draw->AddRectFilled(
              ImVec2(preview_origin.x + px * kPreviewZoom,
                     preview_origin.y + py * kPreviewZoom),
              ImVec2(preview_origin.x + (px + 1) * kPreviewZoom,
                     preview_origin.y + (py + 1) * kPreviewZoom),
              col);
        }
      }
      ImGui::Dummy(ImVec2(8 * kPreviewZoom, 8 * kPreviewZoom));
      ImGui::EndTooltip();
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
      return tile_idx;
  }
  return -1;
}
// Compare an assembled selection, including multi-page and mirrored assets,
// against the current sheet. Never stage a write just by hovering a tile.
void DrawPlacementReview(CatalogTileBrowserState& browser,
                         GraphicsEditorState& destination, const Colors& colors,
                         const std::string& usage, UndoManager* history) {
  if (!browser.asset_preview || browser.asset_preview->bpp != 3)
    return;
  if (!ImGui::CollapsingHeader("Placement and tile reuse"))
    return;
  const auto* store = ActiveSheetStore(destination);
  const uint16_t sheet = destination.current_sheet_id;
  if (!store || !store->HasSheet(sheet)) {
    browser.placement.reset();
    ImGui::TextDisabled("Select a loaded destination sheet.");
    return;
  }
  const auto current = store->Sheet(sheet);
  const std::vector<uint8_t> before(current.begin(), current.end());
  const auto& crop = browser.art_selection;
  if (browser.asset_preview->is_rgba) {
    ImGui::TextWrapped(
        "This preview uses 3bpp indices quantized from RGBA. "
        "Check each color against the destination palette.");
  }
  ImGui::Text("Crop %d,%d   %d x %d px   Sheet $%02X", crop.x, crop.y,
              crop.width, crop.height, sheet);
  if (!usage.empty())
    ImGui::TextWrapped("Used by %s", usage.c_str());
  ImGui::TextWrapped(
      "Pick the first tile below. Check shared users and reserved tiles before "
      "copying.");
  const int clicked =
      DrawSheet("##PlacementSource", before, colors, {browser.placement_first},
                nullptr, browser.show_hover_details_);
  if (clicked >= 0) {
    browser.placement_first = clicked;
    browser.placement.reset();
  }
  if (gui::AutoInputInt("First tile##Placement", &browser.placement_first)) {
    browser.placement_first = std::clamp(browser.placement_first, 0, 63);
    browser.placement.reset();
  }
  const bool preview = gui::AutoButton("Preview placement");
  ImGui::SameLine();
  const bool compare = gui::AutoButton("Compare positions");
  if (compare || preview) {
    auto plan = compare ? core::CompareCatalogPositions(
                              sheet, before, *browser.asset_preview, crop)
                        : core::PreviewCatalogPlacement(
                              sheet, before, *browser.asset_preview, crop,
                              browser.placement_first);
    browser.placement.reset();
    if (!plan.ok()) {
      browser.status = std::string(plan.status().message());
    } else {
      plan->copy.destination_owner = destination.game_data;
      plan->copy.destination_revision = store->Revision(sheet);
      browser.placement_first = plan->first;
      browser.placement = std::move(*plan);
      browser.status =
          compare ? "Fewest occupied tiles changed. Blank tiles can still be "
                    "in use."
                  : "Preview only. The destination palette stays unchanged.";
    }
  }
  if (!browser.placement)
    return;
  const auto& result = *browser.placement;
  const auto& copy = result.copy;
  if (copy.destination_owner != destination.game_data ||
      copy.sheet_id != sheet ||
      copy.destination_revision != store->Revision(sheet) ||
      copy.before_pixels != before) {
    browser.placement.reset();
    browser.status = "Sheet changed. Preview the placement again.";
    return;
  }
  const std::set<int> changed(copy.changed_tiles.begin(),
                              copy.changed_tiles.end());
  ImGui::Text("Proposed first tile $%02X", result.first);
  DrawSheet("##PlacementProposed", copy.after_pixels, colors, changed, nullptr,
            browser.show_hover_details_);
  ImGui::TextWrapped(
      "Literal copy changes %zu tiles (%d occupied), %d pixels. "
      "%zu bytes of planar tiles touched.",
      changed.size(), result.occupied_changes, result.changed_pixels,
      changed.size() * 24);
  ImGui::TextWrapped(
      "With tilemap reuse, %d new patterns cost %d bytes before "
      "compression. A copy does not remap shared references.",
      result.new_patterns, result.new_patterns * 24);
  if (!result.reuse.empty() && ImGui::TreeNode("Reusable characters")) {
    for (const auto& ref : result.reuse)
      ImGui::Text("$%02X  <-  $%02X%s%s  (%s)", ref.destination, ref.source,
                  ref.hflip ? " H" : "", ref.vflip ? " V" : "",
                  ref.within_crop ? "in crop" : "on sheet");
    ImGui::TreePop();
  }
  if (changed.empty())
    return;
  gui::DisabledScope blocked(!history || destination.selection.is_floating);
  if (gui::AutoButton("Apply literal crop")) {
    const auto status = ApplyCatalogTileTransfer(copy, destination, history);
    browser.status = status.ok() ? "Copied the crop. Undo restores the sheet."
                                 : std::string(status.message());
    browser.placement.reset();
  }
}

void DrawLogicalAsset(CatalogTileBrowserState& browser, const Colors& colors) {
  if (!browser.asset_preview)
    return;
  const auto& image = *browser.asset_preview;
  const auto* active_source = SelectedSource(browser);
  const std::string active_sym =
      active_source ? EffectiveSymmetryMode(browser, *active_source)
                    : std::string();

  {
    gui::ScopedTabularFont tabular;
    ImGui::Text("Complete asset: %d x %d pixels; %s", image.width, image.height,
                image.is_rgba ? "RGBA + 3bpp"
                              : (std::to_string(image.bpp) + " bpp").c_str());
  }
  if (!active_sym.empty()) {
    ImGui::SameLine();
    gui::StatusBadge(active_sym.c_str(), active_sym == "full"
                                             ? gui::ButtonType::Info
                                             : gui::ButtonType::Warning);
  }
  if (active_source && active_source->is_mcgfx_entry &&
      active_source->resolved_source_sheet_path.empty() &&
      active_source->preview_path.empty()) {
    ImGui::TextDisabled(
        "Source sheet unavailable on disk (%s); metadata & bbox nudge active.",
        active_source->source_origin.c_str());
  }

  const float toggle_row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const auto fit_same_line = [&](float item_width) {
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
            item_width <=
        toggle_row_right) {
      ImGui::SameLine();
    }
  };
  const auto checkbox_width = [](const char* label) {
    return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x +
           ImGui::CalcTextSize(label, nullptr, true).x;
  };
  const auto button_width = [](const char* label) {
    return ImGui::CalcTextSize(label, nullptr, true).x +
           ImGui::GetStyle().FramePadding.x * 2.0f;
  };

  gui::AutoCheckbox("8x8 Grid", &browser.show_grid_8x8);
  fit_same_line(checkbox_width("16x16 Grid"));
  gui::AutoCheckbox("16x16 Grid", &browser.show_grid_16x16);
  bool mirror_changed = false;
  fit_same_line(checkbox_width("H-Mirror"));
  mirror_changed |= gui::AutoCheckbox("H-Mirror", &browser.mirror_h_preview);
  fit_same_line(checkbox_width("V-Mirror"));
  mirror_changed |= gui::AutoCheckbox("V-Mirror", &browser.mirror_v_preview);
  if (mirror_changed) {
    const auto status = RebuildLivePreview(browser);
    if (!status.ok())
      browser.status = std::string(status.message());
  }
  if (!browser.asset_preview)
    return;
  const auto& active_image = *browser.asset_preview;

  ImGui::TextUnformatted(
      "Drag an 8-pixel rectangle, or select the whole asset.");
  const float scale = std::clamp(
      ImGui::GetContentRegionAvail().x / active_image.width, 1.f, 4.f);
  ImGui::BeginChild(
      "CatalogLogicalAsset",
      ImVec2(0, std::min(330.f, active_image.height * scale + 16)),
      ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
  const auto origin = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton(
      "Logical asset pixels",
      ImVec2(active_image.width * scale, active_image.height * scale));
  gui::AutoRegisterLastItem("canvas", "Logical asset pixels");
  auto* draw = ImGui::GetWindowDrawList();
  const CheckerPair checker = ThemeCheckerColors();
  const size_t expected_rgba_bytes =
      static_cast<size_t>(active_image.width) * active_image.height * 4;
  const bool draw_rgba = active_image.is_rgba &&
                         active_image.rgba_pixels.size() == expected_rgba_bytes;
  if (draw_rgba) {
    for (int y = 0; y < active_image.height; ++y) {
      for (int x = 0; x < active_image.width;) {
        const auto color_at = [&](int px) {
          const size_t idx =
              (static_cast<size_t>(y) * active_image.width + px) * 4;
          const uint8_t alpha = active_image.rgba_pixels[idx + 3];
          if (alpha < 128) {
            return (px / 4 + y / 4) % 2 ? checker.light : checker.dark;
          }
          return (static_cast<ImU32>(alpha) << IM_COL32_A_SHIFT) |
                 (static_cast<ImU32>(active_image.rgba_pixels[idx + 2])
                  << IM_COL32_B_SHIFT) |
                 (static_cast<ImU32>(active_image.rgba_pixels[idx + 1])
                  << IM_COL32_G_SHIFT) |
                 (static_cast<ImU32>(active_image.rgba_pixels[idx + 0])
                  << IM_COL32_R_SHIFT);
        };
        const auto color = color_at(x);
        int end = x + 1;
        while (end < active_image.width && color_at(end) == color)
          ++end;
        draw->PrimReserve(6, 4);
        draw->PrimRect(
            ImVec2(origin.x + x * scale, origin.y + y * scale),
            ImVec2(origin.x + end * scale, origin.y + (y + 1) * scale), color);
        x = end;
      }
    }
  } else {
    for (int y = 0; y < active_image.height; ++y) {
      for (int x = 0; x < active_image.width;) {
        const auto index =
            active_image.indexed_pixels[y * active_image.width + x];
        const auto color_at = [&](int px) {
          return index == 0
                     ? ((px / 4 + y / 4) % 2 ? checker.light : checker.dark)
                     : colors[index & 15];
        };
        const auto color = color_at(x);
        int end = x + 1;
        while (end < active_image.width &&
               active_image.indexed_pixels[y * active_image.width + end] ==
                   index &&
               color_at(end) == color)
          ++end;
        draw->PrimReserve(6, 4);
        draw->PrimRect(
            ImVec2(origin.x + x * scale, origin.y + y * scale),
            ImVec2(origin.x + end * scale, origin.y + (y + 1) * scale), color);
        x = end;
      }
    }
  }
  if (browser.show_grid_8x8) {
    ImVec4 grid8_rgba = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    grid8_rgba.w = 0.28f;
    const ImU32 grid8_col = ImGui::GetColorU32(grid8_rgba);
    const float max_x = origin.x + active_image.width * scale;
    const float max_y = origin.y + active_image.height * scale;
    for (int gx = 0; gx <= active_image.width; gx += 8) {
      const float px = origin.x + gx * scale;
      draw->AddRectFilled(ImVec2(px, origin.y), ImVec2(px + 1.0f, max_y),
                          grid8_col);
    }
    for (int gy = 0; gy <= active_image.height; gy += 8) {
      const float py = origin.y + gy * scale;
      draw->AddRectFilled(ImVec2(origin.x, py), ImVec2(max_x, py + 1.0f),
                          grid8_col);
    }
  }
  if (browser.show_grid_16x16) {
    ImVec4 grid16_rgba = gui::GetSelectedColor();
    grid16_rgba.w = 0.65f;
    const ImU32 grid16_col = ImGui::GetColorU32(grid16_rgba);
    const float max_x = origin.x + active_image.width * scale;
    const float max_y = origin.y + active_image.height * scale;
    for (int gx = 0; gx <= active_image.width; gx += 16) {
      const float px = origin.x + gx * scale;
      draw->AddRectFilled(ImVec2(px, origin.y), ImVec2(px + 1.5f, max_y),
                          grid16_col);
    }
    for (int gy = 0; gy <= active_image.height; gy += 16) {
      const float py = origin.y + gy * scale;
      draw->AddRectFilled(ImVec2(origin.x, py), ImVec2(max_x, py + 1.5f),
                          grid16_col);
    }
  }
  if (ImGui::IsItemHovered()) {
    if (gui::TileSelectorWidget::ShouldShowHoverTooltip(
            browser.show_hover_details_, ImGui::GetIO().KeyAlt)) {
      const auto mouse = ImGui::GetMousePos();
      const int px = std::clamp(int((mouse.x - origin.x) / scale), 0,
                                active_image.width - 1);
      const int py = std::clamp(int((mouse.y - origin.y) / scale), 0,
                                active_image.height - 1);
      gui::ScopedTabularFont tabular;
      if (draw_rgba) {
        const size_t idx =
            (static_cast<size_t>(py) * active_image.width + px) * 4;
        ImGui::SetTooltip("Tile (%d, %d) | Pixel (%d, %d) | RGBA (%u,%u,%u,%u)",
                          px / 8, py / 8, px, py,
                          active_image.rgba_pixels[idx + 0],
                          active_image.rgba_pixels[idx + 1],
                          active_image.rgba_pixels[idx + 2],
                          active_image.rgba_pixels[idx + 3]);
      } else {
        const uint8_t idx =
            active_image.indexed_pixels[py * active_image.width + px];
        ImGui::SetTooltip("Tile (%d, %d) | Pixel (%d, %d) | Index %u", px / 8,
                          py / 8, px, py, idx);
      }
    }
    if (!ImGui::GetIO().KeyAlt &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      const auto mouse = ImGui::GetMousePos();
      browser.art_drag_x =
          std::clamp(int((mouse.x - origin.x) / (8 * scale)), 0,
                     std::max(0, active_image.width / 8 - 1));
      browser.art_drag_y =
          std::clamp(int((mouse.y - origin.y) / (8 * scale)), 0,
                     std::max(0, active_image.height / 8 - 1));
    }
  }
  const auto& selected = browser.art_selection;
  if (const auto* src = SelectedSource(browser)) {
    const std::string source_key =
        src->asset_id.empty() ? src->id : src->asset_id;
    gui::BeginCatalogArtDragSource(
        browser.loaded_path.c_str(), source_key.c_str(), selected.x, selected.y,
        selected.width, selected.height, active_image.bpp, &browser,
        src->title.c_str());
  }
  if (!ImGui::GetIO().KeyAlt && browser.art_drag_x >= 0 &&
      ImGui::IsMouseDown(ImGuiMouseButton_Left) && active_image.width >= 8 &&
      active_image.height >= 8) {
    const auto mouse = ImGui::GetMousePos();
    const int x = std::clamp(int((mouse.x - origin.x) / (8 * scale)), 0,
                             active_image.width / 8 - 1);
    const int y = std::clamp(int((mouse.y - origin.y) / (8 * scale)), 0,
                             active_image.height / 8 - 1);
    const CatalogArtRect rectangle{std::min(x, browser.art_drag_x) * 8,
                                   std::min(y, browser.art_drag_y) * 8,
                                   (std::abs(x - browser.art_drag_x) + 1) * 8,
                                   (std::abs(y - browser.art_drag_y) + 1) * 8};
    if (!SameRect(rectangle, browser.art_selection)) {
      browser.art_selection = rectangle;
      CancelCatalogArtPreview(browser);
    }
  }
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
    browser.art_drag_x = browser.art_drag_y = -1;
  draw->AddRect(
      ImVec2(origin.x + selected.x * scale, origin.y + selected.y * scale),
      ImVec2(origin.x + (selected.x + selected.width) * scale,
             origin.y + (selected.y + selected.height) * scale),
      ImGui::GetColorU32(gui::GetSelectedColor()), 0.0f, 2.0f,
      ImDrawFlags_None);
  ImGui::EndChild();
  if (const auto* src = SelectedSource(browser)) {
    const std::string source_key =
        src->asset_id.empty() ? src->id : src->asset_id;
    const std::string drag_label = absl::StrFormat(
        ICON_MD_DRAG_INDICATOR " Drag %dx%d Crop (%dbpp)##CatalogCropDrag",
        selected.width, selected.height, active_image.bpp);
    ImGui::Button(drag_label.c_str());
    gui::BeginCatalogArtDragSource(
        browser.loaded_path.c_str(), source_key.c_str(), selected.x, selected.y,
        selected.width, selected.height, active_image.bpp, &browser,
        src->title.c_str());
    HOVER_HINT(
        "Drag onto Pixel Editor or Object Composite canvas (or Alt+Drag on "
        "preview)");
    if (browser.open_png_in_image_import || browser.open_file_in_image_import) {
      auto build_crop_png = [&]() {
        util::PngImage crop_png;
        crop_png.width = selected.width;
        crop_png.height = selected.height;
        if (draw_rgba) {
          crop_png.indexed = false;
          crop_png.rgba.resize(static_cast<size_t>(selected.width) *
                               selected.height * 4);
          for (int py = 0; py < selected.height; ++py) {
            for (int px = 0; px < selected.width; ++px) {
              const size_t sidx =
                  (static_cast<size_t>(selected.y + py) * active_image.width +
                   selected.x + px) *
                  4;
              const size_t didx =
                  (static_cast<size_t>(py) * selected.width + px) * 4;
              std::copy_n(&active_image.rgba_pixels[sidx], 4,
                          &crop_png.rgba[didx]);
            }
          }
          return crop_png;
        }
        crop_png.indexed = true;
        crop_png.indices.resize(static_cast<size_t>(selected.width) *
                                selected.height);
        for (int py = 0; py < selected.height; ++py) {
          for (int px = 0; px < selected.width; ++px) {
            crop_png.indices[static_cast<size_t>(py) * selected.width + px] =
                active_image
                    .indexed_pixels[static_cast<size_t>(selected.y + py) *
                                        active_image.width +
                                    selected.x + px];
          }
        }
        const size_t pal_count = static_cast<size_t>(1 << active_image.bpp);
        crop_png.palette.resize(pal_count, {0, 0, 0, 255});
        if (!crop_png.palette.empty()) {
          crop_png.palette[0] = {0, 0, 0, 0};
        }
        for (size_t i = 0; i < pal_count && i < active_image.palette.size();
             ++i) {
          const auto c = gfx::ConvertSnesToRgb(active_image.palette[i]);
          crop_png.palette[i] = {static_cast<uint8_t>(c.red),
                                 static_cast<uint8_t>(c.green),
                                 static_cast<uint8_t>(c.blue),
                                 static_cast<uint8_t>(i == 0 ? 0 : 255)};
        }
        return crop_png;
      };
      if (browser.open_png_in_image_import) {
        fit_same_line(button_width("Quantize / Slice..."));
        if (gui::AutoButton("Quantize / Slice...")) {
          browser.open_png_in_image_import(build_crop_png(), src->title,
                                           active_image.bpp);
        }
        HOVER_HINT(
            "Open this catalog crop in Image Import to quantize to an active "
            "palette or slice into an Overworld V2 pack / Dungeon 0x6E "
            "object.");
      }
      fit_same_line(button_width("Convert to 3bpp (Image Import)"));
      if (gui::AutoButton("Convert to 3bpp (Image Import)")) {
        if (browser.open_png_in_image_import) {
          browser.open_png_in_image_import(build_crop_png(),
                                           src->title + " (3bpp)", 3);
        } else if (browser.open_file_in_image_import &&
                   !src->source_path.empty()) {
          browser.open_file_in_image_import(src->source_path, src->title);
        }
      }
      HOVER_HINT(
          "Send this catalog art directly to Image Import quantized for a "
          "3bpp sheet.");
    }
    if (browser.open_file_in_image_import && !src->source_path.empty()) {
      const std::string lower_path = ToLowerAscii(src->source_path);
      if (lower_path.size() >= 4 &&
          lower_path.compare(lower_path.size() - 4, 4, ".png") == 0) {
        fit_same_line(button_width("Open Source PNG"));
        if (gui::AutoButton("Open Source PNG")) {
          browser.open_file_in_image_import(src->source_path, src->title);
        }
      }
    }
  }

  if (active_source && active_source->is_mcgfx_entry) {
    ImGui::SeparatorText("Bbox Nudge (source sheet px)");
    bool bbox_changed = false;
    const int sheet_w =
        browser.active_sheet_size ? browser.active_sheet_size->first : 65535;
    const int sheet_h =
        browser.active_sheet_size ? browser.active_sheet_size->second : 65535;
    const auto draw_nudge_axis = [&](const char* input_label,
                                     const char* axis_tag, int& value,
                                     int min_val, int max_val) {
      ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.5f);
      const bool typed = ImGui::InputInt(input_label, &value, 0, 0,
                                         ImGuiInputTextFlags_EnterReturnsTrue);
      gui::AutoRegisterLastItem("input", input_label);
      bbox_changed |= typed;
      for (const int step : {-8, -4, 4, 8}) {
        const std::string btn_label = absl::StrFormat("%s%+d", axis_tag, step);
        fit_same_line(button_width(btn_label.c_str()));
        if (gui::AutoButton(btn_label.c_str())) {
          value += step;
          bbox_changed = true;
        }
      }
      value = std::clamp(value, min_val, std::max(min_val, max_val));
    };

    draw_nudge_axis("X", "X", browser.nudge_bbox.x, 0,
                    std::max(0, sheet_w - 4));
    draw_nudge_axis("Y", "Y", browser.nudge_bbox.y, 0,
                    std::max(0, sheet_h - 4));
    draw_nudge_axis(
        "W", "W", browser.nudge_bbox.width, 4,
        std::min(2048, std::max(4, sheet_w - browser.nudge_bbox.x)));
    draw_nudge_axis(
        "H", "H", browser.nudge_bbox.height, 4,
        std::min(2048, std::max(4, sheet_h - browser.nudge_bbox.y)));

    if (bbox_changed) {
      if (browser.active_sheet_size) {
        browser.nudge_bbox.width =
            std::clamp(browser.nudge_bbox.width, 4,
                       std::max(4, sheet_w - browser.nudge_bbox.x));
        browser.nudge_bbox.height =
            std::clamp(browser.nudge_bbox.height, 4,
                       std::max(4, sheet_h - browser.nudge_bbox.y));
      }
      const auto status = RebuildLivePreview(browser);
      if (!status.ok())
        browser.status = std::string(status.message());
    }

    const bool can_save = !active_source->catalog_file_path.empty() &&
                          !active_source->catalog_entry_id.empty();
    {
      gui::DisabledScope save_disabled(!can_save);
      if (gui::AutoButton("Save Bbox to Catalog")) {
        const std::string save_sym =
            EffectiveSymmetryMode(browser, *active_source);
        const auto saved = SaveCatalogEntryBbox(
            active_source->catalog_file_path, active_source->catalog_entry_id,
            browser.nudge_bbox, save_sym);
        if (!saved.ok()) {
          browser.status = "Save bbox failed: " + std::string(saved.message());
        } else {
          if (auto* mut = MutableSelectedSource(browser)) {
            if (mut->source_bbox != browser.nudge_bbox) {
              mut->assembly_parts_json.clear();
            }
            mut->source_bbox = browser.nudge_bbox;
            mut->pixel_width = browser.nudge_bbox.width;
            mut->pixel_height = browser.nudge_bbox.height;
            mut->symmetry_mode = save_sym;
          }
          InvalidateCatalogArtPayloadCache();
          (void)RebuildLivePreview(browser);
          browser.status = absl::StrFormat(
              "Saved bbox [%d, %d, %d, %d] (%s) for %s.", browser.nudge_bbox.x,
              browser.nudge_bbox.y, browser.nudge_bbox.width,
              browser.nudge_bbox.height, save_sym,
              active_source->catalog_entry_id);
        }
      }
    }
    if (!can_save &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "Load a writable catalog JSON entry to persist bbox updates.");
    }
    fit_same_line(button_width("Reset Bbox"));
    if (gui::AutoButton("Reset Bbox")) {
      browser.nudge_bbox = active_source->source_bbox;
      browser.mirror_h_preview =
          (active_source->symmetry_mode == "mirror_h_half");
      browser.mirror_v_preview =
          (active_source->symmetry_mode == "mirror_v_half");
      const auto status = RebuildLivePreview(browser);
      if (!status.ok())
        browser.status = std::string(status.message());
    }
    {
      gui::ScopedTabularFont tabular;
      ImGui::Text("Active bbox [%d, %d, %d, %d] | Crop %d,%d: %d x %d px",
                  browser.nudge_bbox.x, browser.nudge_bbox.y,
                  browser.nudge_bbox.width, browser.nudge_bbox.height,
                  selected.x, selected.y, selected.width, selected.height);
    }
    return;
  }

  int crop_x = selected.x / 8, crop_y = selected.y / 8;
  int crop_width = selected.width / 8, crop_height = selected.height / 8;
  const auto edit_crop = [](const char* label, int& value) {
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.5f);
    // A scalar input retains its own item ID for keyboard focus and widget
    // discovery. Step buttons wrap InputInt in a group whose final ID is zero.
    const bool changed = ImGui::InputInt(label, &value, 0, 0,
                                         ImGuiInputTextFlags_EnterReturnsTrue);
    gui::AutoRegisterLastItem("input", label);
    return changed;
  };
  ImGui::TextUnformatted("Crop in 8-pixel tiles; press Enter to commit.");
  bool crop_changed = edit_crop("Crop X (tiles)", crop_x);
  crop_changed |= edit_crop("Crop Y (tiles)", crop_y);
  crop_changed |= edit_crop("Crop width (tiles)", crop_width);
  crop_changed |= edit_crop("Crop height (tiles)", crop_height);
  if (crop_changed) {
    crop_x = std::clamp(crop_x, 0, active_image.width / 8 - 1);
    crop_y = std::clamp(crop_y, 0, active_image.height / 8 - 1);
    crop_width = std::clamp(crop_width, 1, active_image.width / 8 - crop_x);
    crop_height = std::clamp(crop_height, 1, active_image.height / 8 - crop_y);
    const CatalogArtRect rectangle{crop_x * 8, crop_y * 8, crop_width * 8,
                                   crop_height * 8};
    if (!SameRect(rectangle, browser.art_selection)) {
      browser.art_selection = rectangle;
      CancelCatalogArtPreview(browser);
    }
  }
  if (gui::AutoButton("Select whole asset")) {
    browser.art_selection = {0, 0, active_image.width, active_image.height};
    CancelCatalogArtPreview(browser);
  }
  ImGui::SameLine();
  {
    gui::ScopedTabularFont tabular;
    ImGui::Text("Crop %d,%d: %d x %d pixels", selected.x, selected.y,
                selected.width, selected.height);
  }
}

void DrawStagedPreview(CatalogTileBrowserState& browser) {
  if (!browser.staged_bitmap.is_active())
    return;
  const float scale = std::clamp(
      ImGui::GetContentRegionAvail().x / browser.staged_bitmap.width(), 0.25f,
      2.f);
  gui::CanvasFrameOptions options;
  options.canvas_size = ImVec2(browser.staged_bitmap.width() * scale + 4,
                               browser.staged_bitmap.height() * scale + 4);
  options.draw_grid = options.draw_context_menu = options.draw_overlay =
      options.render_popups = options.use_child_window = false;
  // The scrollbar helper takes content size and fills the remaining viewport.
  // Bound the preview viewport so Apply/Cancel remain reachable below it.
  const float preview_height =
      std::clamp(options.canvas_size.y + ImGui::GetStyle().WindowPadding.y * 2,
                 64.f, 330.f);
  ImGui::BeginChild("CatalogDetachedPreview", ImVec2(0, preview_height),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_HorizontalScrollbar);
  auto canvas = gui::BeginCanvas(browser.staged_canvas, options);
  browser.staged_canvas.DrawBitmap(browser.staged_bitmap, 2, 2, scale);
  gui::EndCanvas(browser.staged_canvas, canvas, options);
  ImGui::EndChild();
}

struct KindFilterOption {
  const char* label;
  std::optional<CatalogResourceKind> kind;
  bool palettes_only;
};

constexpr KindFilterOption kKindFilterOptions[] = {
    {"All resources", std::nullopt, false},
    {"Overworld tile motifs", CatalogResourceKind::kOverworldTile, false},
    {"Dungeon tile motifs", CatalogResourceKind::kDungeonTile, false},
    {"Interior tile motifs", CatalogResourceKind::kInteriorTile, false},
    {"Sprite family poses", CatalogResourceKind::kSpritePose, false},
    {"Palettes", std::nullopt, true},
    {"Other source sheets", CatalogResourceKind::kOtherSheet, false}};

CatalogSourceFilter BrowserFilter(const CatalogTileBrowserState& browser) {
  const int count = static_cast<int>(std::size(kKindFilterOptions));
  const auto& option =
      kKindFilterOptions[std::clamp(browser.kind_filter, 0, count - 1)];
  return {option.kind, option.palettes_only, browser.group_filter,
          browser.category_filter, browser.search};
}

void DrawKindFilter(CatalogTileBrowserState& browser) {
  const int count = static_cast<int>(std::size(kKindFilterOptions));
  browser.kind_filter = std::clamp(browser.kind_filter, 0, count - 1);
  const bool open = ImGui::BeginCombo(
      "Resource kind", kKindFilterOptions[browser.kind_filter].label);
  gui::AutoRegisterLastItem("combo", "Resource kind");
  if (!open)
    return;
  for (int i = 0; i < count; ++i)
    if (ImGui::Selectable(kKindFilterOptions[i].label,
                          browser.kind_filter == i))
      browser.kind_filter = i;
  ImGui::EndCombo();
}

ImU32 PackRgbaU32(int r, int g, int b, int a = 255) {
  return (static_cast<ImU32>(a & 0xFF) << IM_COL32_A_SHIFT) |
         (static_cast<ImU32>(b & 0xFF) << IM_COL32_B_SHIFT) |
         (static_cast<ImU32>(g & 0xFF) << IM_COL32_G_SHIFT) |
         (static_cast<ImU32>(r & 0xFF) << IM_COL32_R_SHIFT);
}

ImU32 Bgr555Color(uint16_t color) {
  return PackRgbaU32((color & 31) * 255 / 31, ((color >> 5) & 31) * 255 / 31,
                     ((color >> 10) & 31) * 255 / 31, 255);
}

void DrawPaletteSwatches(const std::vector<uint16_t>& palette,
                         bool show_hover_details) {
  if (palette.empty())
    return;
  ImGui::Text("Declared palette: %zu colors (BGR555)", palette.size());
  const float size = ImGui::GetFrameHeight();
  auto* draw = ImGui::GetWindowDrawList();
  const auto origin = ImGui::GetCursorScreenPos();
  for (size_t i = 0; i < palette.size(); ++i) {
    const ImVec2 a(origin.x + i * (size + 2), origin.y);
    draw->AddRectFilled(a, ImVec2(a.x + size, a.y + size),
                        Bgr555Color(palette[i]));
    if (i == 0)
      draw->AddLine(a, ImVec2(a.x + size, a.y + size),
                    ImGui::GetColorU32(gui::GetErrorColor()), 2.f);
  }
  ImGui::Dummy(ImVec2(palette.size() * (size + 2), size));
  if (ImGui::IsItemHovered() &&
      gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_details,
                                                      ImGui::GetIO().KeyAlt)) {
    const float mouse_x = ImGui::GetIO().MousePos.x - origin.x;
    const size_t hovered_idx =
        std::min(palette.size() - 1,
                 static_cast<size_t>(std::max(0.0f, mouse_x) / (size + 2)));
    ImGui::SetTooltip("Color %zu: BGR555 $%04X (ID 0 is transparent)",
                      hovered_idx, palette[hovered_idx]);
  }
}

void DrawProvenance(const CatalogSheetSource& source, bool show_hover_details,
                    const std::function<void(int)>& on_sheet_click = {}) {
  const auto field = [](const char* label, const std::string& value) {
    if (!value.empty())
      ImGui::TextWrapped("%s: %s", label, value.c_str());
  };
  const std::string depth_badge = std::to_string(source.bpp) + "bpp";
  gui::StatusBadge(depth_badge.c_str(), gui::ButtonType::Info);
  ImGui::SameLine();
  gui::StatusBadge(source.resources_bound ? "Resources bound" : "Unbound art",
                   source.resources_bound ? gui::ButtonType::Success
                                          : gui::ButtonType::Warning);
  if (!source.binary_path.empty()) {
    ImGui::SameLine();
    gui::StatusBadge("Planar verified", gui::ButtonType::Success);
  }
  if (!source.status.empty()) {
    ImGui::SameLine();
    const std::string lower_status = ToLowerAscii(source.status);
    gui::ButtonType badge_type = gui::ButtonType::Info;
    if (lower_status == "approved" || lower_status == "ready" ||
        lower_status == "done" || lower_status == "implemented") {
      badge_type = gui::ButtonType::Success;
    } else if (lower_status == "draft" || lower_status == "wip" ||
               lower_status == "staged" || lower_status == "proposed") {
      badge_type = gui::ButtonType::Warning;
    }
    gui::StatusBadge(source.status.c_str(), badge_type);
  }
  if (!source.symmetry_mode.empty()) {
    ImGui::SameLine();
    gui::StatusBadge(source.symmetry_mode.c_str(),
                     source.symmetry_mode == "full" ? gui::ButtonType::Info
                                                    : gui::ButtonType::Warning);
  }
  if (!source.alignment_note.empty()) {
    ImGui::SameLine();
    const std::string badge_text =
        source.alignment_note.size() <= 40
            ? source.alignment_note
            : source.alignment_note.substr(0, 37) + "...";
    gui::StatusBadge(badge_text.c_str(), gui::ButtonType::Success);
  }
  ImGui::TextWrapped("%s | %s | %s",
                     CatalogResourceKindName(source.resource_kind),
                     source.group.c_str(), source.category.c_str());
  ImGui::Text("Bit depth: %dbpp (%d color IDs)%s", source.bpp, 1 << source.bpp,
              source.resources_bound ? "" : " | unbound art");
  if (source.is_mcgfx_entry) {
    ImGui::Text("Source bbox: [%d, %d, %d, %d] | H-sym: %.3f | V-sym: %.3f",
                source.source_bbox.x, source.source_bbox.y,
                source.source_bbox.width, source.source_bbox.height,
                source.h_sym, source.v_sym);
    field("System", source.system);
    field("Alignment note", source.alignment_note);
    if (!source.alttp_target_classes.empty()) {
      std::string joined;
      for (size_t i = 0; i < source.alttp_target_classes.size(); ++i) {
        if (i > 0)
          joined += ", ";
        joined += source.alttp_target_classes[i];
      }
      field("Target classes", joined);
    }
  } else {
    field("Alignment note", source.alignment_note);
  }
  field("Material", source.material);
  field("Game", source.game);
  field("Credit", source.credit);
  field("Source SHA256", source.source_sha256);
  field("Source origin", source.source_origin);
  field("Source URL", source.source_url);
  field("Conversion", source.conversion);
  if (source.color_reduction)
    ImGui::TextWrapped(
        "Color reduction: source colors were reduced to fit this depth.");
  field("Notes", source.notes);
  field("Provenance", source.provenance_status);
  field("Identification", source.identification_confidence);
  field("Behavior", source.behavior_status);
  ImGui::TextWrapped("Source: %s", source.source_path.c_str());
  if (!source.binary_path.empty())
    ImGui::TextWrapped("Planar %dbpp page verified: %s", source.bpp,
                       source.binary_path.c_str());
  DrawPaletteSwatches(source.palette, show_hover_details);
  DrawAssociationLinkPills("cat_linked_maps", "Linked Maps", source.linked_maps,
                           AssociationLinkKind::kMap, "Jump to Overworld Map");
  DrawAssociationLinkPills("cat_linked_rooms", "Linked Rooms",
                           source.linked_rooms, AssociationLinkKind::kRoom,
                           "Jump to Dungeon Room");
  DrawAssociationLinkPills("cat_linked_sprites", "Linked Sprites",
                           source.linked_sprites, AssociationLinkKind::kSprite,
                           "Jump to Sprite Directory");
  DrawAssociationLinkPills("cat_linked_sheets", "Linked Sheets",
                           source.linked_sheets, AssociationLinkKind::kSheet,
                           "Jump to Graphics Sheet", on_sheet_click);
  DrawPlanningTargetPills("cat_planning_targets", "Planning Targets",
                          source.planning_targets);
}

bool DrawMetadataFilter(const char* label, std::string& selected,
                        const std::set<std::string>& values) {
  const bool open =
      ImGui::BeginCombo(label, selected.empty() ? "All" : selected.c_str());
  gui::AutoRegisterLastItem("combo", label);
  bool changed = false;
  if (open) {
    if (ImGui::Selectable("All", selected.empty())) {
      selected.clear();
      changed = true;
    }
    for (const auto& value : values) {
      if (ImGui::Selectable(value.c_str(), value == selected)) {
        selected = value;
        changed = true;
      }
    }
    ImGui::EndCombo();
  }
  return changed;
}
}  // namespace

CatalogTileBrowserState::~CatalogTileBrowserState() {
  gfx::Arena::Get().RetireBitmap(staged_bitmap);
}

void CancelCatalogArtPreview(CatalogTileBrowserState& browser) {
  browser.placement.reset();
  browser.object_pending.reset();
  browser.candidate_source_revision.reset();
  browser.candidate_source_id.clear();
  gfx::Arena::Get().RetireBitmap(browser.staged_bitmap);
}

absl::Status LoadCatalogTileBrowser(CatalogTileBrowserState& browser,
                                    const std::string& filename) {
  auto sources = LoadCatalogSheetSources(filename);
  if (!sources.ok()) {
    browser.status = "Catalog load failed; previous library retained: " +
                     std::string(sources.status().message());
    return sources.status();
  }
  std::vector<CatalogPreviewPalette> palettes;
  auto loaded_palettes = LoadCatalogPreviewPalettes(filename);
  if (loaded_palettes.ok())
    palettes = std::move(*loaded_palettes);
  browser.sources = std::move(*sources);
  browser.palettes = std::move(palettes);
  browser.path = browser.loaded_path = filename;
  browser.pending.reset();
  InvalidateCatalogArtPayloadCache();
  browser.palette =
      browser.sources.empty() || browser.sources[0].palette.empty() ? -1 : -3;
  ResetSourceSelection(browser, browser.sources.empty() ? -1 : 0);
  const size_t mcgfx_count =
      std::count_if(browser.sources.begin(), browser.sources.end(),
                    [](const auto& s) { return s.is_mcgfx_entry; });
  if (mcgfx_count > 0) {
    browser.status = "Loaded " + std::to_string(browser.sources.size()) +
                     " catalog entries (" + std::to_string(mcgfx_count) +
                     " MCGFX).";
  } else {
    browser.status = "Loaded " + std::to_string(browser.sources.size()) +
                     " verified source pages.";
  }
  if (!loaded_palettes.ok() && mcgfx_count == 0 &&
      std::none_of(browser.sources.begin(), browser.sources.end(),
                   [](const auto& source) { return !source.palette.empty(); }))
    browser.status += " Palette preview unavailable: " +
                      std::string(loaded_palettes.status().message());
  return absl::OkStatus();
}

namespace {
absl::Status ValidateCatalogArtPreviewInputs(
    CatalogTileBrowserState& browser, const GraphicsEditorState& destination,
    bool resolve_pattern) {
  if (!browser.object_pending)
    return absl::OkStatus();
  auto refuse = [&](const std::string& message) {
    CancelCatalogArtPreview(browser);
    return absl::FailedPreconditionError(message);
  };
  const auto& plan = *browser.object_pending;
  const auto* source = SelectedSource(browser);
  if (plan.owner != destination.game_data ||
      plan.source_context_revision != destination.source_context_revision ||
      !destination.source_context || !source ||
      source->id != browser.candidate_source_id ||
      !SameRect(browser.art_selection, browser.candidate_selection))
    return refuse("Source or destination context changed; try the art again.");
  const auto* store = ActiveSheetStore(destination);
  if (!store)
    return refuse("Destination graphics session is inactive.");
  for (const auto& [sheet, before] : plan.before_sheets) {
    const auto revision = plan.sheet_revisions.find(sheet);
    if (!store->HasSheet(sheet) || revision == plan.sheet_revisions.end() ||
        store->Revision(sheet) != revision->second)
      return refuse("Destination pixels changed; try the art again.");
    const auto current = store->Sheet(sheet);
    if (current.size() != before.size() ||
        !std::equal(current.begin(), current.end(), before.begin()))
      return refuse("Destination pixels changed; try the art again.");
  }
  const auto& context = *destination.source_context;
  if (!plan.source || !context.resolve_live_source)
    return refuse("Selected object cannot resolve its live source.");
  // A room-aware source trace replays the preceding object stream. Keep that
  // work at Try/Apply boundaries when the source supplies a semantic stamp.
  // Callers without a stamp retain full validation on each draw.
  if (resolve_pattern || !context.preview_revision) {
    GraphicsEditContext fresh;
    const auto resolved = context.resolve_live_source(fresh);
    if (!resolved.ok() || !SameSourcePattern(*plan.source, fresh))
      return refuse("Selected object pattern changed; try the art again.");
  }
  if (context.preview_revision) {
    const auto revision = context.preview_revision();
    if (!revision.ok() || !browser.candidate_source_revision ||
        *revision != *browser.candidate_source_revision)
      return refuse("Selected object preview changed; try the art again.");
  } else if (browser.candidate_source_revision) {
    return refuse("Selected object preview context changed.");
  }
  return absl::OkStatus();
}
}  // namespace

void RequestCatalogTileBrowserFocus(
    const CatalogTileBrowserFocusRequest& request) {
  std::lock_guard<std::mutex> lock(FocusRequestMutex());
  PendingFocusRequest() = request;
}

std::optional<CatalogTileBrowserFocusRequest>
ConsumeCatalogTileBrowserFocusRequest() {
  std::lock_guard<std::mutex> lock(FocusRequestMutex());
  auto pending = std::move(PendingFocusRequest());
  PendingFocusRequest().reset();
  return pending;
}

void ClearCatalogTileBrowserFocusRequest() {
  std::lock_guard<std::mutex> lock(FocusRequestMutex());
  PendingFocusRequest().reset();
}

int CatalogKindFilterIndexFor(std::optional<CatalogResourceKind> kind,
                              bool palettes_only) {
  const int count = static_cast<int>(std::size(kKindFilterOptions));
  for (int i = 0; i < count; ++i) {
    if (kKindFilterOptions[i].palettes_only == palettes_only &&
        kKindFilterOptions[i].kind == kind) {
      return i;
    }
  }
  return 0;
}

bool HasActiveCatalogFilters(const CatalogTileBrowserState& browser) {
  return !browser.search.empty() || browser.kind_filter != 0 ||
         !browser.group_filter.empty() || !browser.category_filter.empty();
}

void ClearCatalogFilters(CatalogTileBrowserState& browser) {
  browser.search.clear();
  browser.kind_filter = 0;
  browser.group_filter.clear();
  browser.category_filter.clear();
}

int FindCatalogSourceMatchIndex(const std::vector<CatalogSheetSource>& sources,
                                const std::string& query) {
  const std::string needle = ToLowerAscii(query);
  if (needle.empty())
    return -1;
  int fallback_exact = -1;
  for (size_t i = 0; i < sources.size(); ++i) {
    const auto& s = sources[i];
    const bool exact =
        ToLowerAscii(s.asset_id) == needle || ToLowerAscii(s.id) == needle ||
        ToLowerAscii(s.name) == needle || ToLowerAscii(s.title) == needle;
    if (!exact)
      continue;
    if (s.page == 0)
      return static_cast<int>(i);
    if (fallback_exact < 0)
      fallback_exact = static_cast<int>(i);
  }
  if (fallback_exact >= 0)
    return fallback_exact;

  int fallback_sub = -1;
  for (size_t i = 0; i < sources.size(); ++i) {
    const auto& s = sources[i];
    const bool sub = Matches(s.asset_id, needle) || Matches(s.id, needle) ||
                     Matches(s.name, needle) || Matches(s.title, needle);
    if (!sub)
      continue;
    if (s.page == 0)
      return static_cast<int>(i);
    if (fallback_sub < 0)
      fallback_sub = static_cast<int>(i);
  }
  return fallback_sub;
}

absl::Status ValidateCatalogArtPreview(CatalogTileBrowserState& browser,
                                       const GraphicsEditorState& destination) {
  return ValidateCatalogArtPreviewInputs(browser, destination, true);
}

absl::Status TryCatalogArtOnObject(CatalogTileBrowserState& browser,
                                   GraphicsEditorState& destination) {
  CancelCatalogArtPreview(browser);
  RETURN_IF_ERROR(EnsureAssetPreview(browser));
  if (!destination.source_context ||
      !destination.source_context->render_staged_preview)
    return absl::FailedPreconditionError(
        "Open an object's graphics source to preview imported art.");
  ASSIGN_OR_RETURN(
      auto plan, PlanCatalogObjectTransfer(destination, *browser.asset_preview,
                                           browser.art_selection));
  auto overrides = plan.before_sheets;
  for (const auto& diff : plan.sheets) {
    auto& pixels = overrides.at(diff.sheet);
    for (size_t i = 0; i < diff.offsets.size(); ++i)
      pixels.at(diff.offsets[i]) = diff.after.at(i);
  }
  ASSIGN_OR_RETURN(
      auto image, destination.source_context->render_staged_preview(overrides));
  const bool indexed =
      image.format == usage_preview::PreviewImage::Format::kIndexed;
  if (image.width <= 0 || image.height <= 0 || image.width > 1024 ||
      image.height > 1024 ||
      image.pixels.size() !=
          static_cast<size_t>(image.width) * image.height * (indexed ? 1 : 4))
    return absl::InvalidArgumentError(
        "Detached object renderer returned invalid image dimensions.");
  if (!destination.source_context ||
      destination.source_context->owner != plan.owner ||
      destination.source_context_revision != plan.source_context_revision)
    return absl::FailedPreconditionError(
        "Selected object context changed during preview.");
  std::optional<uint64_t> revision;
  if (destination.source_context->preview_revision) {
    ASSIGN_OR_RETURN(revision, destination.source_context->preview_revision());
  }
  browser.staged_bitmap.Create(image.width, image.height, indexed ? 8 : 32,
                               image.pixels);
  if (indexed) {
    std::vector<SDL_Color> colors(image.colors.begin(), image.colors.end());
    if (image.index0_transparent)
      colors[0].a = 0;
    browser.staged_bitmap.SetPalette(colors);
  }
  browser.staged_bitmap.metadata().purpose =
      gfx::Bitmap::BitmapPurpose::kPreview;
  gfx::Arena::Get().QueueTextureCommand(gfx::Arena::TextureCommandType::CREATE,
                                        &browser.staged_bitmap);
  browser.candidate_source_revision = revision;
  browser.candidate_source_id = SelectedSource(browser)->id;
  browser.candidate_selection = browser.art_selection;
  browser.object_pending = std::move(plan);
  browser.destination_owner = destination.game_data;
  browser.destination_sheet = destination.current_sheet_id;
  return ValidateCatalogArtPreview(browser, destination);
}

absl::Status ApplyCatalogArtToObject(CatalogTileBrowserState& browser,
                                     GraphicsEditorState& destination,
                                     UndoManager& history) {
  RETURN_IF_ERROR(ValidateCatalogArtPreview(browser, destination));
  if (!browser.object_pending)
    return absl::FailedPreconditionError("Try the art before applying it.");
  RETURN_IF_ERROR(
      ApplyPixelIndexPlan(destination, history, *browser.object_pending));
  CancelCatalogArtPreview(browser);
  return absl::OkStatus();
}

void DrawCatalogTileBrowser(CatalogTileBrowserState& browser,
                            GraphicsEditorState& destination,
                            UndoManager* undo_manager,
                            const std::string& destination_usage) {
  gui::AutoWidgetScope widgets("Graphics/Catalog");
  if (!browser.default_attempted) {
    browser.default_attempted = true;
    if (browser.sources.empty() && browser.path.empty()) {
      bool loaded_project = false;
      if (!browser.project_art_catalog_path.empty()) {
        const auto status =
            LoadCatalogTileBrowser(browser, browser.project_art_catalog_path);
        if (status.ok()) {
          browser.path = browser.project_art_catalog_path;
          loaded_project = true;
        }
      }
      if (!loaded_project) {
        const auto bundled =
            AssetLoader::FindAssetFile("graphics/catalog/minish/catalog.json");
        if (bundled.ok()) {
          (void)LoadCatalogTileBrowser(browser, bundled->string());
        } else if (browser.status.empty()) {
          browser.status =
              "Bundled art catalog is unavailable; open a catalog JSON.";
        }
      }
    }
  }
  if (const auto focus = ConsumeCatalogTileBrowserFocusRequest()) {
    if (!focus->catalog_path.empty() &&
        focus->catalog_path != browser.loaded_path) {
      browser.path = focus->catalog_path;
      (void)LoadCatalogTileBrowser(browser, focus->catalog_path);
    }
    browser.search = focus->search;
    browser.kind_filter =
        CatalogKindFilterIndexFor(focus->kind, focus->palettes_only);
    browser.group_filter.clear();
    browser.category_filter.clear();
    if (!focus->asset_id_or_name.empty()) {
      const int idx =
          FindCatalogSourceMatchIndex(browser.sources, focus->asset_id_or_name);
      if (idx >= 0) {
        ResetSourceSelection(browser, idx);
        browser.palette = browser.sources[idx].palette.empty() ? -1 : -3;
      }
    }
  }
  if (browser.destination_owner != destination.game_data ||
      browser.destination_sheet != destination.current_sheet_id) {
    browser.pending.reset();
    CancelCatalogArtPreview(browser);
    browser.destination_owner = destination.game_data;
    browser.destination_sheet = destination.current_sheet_id;
  }
  const auto valid_candidate =
      ValidateCatalogArtPreviewInputs(browser, destination, false);
  if (!valid_candidate.ok())
    browser.status = std::string(valid_candidate.message());
  ImGui::TextWrapped(
      "Browse complete art assets or source sheets. Try an art rectangle on "
      "the "
      "selected object's existing graphics before applying pixel changes.");
  ImGui::TextDisabled("Catalog JSON");
  ImGui::SetNextItemWidth(-FLT_MIN);
  if (ImGui::InputTextWithHint("##CatalogJsonPath", "references.catalog.json",
                               &browser.path))
    browser.pending.reset();
  gui::AutoRegisterLastItem("input", "Catalog JSON");

  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const auto same_line_if_fits = [&](const char* label) {
    const float button_w =
        ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
            button_w <=
        row_right) {
      ImGui::SameLine();
    }
  };

  if (gui::AutoButton("Browse catalog")) {
    util::FileDialogOptions options;
    options.filters.push_back({"Graphics catalog", "json"});
    const auto path = util::FileDialogWrapper::ShowOpenFileDialog(options);
    if (!path.empty()) {
      browser.path = path;
      browser.pending.reset();
    }
  }
  same_line_if_fits("Load catalog");
  if (gui::AutoButton("Load catalog"))
    (void)LoadCatalogTileBrowser(browser, browser.path);
  if (!browser.project_art_catalog_path.empty()) {
    same_line_if_fits("Project catalog");
    if (gui::AutoButton("Project catalog")) {
      browser.path = browser.project_art_catalog_path;
      (void)LoadCatalogTileBrowser(browser, browser.path);
    }
    if (const auto bundled =
            AssetLoader::FindAssetFile("graphics/catalog/minish/catalog.json");
        bundled.ok()) {
      same_line_if_fits("Bundled Minish");
      if (gui::AutoButton("Bundled Minish")) {
        browser.path = bundled->string();
        (void)LoadCatalogTileBrowser(browser, browser.path);
      }
    }
  }
  if (!browser.status.empty())
    ImGui::TextWrapped("%s", browser.status.c_str());
  if (browser.sources.empty()) {
    gui::DrawEmptyState(
        {ICON_MD_COLLECTIONS_BOOKMARK, "No graphics catalog loaded",
         "Browse or load a references.catalog.json library to preview and "
         "stage tile transfers.",
         nullptr, nullptr, true});
    return;
  }
  ImGui::TextWrapped("Loaded source: %s", browser.loaded_path.c_str());
  const float clear_search_reserve =
      browser.search.empty()
          ? 0.0f
          : (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x);
  ImGui::SetNextItemWidth(
      std::max(ImGui::GetFontSize() * 8.0f,
               ImGui::GetContentRegionAvail().x - clear_search_reserve));
  ImGui::InputTextWithHint("##FilterSources",
                           "Search game, object or source (e.g. Minish pillar)",
                           &browser.search);
  gui::AutoRegisterLastItem("input", "Filter sources");
  if ((ImGui::IsItemActive() || ImGui::IsItemDeactivated()) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape) && !browser.search.empty()) {
    browser.search.clear();
  }
  if (!browser.search.empty()) {
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_CLOSE "##ClearCatalogSearch")) {
      browser.search.clear();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
      ImGui::SetTooltip("Clear search (Esc)");
    }
  }
  std::set<std::string> groups, categories;
  size_t total_assets = 0;
  for (const auto& source : browser.sources) {
    if (source.page == 0)
      ++total_assets;
    if (!source.group.empty())
      groups.insert(source.group);
    if (!source.category.empty())
      categories.insert(source.category);
  }
  DrawKindFilter(browser);
  DrawMetadataFilter("Group", browser.group_filter, groups);
  DrawMetadataFilter("Category", browser.category_filter, categories);
  const auto filter = BrowserFilter(browser);
  const core::CatalogSearch search(filter.search);
  std::vector<size_t> matching_indices;
  matching_indices.reserve(total_assets);
  for (size_t i = 0; i < browser.sources.size(); ++i) {
    const auto& source = browser.sources[i];
    if (source.page == 0 && CatalogSourceMatches(source, filter, search))
      matching_indices.push_back(i);
  }
  const bool has_active_filter = HasActiveCatalogFilters(browser);
  const auto clear_filters = [&]() {
    ClearCatalogFilters(browser);
  };
  gui::AutoCheckbox("Hover details (Alt)", &browser.show_hover_details_);
  ImGui::SameLine();
  {
    gui::ScopedTabularFont tabular;
    ImGui::TextDisabled("%zu / %zu", matching_indices.size(), total_assets);
  }
  if (has_active_filter) {
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_CLEAR "##ClearCatalogFilters")) {
      clear_filters();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
      ImGui::SetTooltip("Clear all catalog filters");
    }
  }
  if (matching_indices.empty()) {
    gui::DrawEmptyState({ICON_MD_FILTER_ALT_OFF, "No matching catalog entries",
                         "No sheets or assets match the current filter.",
                         "Clear filter", clear_filters, true});
  } else if (ImGui::BeginListBox(
                 "##CatalogSources",
                 ImVec2(-1, ImGui::GetTextLineHeightWithSpacing() * 7.5f))) {
    const auto* current_source = SelectedSource(browser);
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(matching_indices.size()));
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const size_t i = matching_indices[static_cast<size_t>(row)];
        const auto& source = browser.sources[i];
        gui::IdScope source_id(static_cast<int>(i));
        const bool selected =
            current_source &&
            (source.asset_id.empty()
                 ? current_source->id == source.id
                 : current_source->asset_id == source.asset_id);
        const auto& name = source.name.empty() ? source.title : source.name;
        const auto label =
            filter.palettes_only
                ? name + " palette (" + std::to_string(source.palette.size()) +
                      " colors)"
            : source.is_mcgfx_entry
                ? name + " [" +
                      (source.category.empty() ? "mcgfx" : source.category) +
                      ", " + std::to_string(source.pixel_width) + "x" +
                      std::to_string(source.pixel_height) + "]"
                : name + " (" + std::to_string(source.bpp) + "bpp)";
        if (ImGui::Selectable(label.c_str(), selected)) {
          ResetSourceSelection(browser, static_cast<int>(i));
          browser.palette = source.palette.empty() ? -1 : -3;
        }
        gui::AutoRegisterLastItem("selectable", name);
      }
    }
    ImGui::EndListBox();
  }
  if (!SelectedSource(browser))
    return;
  const auto assembled = EnsureAssetPreview(browser);
  if (!assembled.ok()) {
    ImGui::TextWrapped("Asset preview unavailable: %s",
                       std::string(assembled.message()).c_str());
    return;
  }
  Colors colors;
  for (int i = 0; i < 16; ++i) {
    const int level =
        std::min(255, i * 255 / ((1 << browser.asset_preview->bpp) - 1));
    colors[i] = PackRgbaU32(level, level, level, 255);
  }
  if (browser.palette >= int(browser.palettes.size()))
    browser.palette = -3;
  const bool source_colors_available = !browser.asset_preview->palette.empty();
  const bool eight_color_preview = browser.asset_preview->bpp <= 3;
  if ((browser.palette == -3 && !source_colors_available) ||
      (!eight_color_preview && (browser.palette == -2 || browser.palette >= 0)))
    browser.palette = source_colors_available ? -3 : -1;
  ImGui::InputTextWithHint("Filter palettes", "ROM, walls, sprites, overworld",
                           &browser.palette_search);
  gui::AutoRegisterLastItem("input", "Filter palettes");
  if ((ImGui::IsItemActive() || ImGui::IsItemDeactivated()) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape) && !browser.palette_search.empty()) {
    browser.palette_search.clear();
  }
  if (!browser.palette_search.empty()) {
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_CLOSE "##ClearPaletteFilter")) {
      browser.palette_search.clear();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
      ImGui::SetTooltip("Clear palette filter (Esc)");
    }
  }
  const char* palette_label =
      browser.palette == -3   ? "Source asset palette"
      : browser.palette == -1 ? "Grayscale"
      : browser.palette == -2 ? "Destination palette"
                              : browser.palettes[browser.palette].label.c_str();
  const bool palette_open = ImGui::BeginCombo("Preview colors", palette_label);
  gui::AutoRegisterLastItem("combo", "Preview colors");
  if (palette_open) {
    {
      gui::DisabledScope source_disabled(!source_colors_available);
      if (ImGui::Selectable("Source asset palette", browser.palette == -3))
        browser.palette = -3;
    }
    if (ImGui::Selectable("Grayscale", browser.palette == -1))
      browser.palette = -1;
    {
      gui::DisabledScope preview_disabled(!eight_color_preview);
      if (ImGui::Selectable("Destination palette", browser.palette == -2))
        browser.palette = -2;
      for (size_t i = 0; i < browser.palettes.size(); ++i) {
        if (!Matches(browser.palettes[i].label + " " +
                         browser.palettes[i].source_path,
                     browser.palette_search))
          continue;
        gui::IdScope palette_id(static_cast<int>(i));
        if (ImGui::Selectable(browser.palettes[i].label.c_str(),
                              browser.palette == int(i)))
          browser.palette = static_cast<int>(i);
      }
    }
    ImGui::EndCombo();
  }
  if (!eight_color_preview)
    ImGui::TextWrapped(
        "This 4bpp asset uses source colors or grayscale. Destination and "
        "catalog preview palettes contain only 8 colors.");
  if (browser.palette == -3 && browser.asset_preview) {
    for (size_t i = 0;
         i < browser.asset_preview->palette.size() && i < colors.size(); ++i) {
      colors[i] = Bgr555Color(browser.asset_preview->palette[i]);
    }
  }
  if (browser.palette >= 0) {
    const auto& palette = browser.palettes[browser.palette];
    ImGui::TextWrapped("Palette source: %s", palette.source_path.c_str());
    for (int i = 0; i < 8; ++i)
      colors[i] = PackRgbaU32(palette.colors[i][0], palette.colors[i][1],
                              palette.colors[i][2], 255);
  }
  ImGui::TextUnformatted("Destination sheet colors");
  DrawGraphicsPreviewPaletteSelector(destination);
  Colors destination_colors = colors;
  bool destination_colors_available = false;
  if (destination.game_data) {
    if (const auto* choice =
            destination.PreviewPalette(destination.current_sheet_id)) {
      const auto resolved =
          ResolveGraphicsPreviewPalette(*destination.game_data, *choice);
      if (resolved.ok()) {
        for (int i = 0; i < 8; ++i) {
          const auto rgb = resolved->colors[i].rgb();
          destination_colors[i] =
              PackRgbaU32(int(rgb.x), int(rgb.y), int(rgb.z), 255);
        }
        destination_colors_available = true;
      }
    } else {
      const auto sheet = destination.current_sheet_id;
      const auto* loaded =
          sheet < destination.game_data->gfx_bitmaps.size()
              ? platform::GetSurfacePalette(
                    destination.game_data->gfx_bitmaps[sheet].surface())
              : nullptr;
      if (loaded && loaded->ncolors >= 8) {
        for (int i = 0; i < 8; ++i) {
          const auto color = loaded->colors[i];
          destination_colors[i] = PackRgbaU32(color.r, color.g, color.b, 255);
        }
        destination_colors_available = true;
      }
    }
  }
  if (!destination_colors_available) {
    ImGui::TextWrapped(
        "Destination colors unavailable; select a loaded sheet "
        "or a destination preview palette.");
    browser.pending.reset();
  }
  if (browser.palette == -2 && destination_colors_available)
    colors = destination_colors;
  ImGui::TextWrapped(
      "Preview colors only. Paste preserves pixel indices and "
      "does not replace destination palette colors.");
  const auto& source = browser.sources[browser.source];
  const auto on_sheet_click = [&destination](int sheet_id) {
    if (destination.game_data && sheet_id >= 0 &&
        sheet_id < static_cast<int>(gfx::kGraphicsSheetCapacity) &&
        destination.game_data->sheet_store.HasSheet(sheet_id) &&
        destination.game_data->gfx_bitmaps[sheet_id].is_active()) {
      const uint16_t sid = static_cast<uint16_t>(sheet_id);
      destination.SelectSheet(sid);
      destination.requested_sheet_tab = sid;
      return;
    }
    PublishAssociationJump(AssociationLinkKind::kSheet, sheet_id);
  };
  DrawProvenance(source, browser.show_hover_details_, on_sheet_click);
  const auto rom_sheet_depth = ValidateCatalogSourceForRomSheet(source);
  if (rom_sheet_depth.ok())
    ImGui::TextWrapped(
        "Apply replaces the existing source tiles. Objects sharing those "
        "tiles will also show the new artwork.");
  else
    ImGui::TextWrapped("%s", std::string(rom_sheet_depth.message()).c_str());
  DrawLogicalAsset(browser, colors);
  if (destination_colors_available) {
    DrawPlacementReview(browser, destination, destination_colors,
                        destination_usage, undo_manager);
  }
  if (destination.source_context) {
    const auto& context = *destination.source_context;
    ImGui::TextWrapped("Selected object: %s", context.label.c_str());
    {
      gui::ScopedTabularFont tabular;
      ImGui::Text("Target pattern: %d x %d pixels; %zu source targets",
                  context.pattern_width, context.pattern_height,
                  context.targets.size());
    }
  } else {
    ImGui::TextWrapped(
        "Open an object's graphics source to try this art on its existing "
        "pattern.");
  }
  {
    const bool try_is_disabled =
        !rom_sheet_depth.ok() || !destination.source_context ||
        !destination.source_context->render_staged_preview;
    {
      gui::DisabledScope try_disabled(try_is_disabled);
      if (gui::AutoButton("Try on selected object")) {
        const auto status = TryCatalogArtOnObject(browser, destination);
        browser.status =
            status.ok()
                ? "Detached candidate ready. Apply changes pixel indices only."
                : std::string(status.message());
      }
    }
    if (try_is_disabled &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (!rom_sheet_depth.ok()) {
        ImGui::SetTooltip("%s", std::string(rom_sheet_depth.message()).c_str());
      } else if (!destination.source_context) {
        ImGui::SetTooltip("Open an object's graphics source first.");
      } else {
        ImGui::SetTooltip(
            "Current object context does not support staged previews.");
      }
    }
  }
  if (browser.object_pending) {
    DrawStagedPreview(browser);
    {
      const bool apply_is_disabled =
          !undo_manager || destination.selection.is_floating;
      {
        gui::DisabledScope apply_disabled(apply_is_disabled);
        if (gui::AutoButton("Apply imported art")) {
          const bool changed = !browser.object_pending->sheets.empty();
          const auto status =
              ApplyCatalogArtToObject(browser, destination, *undo_manager);
          browser.status =
              !status.ok() ? std::string(status.message())
              : changed    ? "Applied imported art. Undo restores prior pixels."
                           : "No pixels changed; no Undo step was added.";
        }
      }
      if (apply_is_disabled &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s",
            destination.selection.is_floating
                ? "Commit or cancel the floating pixel selection before "
                  "applying."
                : "Undo history is unavailable for applying imported art.");
      }
    }
    ImGui::SameLine();
    if (gui::AutoButton("Cancel imported art")) {
      CancelCatalogArtPreview(browser);
      browser.status =
          "Detached candidate canceled; destination pixels were unchanged.";
    }
  }
  if (!destination_colors_available)
    return;
  if (source.is_mcgfx_entry || source.indexed_pixels.size() != 4096) {
    ImGui::TextDisabled(
        "Page-local tile copy applies to 128x32 sheets; drag crop or use "
        "Image Import for MCGFX entries.");
    return;
  }
  const bool show_page_copy = ImGui::CollapsingHeader(
      "Page-local tile copy", source.source_kind == "indexed-png"
                                  ? ImGuiTreeNodeFlags_None
                                  : ImGuiTreeNodeFlags_DefaultOpen);
  gui::AutoRegisterLastItem("header", "Page-local tile copy");
  if (!show_page_copy)
    return;
  if (source.page_count > 1) {
    const bool open = ImGui::BeginCombo("Source page", source.title.c_str());
    gui::AutoRegisterLastItem("combo", "Source page");
    if (open) {
      for (size_t i = 0; i < browser.sources.size(); ++i) {
        const auto& page = browser.sources[i];
        if (page.asset_id == source.asset_id &&
            ImGui::Selectable(page.title.c_str(), browser.source == int(i)))
          ResetSourceSelection(browser, static_cast<int>(i));
      }
      ImGui::EndCombo();
    }
  }
  {
    gui::ScopedTabularFont tabular;
    ImGui::Text("Page %d/%d: %dbpp, %d bytes planar", source.page + 1,
                source.page_count, source.bpp, 64 * 8 * source.bpp);
  }
  ImGui::TextUnformatted(
      "Click tiles, drag a rectangle, or Shift-click a range.");
  int hovered_source = -1;
  const int clicked = DrawSheet(
      "##CatalogSourcePixels", SelectedSource(browser)->indexed_pixels, colors,
      browser.selected, &hovered_source, browser.show_hover_details_);
  if (clicked >= 0) {
    browser.drag_start = clicked;
    if (ImGui::GetIO().KeyShift && browser.last_source_tile >= 0) {
      for (int i = std::min(clicked, browser.last_source_tile);
           i <= std::max(clicked, browser.last_source_tile); ++i)
        browser.selected.insert(i);
    } else if (!browser.selected.erase(clicked)) {
      browser.selected.insert(clicked);
    }
    browser.last_source_tile = clicked;
    browser.pending.reset();
  }
  if (browser.drag_start >= 0 && hovered_source >= 0 &&
      ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
    std::set<int> rectangle;
    const int x0 = std::min(browser.drag_start % 16, hovered_source % 16);
    const int x1 = std::max(browser.drag_start % 16, hovered_source % 16);
    const int y0 = std::min(browser.drag_start / 16, hovered_source / 16);
    const int y1 = std::max(browser.drag_start / 16, hovered_source / 16);
    for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x)
        rectangle.insert(y * 16 + x);
    if (rectangle != browser.selected) {
      browser.selected = std::move(rectangle);
      browser.pending.reset();
    }
  }
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
    browser.drag_start = -1;
  if (gui::AutoCheckbox("Keep source tile layout", &browser.preserve_layout))
    browser.pending.reset();
  if (gui::AutoButton("Select whole sheet")) {
    for (int i = 0; i < 64; ++i)
      browser.selected.insert(i);
    browser.pending.reset();
  }
  ImGui::SameLine();
  if (gui::AutoButton("Clear selection")) {
    browser.selected.clear();
    browser.pending.reset();
  }
  if (!browser.selected.empty() && source.page_count == 1) {
    int min_tx = 15, min_ty = 3, max_tx = 0, max_ty = 0;
    for (int tile : browser.selected) {
      min_tx = std::min(min_tx, tile % 16);
      max_tx = std::max(max_tx, tile % 16);
      min_ty = std::min(min_ty, tile / 16);
      max_ty = std::max(max_ty, tile / 16);
    }
    const int drag_w = (max_tx - min_tx + 1) * 8;
    const int drag_h = (max_ty - min_ty + 1) * 8;
    const std::string source_key =
        source.asset_id.empty() ? source.id : source.asset_id;
    ImGui::SameLine();
    ImGui::Button(absl::StrFormat(ICON_MD_DRAG_INDICATOR " Drag %dx%d Tiles",
                                  drag_w, drag_h)
                      .c_str());
    gui::BeginCatalogArtDragSource(
        browser.loaded_path.c_str(), source_key.c_str(), min_tx * 8, min_ty * 8,
        drag_w, drag_h, source.bpp, &browser, source.title.c_str());
  }
  if (gui::AutoInputInt("First destination tile",
                        &browser.first_destination_tile)) {
    browser.first_destination_tile =
        std::clamp(browser.first_destination_tile, 0, 63);
    browser.pending.reset();
  }
  const auto* store = ActiveSheetStore(destination);
  if (!store || !store->HasSheet(destination.current_sheet_id)) {
    ImGui::TextWrapped(
        "Select a loaded destination sheet in this ROM session.");
    browser.pending.reset();
    return;
  }
  const auto current = store->Sheet(destination.current_sheet_id);
  const std::vector<uint8_t> before(current.begin(), current.end());
  {
    gui::ScopedTabularFont tabular;
    ImGui::Text("Destination sheet $%02X — click its first tile",
                destination.current_sheet_id);
  }
  std::set<int> target_tiles;
  if (!browser.selected.empty()) {
    int min_x = 15, min_y = 3;
    for (int tile : browser.selected) {
      min_x = std::min(min_x, tile % 16);
      min_y = std::min(min_y, tile / 16);
    }
    int i = 0;
    for (int tile : browser.selected) {
      const int offset = browser.preserve_layout
                             ? (tile / 16 - min_y) * 16 + tile % 16 - min_x
                             : i;
      const int target = browser.first_destination_tile + offset;
      if (target < 64 &&
          (!browser.preserve_layout ||
           browser.first_destination_tile % 16 + tile % 16 - min_x < 16))
        target_tiles.insert(target);
      ++i;
    }
  }
  const int target =
      DrawSheet("##CatalogDestinationPixels", before, destination_colors,
                target_tiles, nullptr, browser.show_hover_details_);
  if (target >= 0) {
    browser.first_destination_tile = target;
    browser.pending.reset();
  }
  if (!destination_usage.empty())
    ImGui::TextWrapped("Used by: %s", destination_usage.c_str());
  {
    gui::ScopedTabularFont tabular;
    ImGui::Text("%zu selected tiles; %s", browser.selected.size(),
                browser.preserve_layout ? "source layout preserved"
                                        : "packed in row-major order");
  }
  {
    const bool preview_is_disabled =
        !rom_sheet_depth.ok() || browser.selected.empty() || !undo_manager ||
        destination.selection.is_floating;
    {
      gui::DisabledScope preview_disabled(preview_is_disabled);
      if (gui::AutoButton("Preview tile copy")) {
        const std::vector<int> selected(browser.selected.begin(),
                                        browser.selected.end());
        auto plan = PreviewCatalogTileTransfer(
            destination.current_sheet_id, before,
            SelectedSource(browser)->indexed_pixels, selected,
            browser.first_destination_tile, browser.preserve_layout);
        browser.pending.reset();
        if (!plan.ok())
          browser.status = std::string(plan.status().message());
        else {
          plan->destination_owner = destination.game_data;
          plan->destination_revision =
              store->Revision(destination.current_sheet_id);
          browser.pending = std::move(*plan);
          browser.status = "Ready to apply one undoable tile copy.";
        }
      }
    }
    if (preview_is_disabled &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (!rom_sheet_depth.ok()) {
        ImGui::SetTooltip("%s", std::string(rom_sheet_depth.message()).c_str());
      } else if (browser.selected.empty()) {
        ImGui::SetTooltip("Select one or more source tiles first.");
      } else if (destination.selection.is_floating) {
        ImGui::SetTooltip(
            "Commit or cancel the floating pixel selection before copying.");
      } else {
        ImGui::SetTooltip("Undo history is unavailable for tile copy.");
      }
    }
  }
  if (browser.pending) {
    if (browser.pending->destination_revision !=
            store->Revision(destination.current_sheet_id) ||
        browser.pending->before_pixels != before) {
      browser.pending.reset();
      browser.status = "Destination changed; preview the copy again.";
      return;
    }
    {
      gui::ScopedTabularFont tabular;
      ImGui::Text("After copy: %zu changed tiles",
                  browser.pending->changed_tiles.size());
    }
    DrawSheet("##CatalogAfterPixels", browser.pending->after_pixels,
              destination_colors, target_tiles, nullptr,
              browser.show_hover_details_);
    if (gui::AutoButton("Apply tile copy")) {
      const auto result =
          ApplyCatalogTileTransfer(*browser.pending, destination, undo_manager);
      browser.status = !result.ok() ? std::string(result.message())
                       : browser.pending->changed_tiles.empty()
                           ? "No pixels changed; no undo step was added."
                           : "Copied tiles. Undo restores prior pixels.";
      browser.pending.reset();
    }
    ImGui::SameLine();
    if (gui::AutoButton("Cancel copy"))
      browser.pending.reset();
  }
}

absl::StatusOr<CatalogAssetPreview> ResolveCatalogArtPayload(
    const gui::CatalogArtDragPayload& payload) {
  if (payload.source_id[0] == '\0') {
    return absl::InvalidArgumentError("Catalog art payload missing source ID");
  }
  if (payload.catalog_path[0] == '\0') {
    return absl::FailedPreconditionError(
        "Load a catalog JSON file before dragging catalog art");
  }

  std::error_code ec;
  const auto ftime = std::filesystem::last_write_time(payload.catalog_path, ec);
  const int64_t mtime = ec ? 0 : ftime.time_since_epoch().count();

  std::vector<CatalogSheetSource> sources;
  {
    std::lock_guard<std::mutex> lock(PayloadCacheMutex());
    auto& cache = SharedPayloadCache();
    if (cache.path == payload.catalog_path && cache.mtime == mtime &&
        !cache.sources.empty()) {
      sources = cache.sources;
    }
  }
  if (sources.empty()) {
    ASSIGN_OR_RETURN(sources, LoadCatalogSheetSources(payload.catalog_path));
    std::lock_guard<std::mutex> lock(PayloadCacheMutex());
    auto& cache = SharedPayloadCache();
    cache.path = payload.catalog_path;
    cache.mtime = mtime;
    cache.sources = sources;
  }
  return AssembleCatalogAsset(sources, payload.source_id);
}

}  // namespace yaze::editor
