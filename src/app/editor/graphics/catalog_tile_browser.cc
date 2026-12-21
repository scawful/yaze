#include "app/editor/graphics/catalog_tile_browser.h"

#include "app/editor/graphics/catalog_drag_crop.h"
#include "app/editor/graphics/painter_catalogs.h"
#include "app/editor/graphics/painter_sheet_study.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_association_links.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/palette_controls_panel.h"
#include "app/editor/graphics/surface_tile_users.h"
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
  struct OpenShelf {
    uint64_t generation;
    ImGuiContext* context;
    std::string path;
    std::string canonical;
  };
  uint64_t generation = 0;
  std::map<const CatalogTileBrowserState*, OpenShelf> loaded_browsers;
  std::string path;
  int64_t mtime = 0;
  std::vector<CatalogSheetSource> sources;
};

PayloadCacheState& SharedPayloadCache() {
  static auto* state = new PayloadCacheState();
  return *state;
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
  browser.art_right_drag_x = browser.art_right_drag_y = -1;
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
  browser.art_drag_x = browser.art_drag_y = -1;
  browser.art_right_drag_x = browser.art_right_drag_y = -1;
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
  for (size_t i = 0; i < a.targets.size(); ++i) {
    const auto& old = a.targets[i];
    const auto& now = b.targets[i];
    if (old.sheet_id != now.sheet_id || old.tile_index != now.tile_index ||
        old.is_4bpp_preview != now.is_4bpp_preview ||
        (old.is_4bpp_preview &&
         (old.preview_character_id != now.preview_character_id ||
          old.preview_pixels != now.preview_pixels)) ||
        old.palette != now.palette ||
        old.writable_palette.has_value() != now.writable_palette.has_value())
      return false;
    for (size_t j = 0; j < old.palette.size(); ++j)
      if (old.palette[j].is_transparent() != now.palette[j].is_transparent())
        return false;
    if (old.writable_palette) {
      const auto& x = *old.writable_palette;
      const auto& y = *now.writable_palette;
      if (x.owner != y.owner || x.row != y.row ||
          x.half_offset != y.half_offset || x.colors != y.colors)
        return false;
    }
  }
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
              int* hovered_tile = nullptr, bool show_hover_details = false,
              CatalogTileBrowserState::SheetReview* review = nullptr) {
  if (pixels.size() != 4096)
    return -1;
  const float scale =
      std::clamp(ImGui::GetContentRegionAvail().x / 128.f, 1.f, 5.f);
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton(id, ImVec2(128 * scale, 32 * scale));
  // Hidden ImGui IDs all normalize to an empty automation label. Keep
  // the actual widget ID and give each physical sheet a distinct path.
  const auto label = std::string_view(id);
  gui::AutoRegisterLastItem("canvas", label.starts_with("##") ? id + 2 : id);
  auto* draw = ImGui::GetWindowDrawList();
  const int start_vertices = draw->VtxBuffer.Size;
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
  if (review && draw->VtxBuffer.Size > start_vertices) {
    const auto lo = draw->GetClipRectMin();
    const auto hi = draw->GetClipRectMax();
    for (int tile = 0; tile < 64; ++tile) {
      const float x = origin.x + (tile % 16) * 8 * scale;
      const float y = origin.y + (tile / 16) * 8 * scale;
      if (x >= lo.x && y >= lo.y && x + 8 * scale <= hi.x &&
          y + 8 * scale <= hi.y)
        review->visible[tile] = true;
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
absl::Status CheckCopy(const CatalogTileBrowserState& browser, bool page) {
  const auto* source = SelectedSource(browser);
  if (!source || (!page && !browser.asset_preview))
    return absl::FailedPreconditionError("Select the source again.");
  // Programmatically supplied pages have no backing file.
  if (browser.loaded_path.empty())
    return absl::OkStatus();
  return CheckCatalogCopySource(
      browser.loaded_path, *source, page ? nullptr : &*browser.asset_preview,
      browser.nudge_bbox, EffectiveSymmetryMode(browser, *source),
      browser.mirror_h_preview, browser.mirror_v_preview);
}

bool ReviewedSheetChanges(CatalogTileBrowserState::SheetReview& review,
                          const CatalogTileTransferPlan& plan) {
  int unseen = 0;
  for (int tile : plan.changed_tiles) {
    if (tile < 0 || tile >= 64 || !review.visible[tile])
      ++unseen;
  }
  if (unseen) {
    review.completed_frame = -1;
    ImGui::TextWrapped(
        "Scroll through the preview or widen this pane to see "
        "%d more changed tile%s.",
        unseen, unseen == 1 ? "" : "s");
    return false;
  }
  if (review.completed_frame < 0)
    review.completed_frame = ImGui::GetFrameCount();
  return review.completed_frame < ImGui::GetFrameCount();
}

bool DrawReplacementSummary(const CatalogTileTransferPlan& plan) {
  const auto occupied = CatalogOccupiedChanges(plan);
  if (!occupied.ok()) {
    ImGui::TextWrapped("%s", std::string(occupied.status().message()).c_str());
    return false;
  }
  if (occupied->empty()) {
    if (!plan.changed_tiles.empty())
      ImGui::TextWrapped("Only blank tiles change. They may still be in use.");
    return false;
  }
  std::string ids;
  for (int tile : *occupied)
    ids += absl::StrFormat(" $%02X", tile);
  ImGui::TextWrapped("Replaces existing art in %zu tile%s  %s",
                     occupied->size(), occupied->size() == 1 ? "" : "s",
                     ids.c_str());
  return true;
}

void DrawCopyDetails(const CatalogTileBrowserState& browser,
                     const GraphicsEditorState& state,
                     const CatalogTileTransferPlan& plan, const Colors& colors,
                     bool page_only) {
  const auto* source = SelectedSource(browser);
  if (!source)
    return;
  const auto& id = page_only ? source->id : browser.asset_cache_id;
  ImGui::TextWrapped(
      "%s (%dbpp) to %s sheet $%02X (3bpp)", id.c_str(), source->bpp,
      plan.destination_world ? OosgWorldDisplayName(*plan.destination_world)
                             : "shared",
      plan.sheet_id);
  if (const auto* choice = state.PreviewPalette(plan.sheet_id)) {
    const auto& label = choice->label.empty() ? choice->group : choice->label;
    ImGui::TextWrapped("Preview palette %s, index %d, row %d",
                       label.empty() ? "custom" : label.c_str(),
                       choice->palette, choice->row);
  } else {
    ImGui::TextUnformatted("Loaded sheet palette");
  }
  const auto start = ImGui::GetCursorScreenPos();
  const float step =
      std::min(ImGui::GetFrameHeight(),
               std::max(1.f, ImGui::GetContentRegionAvail().x / 8));
  auto* draw = ImGui::GetWindowDrawList();
  for (int i = 0; i < 8; ++i) {
    const ImVec2 from(start.x + step * i, start.y);
    const ImVec2 to(from.x + step, from.y + step);
    draw->AddRectFilled(from, to, colors[i]);
    if (i == 0)
      draw->AddLine(from, to, ImGui::GetColorU32(ImGuiCol_Text));
  }
  ImGui::Dummy(ImVec2(step * 8, step));
  ImGui::TextWrapped(
      "Only indices are copied. Shared tiles change everywhere.");
}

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
    if (const auto check = CheckCopy(browser, false); !check.ok()) {
      browser.placement.reset();
      browser.status = std::string(check.message());
      return;
    }
    auto plan = compare ? core::CompareCatalogPositions(
                              sheet, before, *browser.asset_preview, crop)
                        : core::PreviewCatalogPlacement(
                              sheet, before, *browser.asset_preview, crop,
                              browser.placement_first);
    browser.placement.reset();
    if (!plan.ok()) {
      browser.status = std::string(plan.status().message());
    } else {
      const auto bind = BindCatalogDestination(plan->copy, destination);
      if (!bind.ok()) {
        browser.status = std::string(bind.message());
        return;
      }
      browser.placement_first = plan->first;
      browser.placement_review = {};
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
  DrawCopyDetails(browser, destination, copy, colors, false);
  DrawSheet("##PlacementProposed", copy.after_pixels, colors, changed, nullptr,
            browser.show_hover_details_, &browser.placement_review);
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
  const bool replaces = DrawReplacementSummary(copy);
  const bool reviewed = ReviewedSheetChanges(browser.placement_review, copy);
  bool apply = false;
  {
    gui::DisabledScope blocked(!reviewed || !history ||
                               destination.selection.is_floating);
    apply = gui::AutoButton(replaces ? "Replace art with crop"
                                     : "Apply literal crop");
  }
  if (gui::AutoButton("Cancel placement")) {
    browser.placement.reset();
    return;
  }
  if (apply && reviewed) {
    if (const auto check = CheckCopy(browser, false); !check.ok()) {
      browser.placement.reset();
      browser.status = std::string(check.message());
      return;
    }
    const auto status = ApplyCatalogTileTransfer(copy, destination, history);
    browser.status = status.ok() ? "Copied the crop. Undo restores the sheet."
                                 : std::string(status.message());
    browser.placement.reset();
  }
}

enum class CatalogUse { kGraphics, kPlan };

void DrawLogicalAsset(CatalogTileBrowserState& browser, const Colors& colors,
                      CatalogUse use,
                      gui::CatalogArtDragPayload* picked = nullptr,
                      bool object = false) {
  const bool planning = use == CatalogUse::kPlan;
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

  bool mirror_changed = false;
  if (!planning) {
    gui::AutoCheckbox("8x8 Grid", &browser.show_grid_8x8);
    fit_same_line(checkbox_width("16x16 Grid"));
    gui::AutoCheckbox("16x16 Grid", &browser.show_grid_16x16);
    fit_same_line(checkbox_width("H-Mirror"));
    mirror_changed |= gui::AutoCheckbox("H-Mirror", &browser.mirror_h_preview);
    fit_same_line(checkbox_width("V-Mirror"));
    mirror_changed |= gui::AutoCheckbox("V-Mirror", &browser.mirror_v_preview);
  }
  if (mirror_changed) {
    const auto status = RebuildLivePreview(browser);
    if (!status.ok())
      browser.status = std::string(status.message());
  }
  if (!browser.asset_preview)
    return;
  const auto& active_image = *browser.asset_preview;

  ImGui::TextWrapped(
      object     ? "Right-drag a crop to preview it on the object."
      : planning ? (picked ? "Right-click or right-drag a Tile16 crop, then "
                             "left-click map to stamp."
                           : "Right-click or drag a crop.")
                 : "Drag an 8-pixel rectangle, or select the whole asset.");
  // Fit inside the bordered child. Draw and pick with the same number
  // of backing pixels per source pixel, independent of GUI font scale.
  const auto& style = ImGui::GetStyle();
  const auto backing = ImGui::GetWindowViewport()->FramebufferScale;
  const bool integral = backing.x == backing.y && backing.x >= 1.f &&
                        std::floor(backing.x) == backing.x;
  const float density = integral ? backing.x : 1.f;
  const float inner_width = std::floor(ImGui::GetContentRegionAvail().x) -
                            2.f * style.WindowPadding.x;
  const auto fit = [&](float available) {
    const float pixels = std::floor(available * density / active_image.width);
    return std::clamp(pixels / density, 1.f, 4.f);
  };
  constexpr float height_limit = 330.f;
  float scale = fit(inner_width);
  const auto padded_height = [&] {
    return std::ceil(active_image.height * scale + 2.f * style.WindowPadding.y);
  };
  if (padded_height() > height_limit)
    scale = fit(inner_width - style.ScrollbarSize);
  const float horizontal =
      active_image.width * scale > inner_width ? style.ScrollbarSize : 0.f;
  const float height = std::min(height_limit, padded_height() + horizontal);
  ImGui::BeginChild("CatalogLogicalAsset", ImVec2(0, height),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_HorizontalScrollbar);
  const auto origin = ImGui::GetCursorScreenPos();
  const ImGuiButtonFlags canvas_buttons =
      planning ? (ImGuiButtonFlags_MouseButtonLeft |
                  ImGuiButtonFlags_MouseButtonRight)
               : ImGuiButtonFlags_MouseButtonLeft;
  ImGui::InvisibleButton(
      "Logical asset pixels",
      ImVec2(active_image.width * scale, active_image.height * scale),
      canvas_buttons);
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
      browser.art_right_drag_x = browser.art_right_drag_y = -1;
      browser.art_drag_x =
          std::clamp(int((mouse.x - origin.x) / (8 * scale)), 0,
                     std::max(0, active_image.width / 8 - 1));
      browser.art_drag_y =
          std::clamp(int((mouse.y - origin.y) / (8 * scale)), 0,
                     std::max(0, active_image.height / 8 - 1));
    }
  }
  const int tile16_cols = std::max(1, (active_image.width + 15) / 16);
  const int tile16_rows = std::max(1, (active_image.height + 15) / 16);
  const auto tile16_cell_at = [&](ImVec2 pos) {
    return std::pair<int, int>{
        std::clamp(int(std::floor((pos.x - origin.x) / (16 * scale))), 0,
                   tile16_cols - 1),
        std::clamp(int(std::floor((pos.y - origin.y) / (16 * scale))), 0,
                   tile16_rows - 1)};
  };
  const auto tile16_rect = [&](int x0, int y0, int x1, int y1) {
    const int rx = std::min(x0, x1) * 16;
    const int ry = std::min(y0, y1) * 16;
    const int rw =
        std::min(active_image.width - rx, (std::abs(x1 - x0) + 1) * 16);
    const int rh =
        std::min(active_image.height - ry, (std::abs(y1 - y0) + 1) * 16);
    return CatalogArtRect{rx, ry, std::max(1, rw), std::max(1, rh)};
  };
  bool picked_right_crop = false;
  if (planning && active_image.width > 0 && active_image.height > 0) {
    if (!ImGui::GetIO().KeyAlt && ImGui::IsItemHovered() &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
      const auto [cx, cy] = tile16_cell_at(ImGui::GetMousePos());
      browser.art_drag_x = browser.art_drag_y = -1;
      browser.art_right_drag_x = cx;
      browser.art_right_drag_y = cy;
      const auto cell = tile16_rect(cx, cy, cx, cy);
      if (!SameRect(cell, browser.art_selection)) {
        browser.art_selection = cell;
        CancelCatalogArtPreview(browser);
      }
    }
    if (browser.art_right_drag_x >= 0) {
      const bool right_released =
          ImGui::IsMouseReleased(ImGuiMouseButton_Right);
      if (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::GetIO().AppFocusLost) {
        browser.art_right_drag_x = browser.art_right_drag_y = -1;
      } else if (ImGui::IsMouseDown(ImGuiMouseButton_Right) || right_released) {
        const auto [cx, cy] = tile16_cell_at(ImGui::GetMousePos());
        const auto rectangle = tile16_rect(browser.art_right_drag_x,
                                           browser.art_right_drag_y, cx, cy);
        if (!SameRect(rectangle, browser.art_selection)) {
          browser.art_selection = rectangle;
          CancelCatalogArtPreview(browser);
        }
        if (right_released) {
          picked_right_crop = true;
          browser.art_right_drag_x = browser.art_right_drag_y = -1;
        }
      } else {
        browser.art_right_drag_x = browser.art_right_drag_y = -1;
      }
    } else if (ImGui::IsItemHovered() && browser.art_drag_x < 0 &&
               !ImGui::GetDragDropPayload()) {
      const auto [cx, cy] = tile16_cell_at(ImGui::GetMousePos());
      const auto hover_cell = tile16_rect(cx, cy, cx, cy);
      ImVec4 hover_col = gui::GetSelectedColor();
      hover_col.w = 0.55f;
      draw->AddRect(
          ImVec2(origin.x + hover_cell.x * scale,
                 origin.y + hover_cell.y * scale),
          ImVec2(origin.x + (hover_cell.x + hover_cell.width) * scale,
                 origin.y + (hover_cell.y + hover_cell.height) * scale),
          ImGui::GetColorU32(hover_col), 0.0f, 1.5f);
    }
  } else {
    browser.art_right_drag_x = browser.art_right_drag_y = -1;
  }
  const auto& selected = browser.art_selection;
  // An ordinary drag adjusts the crop. It must never publish the previous
  // rectangle as a drag payload while the selection is still changing.
  const auto* drag_source = SelectedSource(browser);
  const auto publish_crop = [&]() {
    const auto& key =
        drag_source->asset_id.empty() ? drag_source->id : drag_source->asset_id;
    gui::BeginCatalogArtDragSource(browser.loaded_path.c_str(), key.c_str(),
                                   selected.x, selected.y, selected.width,
                                   selected.height, active_image.bpp, &browser,
                                   drag_source->title.c_str());
  };
  const bool identity_ok =
      drag_source &&
      CatalogDragIdentityFits(browser.loaded_path, drag_source->asset_id.empty()
                                                       ? drag_source->id
                                                       : drag_source->asset_id);
  const bool can_drag =
      identity_ok && MatchesCatalogDragSource(*drag_source, browser.nudge_bbox,
                                              browser.mirror_h_preview,
                                              browser.mirror_v_preview);
  if (can_drag && ImGui::GetIO().KeyAlt && browser.art_drag_x < 0 &&
      browser.art_right_drag_x < 0)
    publish_crop();
  // Mouse motion and button-up can arrive in the same frame. Only take
  // that final sample for a crop released over its own asset.
  const bool crop_released = ImGui::IsItemDeactivated() &&
                             ImGui::IsItemHovered() &&
                             ImGui::IsMouseReleased(ImGuiMouseButton_Left);
  if (!ImGui::GetIO().KeyAlt && browser.art_drag_x >= 0 &&
      (ImGui::IsMouseDown(ImGuiMouseButton_Left) || crop_released) &&
      active_image.width >= 8 && active_image.height >= 8) {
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
  const bool picked_crop =
      crop_released && browser.art_drag_x >= 0 && !ImGui::GetIO().KeyAlt;
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
    browser.art_drag_x = browser.art_drag_y = -1;
  if (browser.art_right_drag_x >= 0 &&
      ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
    ImVec4 fill_col = gui::GetSelectedColor();
    fill_col.w = 0.22f;
    draw->AddRectFilled(
        ImVec2(origin.x + selected.x * scale, origin.y + selected.y * scale),
        ImVec2(origin.x + (selected.x + selected.width) * scale,
               origin.y + (selected.y + selected.height) * scale),
        ImGui::GetColorU32(fill_col));
  }
  draw->AddRect(
      ImVec2(origin.x + selected.x * scale, origin.y + selected.y * scale),
      ImVec2(origin.x + (selected.x + selected.width) * scale,
             origin.y + (selected.y + selected.height) * scale),
      ImGui::GetColorU32(gui::GetSelectedColor()), 0.0f, 2.0f,
      ImDrawFlags_None);
  ImGui::EndChild();
  if (const auto* src = SelectedSource(browser)) {
    const std::string drag_label = absl::StrFormat(
        ICON_MD_DRAG_INDICATOR " Drag %dx%d Crop (%dbpp)##CatalogCropDrag",
        selected.width, selected.height, active_image.bpp);
    if (can_drag) {
      const bool clicked = ImGui::Button(
          picked ? absl::StrFormat("%s %dx%d##CatalogCropDrag",
                                   object ? "Preview" : "Brush", selected.width,
                                   selected.height)
                       .c_str()
                 : drag_label.c_str());
      if (picked && (picked_crop || picked_right_crop || clicked) &&
          !ImGui::GetDragDropPayload()) {
        const auto& key = src->asset_id.empty() ? src->id : src->asset_id;
        *picked = {};
        std::copy(browser.loaded_path.begin(), browser.loaded_path.end(),
                  picked->catalog_path);
        std::copy(key.begin(), key.end(), picked->source_id);
        picked->x = selected.x;
        picked->y = selected.y;
        picked->width = selected.width;
        picked->height = selected.height;
        picked->bpp = active_image.bpp;
        picked->browser_state = &browser;
      }
      gui::AutoRegisterLastItem("button", "Drag catalog crop");
      publish_crop();
      if (picked) {
        ImGui::SetItemTooltip(
            object
                ? "Preview this crop on the object."
                : "Stamp this crop with left-click, or drag it onto the map.");
      } else
        HOVER_HINT(
            "Drag to the map with Plan Art on to sketch. Also accepts Pixel "
            "Editor and Object Composite. Alt-drag the preview for the same "
            "crop.");
    } else {
      ImGui::TextWrapped(
          "%s", identity_ok
                    ? "Drag uses saved art. Reset the preview or use "
                      "Image Import to keep these changes."
                    : "Check the catalog path and source ID before dragging.");
    }
    // Planning must never expose source edits, conversion or import.
    if (planning) {
      {
        gui::ScopedTabularFont tabular;
        ImGui::TextWrapped("Crop %d,%d  %d x %d px", selected.x, selected.y,
                           selected.width, selected.height);
      }
      if (ImGui::CollapsingHeader("Crop & grid")) {
        gui::AutoCheckbox("8x8 Grid", &browser.show_grid_8x8);
        fit_same_line(checkbox_width("16x16 Grid"));
        gui::AutoCheckbox("16x16 Grid", &browser.show_grid_16x16);
        if (!src->is_mcgfx_entry && active_image.width >= 8 &&
            active_image.height >= 8) {
          int crop_x = selected.x / 8, crop_y = selected.y / 8;
          int crop_width = selected.width / 8,
              crop_height = selected.height / 8;
          const auto edit_crop = [](const char* label, int& value) {
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.5f);
            const bool changed = ImGui::InputInt(
                label, &value, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue);
            gui::AutoRegisterLastItem("input", label);
            return changed;
          };
          ImGui::TextUnformatted(
              "Crop in 8-pixel tiles; press Enter to commit.");
          bool crop_changed = edit_crop("Crop X (tiles)", crop_x);
          crop_changed |= edit_crop("Crop Y (tiles)", crop_y);
          crop_changed |= edit_crop("Crop width (tiles)", crop_width);
          crop_changed |= edit_crop("Crop height (tiles)", crop_height);
          if (crop_changed) {
            crop_x = std::clamp(crop_x, 0, active_image.width / 8 - 1);
            crop_y = std::clamp(crop_y, 0, active_image.height / 8 - 1);
            crop_width =
                std::clamp(crop_width, 1, active_image.width / 8 - crop_x);
            crop_height =
                std::clamp(crop_height, 1, active_image.height / 8 - crop_y);
            const CatalogArtRect rectangle{crop_x * 8, crop_y * 8,
                                           crop_width * 8, crop_height * 8};
            if (!SameRect(rectangle, browser.art_selection)) {
              browser.art_selection = rectangle;
              CancelCatalogArtPreview(browser);
            }
          }
        }
        if (gui::AutoButton("Select whole asset")) {
          browser.art_selection = {0, 0, active_image.width,
                                   active_image.height};
          CancelCatalogArtPreview(browser);
        }
      }
      return;
    }
    if (!planning && (browser.open_png_in_image_import ||
                      browser.open_file_in_image_import)) {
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

  if (!planning && active_source && active_source->is_mcgfx_entry) {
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
  if (!planning)
    ImGui::SameLine();
  {
    gui::ScopedTabularFont tabular;
    ImGui::TextWrapped("Crop %d,%d  %d x %d pixels", selected.x, selected.y,
                       selected.width, selected.height);
  }
}

void DrawObjectTransferDetails(const CatalogTileBrowserState& browser) {
  const auto& plan = *browser.object_pending;
  const auto& crop = browser.candidate_selection;
  const auto* source = SelectedSource(browser);
  if (!source)
    return;
  ImGui::TextWrapped("%s (%dbpp)  Crop (%d,%d) %dx%d", source->id.c_str(),
                     source->bpp, crop.x, crop.y, crop.width, crop.height);
  if (plan.sheets.empty()) {
    ImGui::TextWrapped("Destination pixels already match.");
    return;
  }
  for (const auto& diff : plan.sheets) {
    const auto world = plan.worlds.find(diff.sheet);
    std::array<bool, 64> changed{};
    for (const auto offset : diff.offsets) {
      const size_t tile = (offset / 128 / 8) * 16 + (offset % 128) / 8;
      if (tile < changed.size())
        changed[tile] = true;
    }
    std::string tiles;
    for (size_t tile = 0; tile < changed.size(); ++tile)
      if (changed[tile])
        tiles += absl::StrFormat(" $%02X", tile);
    ImGui::TextWrapped(
        "%s sheet $%02X (%dbpp)  Tiles%s",
        world == plan.worlds.end() ? "Shared"
                                   : OosgWorldDisplayName(world->second),
        diff.sheet, plan.max_color_index == 15 ? 4 : 3, tiles.c_str());
    if (!plan.source)
      continue;
    std::array<bool, 16> bindings{};
    bool unknown = false;
    for (const auto& target : plan.source->targets) {
      if (target.sheet_id != diff.sheet ||
          target.tile_index >= changed.size() || !changed[target.tile_index] ||
          target.is_4bpp_preview)
        continue;
      const auto& palette = target.writable_palette;
      if (!palette || palette->row >= 8 ||
          (palette->half_offset != 0 && palette->half_offset != 8)) {
        unknown = true;
        continue;
      }
      bindings[2 * palette->row + palette->half_offset / 8] = true;
    }
    for (int i = 0; i < 16; ++i)
      if (bindings[i])
        ImGui::TextWrapped("Palette row %d, colors %d to %d", i / 2,
                           (i % 2) * 8, (i % 2) * 8 + 7);
    if (unknown)
      ImGui::TextWrapped("Palette row unavailable for some tiles.");
  }
  ImGui::TextWrapped(
      "Keeps the object's palette. All uses of these tiles "
      "change together in one undo step.");
}

bool DrawStagedPreview(CatalogTileBrowserState& browser) {
  const auto& image = browser.staged_bitmap;
  if (!image.is_active() || image.width() <= 0 || image.height() <= 0) {
    browser.staged_visible_frame = -1;
    return false;
  }
  const auto& arena = gfx::Arena::Get();
  using Cmd = gfx::Arena::TextureCommandType;
  const bool ready = image.texture() &&
                     !arena.HasPendingTextureCommand(Cmd::CREATE, &image) &&
                     !arena.HasPendingTextureCommand(Cmd::UPDATE, &image) &&
                     !arena.HasPendingTextureCommand(Cmd::DESTROY, &image);
  const int frame = ImGui::GetFrameCount();
  if (!ready || browser.staged_visible_generation != image.generation() ||
      browser.staged_visible_texture != image.texture() ||
      frame < browser.staged_visible_frame) {
    browser.staged_visible_frame = -1;
    browser.staged_actual_size = false;
  }
  gui::CanvasFrameOptions options;
  options.draw_grid = options.draw_context_menu = options.draw_overlay =
      options.render_popups = options.use_child_window = false;
  // The scrollbar helper takes content size and fills the remaining viewport.
  // Bound the preview viewport so Apply/Cancel remain reachable below it.
  const float preview_height = std::clamp(
      image.height() * 2.f + 8.f + ImGui::GetStyle().WindowPadding.y * 2, 64.f,
      330.f);
  bool offer_detail = browser.staged_actual_size;
  if (ImGui::BeginChild("CatalogDetachedPreview", ImVec2(0, preview_height),
                        ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_HorizontalScrollbar)) {
    if (!ready) {
      ImGui::TextWrapped("Waiting for the object preview...");
    } else {
      // Fit to the child's layout, never the sliver left by a clipped host.
      // After the overview was shown, keep 1:1 scrolling for large objects.
      const auto area = ImGui::GetContentRegionAvail();
      const float fit =
          std::min({2.f, std::max(1.f, area.x - 8.f) / image.width(),
                    std::max(1.f, area.y - 8.f) / image.height()});
      offer_detail |= fit < 1.f;
      const float scale = browser.staged_actual_size ? 1.f : fit;
      options.canvas_size =
          ImVec2(image.width() * scale + 4, image.height() * scale + 4);
      auto& view = browser.staged_canvas;
      view.set_scrolling({0, 0});
      auto canvas = gui::BeginCanvas(view, options);
      const auto origin = view.zero_point();
      const auto scroll = view.scrolling();
      const ImVec2 pos(origin.x + scroll.x + 2, origin.y + scroll.y + 2);
      const ImVec2 end(pos.x + image.width() * scale,
                       pos.y + image.height() * scale);
      auto* draw = view.draw_list();
      if (draw) {
        const int before = draw->VtxBuffer.Size;
        view.DrawBitmap(browser.staged_bitmap, 2, 2, scale);
        const auto lo = draw->GetClipRectMin();
        const auto hi = draw->GetClipRectMax();
        // Keep at least one display point per 8px character in the overview.
        if (scale >= 0.125f && draw->VtxBuffer.Size > before && pos.x >= lo.x &&
            pos.y >= lo.y && end.x <= hi.x && end.y <= hi.y &&
            end.x - pos.x >= 1.f && end.y - pos.y >= 1.f &&
            browser.staged_visible_frame < 0) {
          browser.staged_visible_texture = image.texture();
          browser.staged_visible_frame = frame;
          browser.staged_visible_generation = image.generation();
        }
      }
      gui::EndCanvas(view, canvas, options);
    }
  }
  ImGui::EndChild();
  const bool reviewed = ready && browser.staged_visible_frame >= 0 &&
                        browser.staged_visible_frame < frame;
  if (offer_detail && reviewed)
    ImGui::Checkbox("Inspect at actual size", &browser.staged_actual_size);
  if (ready && browser.staged_visible_frame < 0)
    ImGui::TextWrapped(
        "Scroll to the full object or widen the pane before applying.");
  return reviewed;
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

void DrawGardenStudy(const std::filesystem::path& catalog,
                     const CatalogTileBrowserState* browser_owner = nullptr,
                     gui::CatalogArtDragPayload* picked = nullptr) {
  const bool planning = browser_owner != nullptr;
  const auto path = catalog.parent_path() / "Garden-study.json";
  std::error_code ec;
  if (std::filesystem::is_symlink(path, ec) || ec ||
      !std::filesystem::is_regular_file(path, ec))
    return;
  if (planning)
    ImGui::SetNextItemOpen(true, ImGuiCond_Once);
  const bool open =
      ImGui::TreeNode(planning ? "Castle Garden" : "Exterior reference");
  gui::AutoRegisterLastItem("tree", "Exterior reference");
  if (!open)
    return;
  ImGui::TextWrapped("Hyrule Castle Garden · exterior reference");
  static auto loaded = LoadSheetStudy(path);
  static auto loaded_path = path;
  if (path != loaded_path) {
    loaded_path = path;
    loaded = LoadSheetStudy(path);
  }
  if (!planning && ImGui::SmallButton("Reload reference"))
    loaded = LoadSheetStudy(path);
  if (!loaded.ok()) {
    if (planning && ImGui::SmallButton("Reload reference"))
      loaded = LoadSheetStudy(path);
    ImGui::TextWrapped("%s", std::string(loaded.status().message()).c_str());
    ImGui::TreePop();
    return;
  }
  const auto& image = loaded->image;
  if (!planning) {
    ImGui::SameLine();
    ImGui::TextDisabled("%d x %d px", image.width, image.height);
  }
  const auto& windows = loaded->windows;
  ImGuiStorage* state = ImGui::GetStateStorage();
  const auto key = ImGui::GetID("reference_window");
  int idx =
      std::clamp(state->GetInt(key), 0, static_cast<int>(windows.size()) - 1);
  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo("##Window", windows[idx].name.c_str())) {
    for (int i = 0; i < static_cast<int>(windows.size()); ++i)
      if (ImGui::Selectable(windows[i].name.c_str(), idx == i)) {
        state->SetInt(key, i);
        idx = i;
      }
    ImGui::EndCombo();
  }
  const auto& win = windows[idx];
  const auto id = StudyWindowId(*loaded, win);
  const auto file = path.string();
  const bool identity_fits =
      file.size() < sizeof(gui::CatalogArtDragPayload::catalog_path) &&
      id.size() < sizeof(gui::CatalogArtDragPayload::source_id);
  const auto fill_study_payload = [&](gui::CatalogArtDragPayload& payload,
                                      const void* owner) {
    payload = {};
    std::copy(file.begin(), file.end(), payload.catalog_path);
    std::copy(id.begin(), id.end(), payload.source_id);
    payload.x = win.x;
    payload.y = win.y;
    payload.width = win.width;
    payload.height = win.height;
    payload.bpp = 32;
    payload.browser_state = owner;
  };
  const auto publish_study_drag = [&]() {
    if (ImGui::BeginDragDropSource()) {
      if (identity_fits) {
        gui::CatalogArtDragPayload payload{};
        fill_study_payload(payload, nullptr);
        ImGui::SetDragDropPayload(kStudyWindowDrag, &payload, sizeof(payload));
        ImGui::Text("%s · %d x %d px", win.name.c_str(), win.width, win.height);
        ImGui::TextUnformatted("Plan Art overlay only");
      } else {
        ImGui::TextUnformatted("Reference path is too long");
      }
      ImGui::EndDragDropSource();
    }
  };
  const float z = ImGui::GetContentRegionAvail().x >= 2 * win.width ? 2.f : 1.f;
  const auto start = ImGui::GetCursorScreenPos();
  const ImGuiButtonFlags study_buttons =
      picked ? (ImGuiButtonFlags_MouseButtonLeft |
                ImGuiButtonFlags_MouseButtonRight)
             : ImGuiButtonFlags_MouseButtonLeft;
  const bool study_clicked = ImGui::InvisibleButton(
      "##StudyWindow", ImVec2(win.width * z, win.height * z), study_buttons);
  gui::AutoRegisterLastItem("button", "Drag reference window");
  publish_study_drag();
  const bool study_hovered = ImGui::IsItemHovered();
  const bool picking = picked && identity_fits &&
                       (ImGui::IsItemActive() || ImGui::IsItemDeactivated()) &&
                       (ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
                        ImGui::IsMouseReleased(ImGuiMouseButton_Right));
  const auto cell = [&](ImVec2 pos) {
    return std::pair{
        std::clamp(int((pos.x - start.x) / z), 0, win.width - 1) / 16,
        std::clamp(int((pos.y - start.y) / z), 0, win.height - 1) / 16};
  };
  const auto [cx, cy] = cell(ImGui::GetMousePos());
  const auto [ax, ay] =
      cell(picking ? ImGui::GetIO().MouseClickedPos[1] : ImGui::GetMousePos());
  const int left = std::min(ax, cx) * 16, top = std::min(ay, cy) * 16;
  const int right = std::min(win.width, (std::max(ax, cx) + 1) * 16);
  const int bottom = std::min(win.height, (std::max(ay, cy) + 1) * 16);
  if (ImGui::IsItemVisible()) {
    auto* draw = ImGui::GetWindowDrawList();
    const auto color = [&](int x, int y) {
      const size_t at = (win.y + y) * image.width + win.x + x;
      const auto* c = image.indexed ? image.palette[image.indices[at]].data()
                                    : image.rgba.data() + at * 4;
      return PackRgbaU32(c[0], c[1], c[2], c[3]);
    };
    for (int y = 0; y < win.height; ++y) {
      for (int x = 0; x < win.width;) {
        const auto c = color(x, y);
        int end = x + 1;
        while (end < win.width && color(end, y) == c)
          ++end;
        draw->AddRectFilled(ImVec2(start.x + x * z, start.y + y * z),
                            ImVec2(start.x + end * z, start.y + (y + 1) * z),
                            c);
        x = end;
      }
    }
    if (picked && identity_fits && (study_hovered || picking)) {
      draw->AddRect(ImVec2(start.x + left * z, start.y + top * z),
                    ImVec2(start.x + right * z, start.y + bottom * z),
                    ImGui::GetColorU32(gui::GetSelectedColor()), 0.0f, 2.0f);
    }
  }
  bool arm_study = picked && identity_fits && !ImGui::GetDragDropPayload() &&
                   study_clicked &&
                   ImGui::IsMouseReleased(ImGuiMouseButton_Left);
  if (picked) {
    if (identity_fits) {
      const bool brush_clicked =
          ImGui::Button(absl::StrFormat("Brush %dx%d##StudyWindowBrush",
                                        win.width, win.height)
                            .c_str());
      publish_study_drag();
      ImGui::SetItemTooltip(
          "Stamp this verified reference window with left-click, or drag it "
          "onto the map.");
      arm_study |= brush_clicked && !ImGui::GetDragDropPayload();
    } else {
      ImGui::TextUnformatted("Reference path is too long");
    }
  }
  if (arm_study)
    fill_study_payload(*picked, browser_owner);
  if (picking && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
      study_hovered && !ImGui::GetDragDropPayload()) {
    fill_study_payload(*picked, browser_owner);
    picked->x += left;
    picked->y += top;
    picked->width = right - left;
    picked->height = bottom - top;
    if (picked->width != win.width || picked->height != win.height) {
      const auto key =
          StudyCropId(id, picked->x, picked->y, picked->width, picked->height);
      std::copy(key.begin(), key.end(), picked->source_id);
    }
  }
  ImGui::Text("(%d, %d) · %d x %d px", win.x, win.y, win.width, win.height);
  ImGui::TextDisabled(planning
                          ? (picked ? "Right-click a tile or right-drag a "
                                      "rectangle. Brush selects all."
                                    : "Drag to Plan Art for a visual overlay")
                          : "Drag to Plan Art for a visual overlay");
  if (planning) {
    if (ImGui::CollapsingHeader("Reference details")) {
      ImGui::TextDisabled("Sheet: %d x %d px", image.width, image.height);
      if (ImGui::SmallButton("Reload reference"))
        loaded = LoadSheetStudy(path);
      ImGui::TextWrapped("%s", win.intent.c_str());
    }
  } else {
    ImGui::TextWrapped("%s", win.intent.c_str());
  }
  ImGui::TreePop();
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

void DrawUseOnMapSection(CatalogTileBrowserState& browser,
                         const CatalogSheetSource& source,
                         GraphicsEditorState& destination,
                         const std::function<void(int)>& on_sheet_click) {
  const CatalogAssetPreview* preview =
      browser.asset_preview ? &*browser.asset_preview : nullptr;
  const CatalogMapUsePlan plan =
      BuildCatalogMapUsePlan(source, preview, destination);

  ImGui::SeparatorText("Map navigation");
  if (!plan.supported) {
    gui::StatusBadge("Map use unavailable", gui::ButtonType::Warning);
    ImGui::TextWrapped("%s", plan.reason.c_str());
    ImGui::TextWrapped("Next step: %s", plan.next_step.c_str());
    if (!plan.linked_sheets.empty()) {
      DrawAssociationLinkPills("cat_use_on_map_sheets", "Linked sheets",
                               plan.linked_sheets, AssociationLinkKind::kSheet,
                               "Select Graphics Sheet", on_sheet_click);
    }
    return;
  }

  ImGui::TextDisabled("%s", plan.map_targets.front().from_catalog_link
                                ? "Linked map"
                                : "Current map (link unverified)");
  const auto& primary = plan.map_targets.front();
  const core::AssociationLink primary_link{primary.map_id, primary.hex,
                                           primary.name};
  const std::string primary_label =
      FormatAssociationPillText(primary_link, AssociationLinkKind::kMap);
  ImGui::SameLine();
  ImGui::TextUnformatted(primary_label.c_str());

  if (plan.has_active_overworld_context &&
      !plan.active_context_summary.empty()) {
    ImGui::TextDisabled("Active map context: %s",
                        plan.active_context_summary.c_str());
  }

  if (gui::AutoButton(primary.from_catalog_link ? "Open linked map"
                                                : "Return to current map")) {
    const auto status =
        NavigateCatalogMapTarget(plan, plan.primary_map_id, destination);
    browser.status = status.ok()
                         ? absl::StrFormat("Requested map %s. Sheet unchanged.",
                                           primary_label)
                         : std::string(status.message());
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Navigate to %s before staging sheet writes",
                      primary_label.c_str());
  }

  if (plan.can_return_to_active_map && destination.source_context &&
      destination.source_context->resolved.id != plan.primary_map_id) {
    const int active_id = destination.source_context->resolved.id;
    ImGui::SameLine();
    if (gui::AutoButton("Return to active map")) {
      const auto status =
          NavigateCatalogMapTarget(plan, active_id, destination);
      browser.status = status.ok()
                           ? absl::StrFormat(
                                 "Returned to Overworld Map 0x%02X; no sheet "
                                 "pixels were modified.",
                                 active_id)
                           : std::string(status.message());
    }
  }

  if (plan.map_targets.size() > 1) {
    std::vector<core::AssociationLink> map_links;
    map_links.reserve(plan.map_targets.size());
    for (const auto& target : plan.map_targets) {
      map_links.push_back({target.map_id, target.hex, target.name});
    }
    DrawAssociationLinkPills("cat_use_on_map_targets", "Linked maps", map_links,
                             AssociationLinkKind::kMap, "Open Overworld Map");
  }
  if (!plan.linked_sheets.empty()) {
    DrawAssociationLinkPills("cat_use_on_map_sheets",
                             "Inspect sheet before writing", plan.linked_sheets,
                             AssociationLinkKind::kSheet,
                             "Select Graphics Sheet", on_sheet_click);
  }
  ImGui::TextDisabled("%s", plan.next_step.c_str());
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

void InvalidateCatalogArtPayloadCache() {
  std::lock_guard<std::mutex> lock(PayloadCacheMutex());
  SharedPayloadCache().path.clear();
  SharedPayloadCache().mtime = 0;
  SharedPayloadCache().sources.clear();
}

std::vector<std::pair<std::string, std::string>> CatalogOpensSince(
    uint64_t& generation) {
  std::lock_guard<std::mutex> lock(PayloadCacheMutex());
  const auto& cache = SharedPayloadCache();
  std::vector<std::pair<std::string, std::string>> opened;
  if (generation == cache.generation)
    return opened;
  for (const auto& [browser, shelf] : cache.loaded_browsers) {
    if (shelf.generation > generation && !shelf.canonical.empty() &&
        shelf.context == ImGui::GetCurrentContext() &&
        browser->loaded_path == shelf.path)
      opened.emplace_back(shelf.path, shelf.canonical);
  }
  generation = cache.generation;
  return opened;
}

absl::StatusOr<CatalogAssetPreview> LoadedCatalogDragPreview(
    const gui::CatalogArtDragPayload& drag) {
  std::lock_guard<std::mutex> lock(PayloadCacheMutex());
  // Never dereference a drag pointer. Only consult live browser instances
  // that successfully loaded a shelf on the editor thread.
  for (const auto& [browser, shelf] : SharedPayloadCache().loaded_browsers) {
    if (browser == drag.browser_state && shelf.path == drag.catalog_path &&
        shelf.context == ImGui::GetCurrentContext() &&
        browser->loaded_path == shelf.path &&
        browser->asset_cache_id == drag.source_id && browser->asset_preview)
      return *browser->asset_preview;
  }
  return absl::FailedPreconditionError(
      "Reopen the source in Art Catalog and drag again.");
}

CatalogTileBrowserState::~CatalogTileBrowserState() {
  {
    std::lock_guard<std::mutex> lock(PayloadCacheMutex());
    SharedPayloadCache().loaded_browsers.erase(this);
  }
  gfx::Arena::Get().RetireBitmap(staged_bitmap);
}

void CancelCatalogArtPreview(CatalogTileBrowserState& browser) {
  browser.placement.reset();
  browser.object_pending.reset();
  browser.staged_visible_frame = -1;
  browser.staged_visible_texture = nullptr;
  browser.staged_actual_size = false;
  browser.candidate_source_revision.reset();
  browser.candidate_source_id.clear();
  gfx::Arena::Get().RetireBitmap(browser.staged_bitmap);
}

namespace {
void RegisterOpenShelf(CatalogTileBrowserState& browser) {
  const auto& filename = browser.loaded_path;
  {
    std::error_code ec;
    const auto path = std::filesystem::canonical(filename, ec);
    std::lock_guard<std::mutex> lock(PayloadCacheMutex());
    auto& cache = SharedPayloadCache();
    cache.loaded_browsers[&browser] = {++cache.generation,
                                       ImGui::GetCurrentContext(), filename,
                                       ec ? std::string() : path.string()};
  }
}
}  // namespace

absl::Status LoadCatalogTileBrowser(CatalogTileBrowserState& browser,
                                    const std::string& filename) {
  auto sources = LoadCatalogSheetSources(filename);
  if (!sources.ok()) {
    browser.status = browser.sources.empty()
                         ? "No catalog loaded. "
                         : "Catalog load failed, previous library retained. ";
    browser.status += std::string(sources.status().message());
    return sources.status();
  }
  std::vector<CatalogPreviewPalette> palettes;
  auto loaded_palettes = LoadCatalogPreviewPalettes(filename);
  if (loaded_palettes.ok())
    palettes = std::move(*loaded_palettes);
  browser.thumbnails.clear();
  browser.sources = std::move(*sources);
  browser.palettes = std::move(palettes);
  browser.path = browser.loaded_path = filename;
  RegisterOpenShelf(browser);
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
  if (destination.active_scratch_asset_id ||
      browser.destination_sheet != destination.current_sheet_id)
    return refuse("Return to the object's sheet and try the art again.");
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
    if (const auto world = plan.worlds.find(sheet);
        world != plan.worlds.end() &&
        world->second != destination.oosg_edit_world)
      return refuse("The destination world changed. Try the art again.");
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
  if (!SameSourcePattern(*plan.source, context))
    return refuse("Object tiles or palette changed. Try the art again.");
  // A room-aware source trace replays the preceding object stream. Keep that
  // work at Try/Apply boundaries when the source supplies a semantic stamp.
  // Callers without a stamp retain full validation on each draw.
  if (resolve_pattern || !context.preview_revision) {
    GraphicsEditContext fresh;
    const auto resolved = context.resolve_live_source(fresh);
    if (!resolved.ok() || !SameSourcePattern(*plan.source, fresh))
      return refuse("Object tiles or palette changed. Try the art again.");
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

bool HasCatalogTileBrowserFocusRequest() {
  std::lock_guard<std::mutex> lock(FocusRequestMutex());
  return PendingFocusRequest().has_value();
}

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
  RETURN_IF_ERROR(CheckCopy(browser, false));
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
  if (const auto check = CheckCopy(browser, false); !check.ok()) {
    CancelCatalogArtPreview(browser);
    return check;
  }
  RETURN_IF_ERROR(
      ApplyPixelIndexPlan(destination, history, *browser.object_pending));
  CancelCatalogArtPreview(browser);
  return absl::OkStatus();
}

CatalogMapUsePlan BuildCatalogMapUsePlan(
    const CatalogSheetSource& source, const CatalogAssetPreview* preview,
    const GraphicsEditorState& destination) {
  CatalogMapUsePlan plan;
  plan.planar_verified = !source.binary_path.empty();

  std::set<int> seen_sheets;
  for (const auto& sheet : source.linked_sheets) {
    if (sheet.id < 0 || !seen_sheets.insert(sheet.id).second) {
      continue;
    }
    plan.linked_sheets.push_back(sheet);
  }

  const bool active_overworld =
      destination.source_context.has_value() &&
      destination.game_data != nullptr &&
      destination.source_context->owner == destination.game_data &&
      destination.source_context->resolved.surface == "overworld_map" &&
      destination.source_context->resolved.id >= 0;
  int active_map_id = -1;
  if (active_overworld) {
    active_map_id = destination.source_context->resolved.id;
    plan.has_active_overworld_context = true;
    plan.can_return_to_active_map =
        static_cast<bool>(destination.source_context->return_to_source);
    plan.active_context_summary =
        !destination.source_context->nav_summary.empty()
            ? destination.source_context->nav_summary
            : destination.source_context->label;
  }

  std::set<int> seen_maps;
  for (const auto& link : source.linked_maps) {
    if (link.id < 0 || !seen_maps.insert(link.id).second) {
      continue;
    }
    CatalogMapTarget target;
    target.map_id = link.id;
    target.hex =
        !link.hex.empty() ? link.hex : absl::StrFormat("0x%02X", link.id);
    target.name = link.name;
    target.from_catalog_link = true;
    target.from_active_context = (active_overworld && link.id == active_map_id);
    plan.map_targets.push_back(std::move(target));
  }
  if (active_overworld && seen_maps.insert(active_map_id).second) {
    CatalogMapTarget target;
    target.map_id = active_map_id;
    target.hex = absl::StrFormat("0x%02X", active_map_id);
    target.name = plan.active_context_summary;
    target.from_active_context = true;
    plan.map_targets.push_back(std::move(target));
  }
  if (!plan.map_targets.empty()) {
    plan.primary_map_id = plan.map_targets.front().map_id;
  }

  if (source.is_mcgfx_entry || source.source_kind == "mcgfx-rgba" ||
      (preview != nullptr && preview->is_rgba)) {
    plan.supported = false;
    plan.reason =
        "Raw PNG / MCGFX art is not mapped to ROM Tile16 IDs (Tile16 IDs are "
        "never guessed from raw PNG).";
    plan.next_step =
        "Use Quantize / Slice... or Convert to 3bpp (Image Import) to import "
        "into a 3bpp sheet first.";
    return plan;
  }

  const auto rom_depth = ValidateCatalogSourceForRomSheet(source);
  if (!rom_depth.ok()) {
    plan.supported = false;
    plan.reason = std::string(rom_depth.message());
    plan.next_step =
        "Use Convert to 3bpp (Image Import) to convert this art to a 3bpp "
        "sheet first.";
    return plan;
  }

  const bool has_valid_3bpp_data =
      source.indexed_pixels.size() == 4096 ||
      (preview != nullptr && !preview->is_rgba && preview->bpp == 3 &&
       !preview->indexed_pixels.empty());
  if (!has_valid_3bpp_data) {
    plan.supported = false;
    plan.reason = "This catalog entry does not have validated 3bpp tile data.";
    plan.next_step =
        "Load a verified 3bpp catalog page or import the source image via "
        "Image Import.";
    return plan;
  }

  const auto has_valid_link =
      [](const std::vector<core::AssociationLink>& links) {
        return std::any_of(links.begin(), links.end(),
                           [](const auto& link) { return link.id >= 0; });
      };
  if (plan.map_targets.empty()) {
    plan.supported = false;
    if (!plan.linked_sheets.empty()) {
      plan.reason =
          "No linked overworld map is associated with this 3bpp entry yet.";
      plan.next_step =
          "Select a linked sheet below to inspect its map usage, or open an "
          "Overworld map graphics source first.";
    } else if (has_valid_link(source.linked_rooms) ||
               source.resource_kind == CatalogResourceKind::kDungeonTile) {
      plan.reason =
          "This 3bpp entry targets dungeon rooms rather than an overworld map.";
      plan.next_step =
          "Use Linked Rooms in Provenance to jump to a room, or open an "
          "Overworld map graphics source to target a map.";
    } else if (has_valid_link(source.linked_sprites) ||
               source.resource_kind == CatalogResourceKind::kSpritePose) {
      plan.reason =
          "This 3bpp entry targets sprites rather than an overworld map.";
      plan.next_step =
          "Use Linked Sprites in Provenance to open the Sprite Directory, or "
          "open an Overworld map graphics source to target a map.";
    } else {
      plan.reason = "This 3bpp entry is not mapped to an overworld map yet.";
      plan.next_step =
          "Open an Overworld map's Tile16 or graphics source in the Overworld "
          "Editor, or add linked_maps metadata to the catalog entry.";
    }
    return plan;
  }

  plan.supported = true;
  plan.reason = plan.planar_verified
                    ? "Validated 3bpp planar art with mapped overworld context."
                    : "Validated 3bpp art with mapped overworld context.";
  plan.next_step =
      plan.has_active_overworld_context
          ? "Inspect the active map or jump to a linked map before staging "
            "sheet writes."
          : "Open a linked map to inspect its tileset and context before "
            "staging sheet writes.";
  return plan;
}

absl::Status NavigateCatalogMapTarget(const CatalogMapUsePlan& plan, int map_id,
                                      const GraphicsEditorState& destination) {
  if (!plan.supported) {
    return absl::FailedPreconditionError(
        plan.next_step.empty() ? plan.reason : plan.next_step);
  }
  const auto found = std::find_if(
      plan.map_targets.begin(), plan.map_targets.end(),
      [map_id](const CatalogMapTarget& t) { return t.map_id == map_id; });
  if (map_id < 0 || found == plan.map_targets.end()) {
    return absl::InvalidArgumentError(
        "Map target is not linked to the selected catalog entry.");
  }
  if (destination.source_context && destination.game_data != nullptr &&
      destination.source_context->owner == destination.game_data &&
      destination.source_context->resolved.surface == "overworld_map" &&
      destination.source_context->resolved.id == map_id &&
      destination.source_context->return_to_source) {
    auto navigate = destination.source_context->return_to_source;
    navigate();
    return absl::OkStatus();
  }
  if (ContentRegistry::Context::event_bus() == nullptr) {
    return absl::FailedPreconditionError(
        "Overworld map navigation bus is unavailable.");
  }
  PublishAssociationJump(AssociationLinkKind::kMap, map_id);
  return absl::OkStatus();
}

// Draw only visible logical assets. Never use a page number as a ROM slot.
CatalogThumbnail MakeCatalogThumbnail(const CatalogAssetPreview& image) {
  CatalogThumbnail result;
  const int w = image.width, h = image.height;
  if (w <= 0 || h <= 0 || w > 4096 || h > 4096)
    return result;
  const size_t count = static_cast<size_t>(w) * h;
  if (image.is_rgba ? image.rgba_pixels.size() != 4 * count
                    : image.indexed_pixels.size() != count)
    return result;
  const int edge = std::max({w, h, CatalogThumbnail::kSide});
  result.width = std::max(1, w * CatalogThumbnail::kSide / edge);
  result.height = std::max(1, h * CatalogThumbnail::kSide / edge);
  for (int y = 0; y < result.height; ++y) {
    for (int x = 0; x < result.width; ++x) {
      const size_t offset = ((2 * y + 1) * h / (2 * result.height)) * w +
                            (2 * x + 1) * w / (2 * result.width);
      auto& out = result.pixels[y * result.width + x];
      if (image.is_rgba) {
        const auto* p = image.rgba_pixels.data() + 4 * offset;
        // yaze-lint: allow-color: Source pixels.
        out = IM_COL32(p[0], p[1], p[2], p[3]);
      } else {
        const auto index = image.indexed_pixels[offset];
        if (index == 0)
          continue;
        if (index >= image.palette.size())
          return {};
        const auto rgb = gfx::ConvertSnesToRgb(image.palette[index]);
        // yaze-lint: allow-color: Source pixels.
        out = IM_COL32(static_cast<uint8_t>(rgb.red),
                       static_cast<uint8_t>(rgb.green),
                       static_cast<uint8_t>(rgb.blue), 255);
      }
    }
  }
  return result;
}

namespace {
void DrawCatalogGrid(CatalogTileBrowserState& browser,
                     const std::vector<size_t>& matches) {
  const float line = ImGui::GetTextLineHeightWithSpacing();
  if (!ImGui::BeginListBox("##CatalogGrid", ImVec2(-1, line * 11)))
    return;
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const float avail = ImGui::GetContentRegionAvail().x;
  const int columns =
      std::clamp(static_cast<int>((avail + gap) / (line * 6 + gap)), 1, 4);
  const float width = std::max(1.f, (avail + gap) / columns - gap);
  const float height = line * 5;
  ImGuiListClipper clip;
  clip.Begin(static_cast<int>((matches.size() + columns - 1) / columns),
             height + ImGui::GetStyle().ItemSpacing.y);
  while (clip.Step()) {
    for (int row = clip.DisplayStart; row < clip.DisplayEnd; ++row) {
      for (int col = 0; col < columns; ++col) {
        size_t position = row * columns + col;
        if (position >= matches.size())
          break;
        if (col)
          ImGui::SameLine();
        const size_t i = matches[position];
        const auto& source = browser.sources[i];
        const auto& id = source.asset_id.empty() ? source.id : source.asset_id;
        const auto& name = source.name.empty() ? source.title : source.name;
        const auto* active = SelectedSource(browser);
        bool selected =
            active &&
            (active->asset_id.empty() ? active->id : active->asset_id) == id;
        gui::IdScope scope(static_cast<int>(i));
        auto& cache = browser.thumbnails;
        if (cache.size() >= 128 && cache.find(i) == cache.end())
          cache.clear();
        auto [it, inserted] = cache.try_emplace(i);
        if (inserted) {
          auto image = AssembleCatalogAsset(browser.sources, id);
          if (image.ok())
            it->second = MakeCatalogThumbnail(*image);
        }
        const auto& tile = it->second;
        const auto pos = ImGui::GetCursorScreenPos();
        if (ImGui::Selectable("##Asset", selected, 0, ImVec2(width, height))) {
          ResetSourceSelection(browser, static_cast<int>(i));
          browser.palette = source.palette.empty() ? -1 : -3;
        }
        gui::AutoRegisterLastItem("selectable", name);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
          ImGui::SetTooltip("%s\n%s\n%d x %d  ·  %d bpp", name.c_str(),
                            id.c_str(), source.pixel_width, source.pixel_height,
                            source.bpp);
        if (!ImGui::IsItemVisible() || width < 9)
          continue;
        auto* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(pos, ImVec2(pos.x + width, pos.y + height), true);
        if (tile.width > 0 && tile.height > 0) {
          const float scale = std::min((width - 8) / tile.width,
                                       (height - line - 6) / tile.height);
          const float left = pos.x + (width - scale * tile.width) * .5f;
          const float top = pos.y + (height - line - scale * tile.height) * .5f;
          for (int y = 0; y < tile.height; ++y) {
            for (int x = 0; x < tile.width;) {
              int end = x + 1;
              const auto color = tile.pixels[y * tile.width + x];
              while (end < tile.width &&
                     tile.pixels[y * tile.width + end] == color)
                ++end;
              if (color & IM_COL32_A_MASK)
                draw->AddRectFilled(
                    ImVec2(left + x * scale, top + y * scale),
                    ImVec2(left + end * scale, top + (y + 1) * scale), color);
              x = end;
            }
          }
        } else {
          draw->AddText(ImVec2(pos.x + 4, pos.y + line),
                        ImGui::GetColorU32(ImGuiCol_TextDisabled),
                        "No preview");
        }
        const auto prefix = source.group + " / ";
        const char* caption = name.c_str();
        if (!source.group.empty() && name.find(prefix) == 0)
          caption += prefix.size();
        draw->AddText(ImVec2(pos.x + 4, pos.y + height - line),
                      ImGui::GetColorU32(ImGuiCol_Text), caption);
        draw->PopClipRect();
      }
    }
  }
  ImGui::EndListBox();
}
}  // namespace

void DrawCatalogShelfPicker(CatalogTileBrowserState& browser,
                            const std::vector<PainterCatalog>& shelves) {
  const std::filesystem::path active(browser.loaded_path);
  if (shelves.empty()) {
    if (!active.empty()) {
      ImGui::TextWrapped("Shelf: %s", active.filename().string().c_str());
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", browser.loaded_path.c_str());
    }
    return;
  }
  std::map<std::string, size_t> counts;
  for (const auto& shelf : shelves)
    ++counts[shelf.title];
  const auto caption = [&](const PainterCatalog& shelf) {
    return counts.at(shelf.title) > 1
               ? shelf.path.filename().string() + " · " + shelf.title
               : shelf.title;
  };
  std::string label =
      active.empty() ? "Choose a shelf" : active.filename().string();
  for (const auto& shelf : shelves)
    if (shelf.path == active)
      label = caption(shelf);
  ImGui::SetNextItemWidth(-1);
  const bool open = ImGui::BeginCombo("##PainterShelf", label.c_str());
  gui::AutoRegisterLastItem("combo", "Art shelf");
  if (!open) {
    if (!active.empty() && ImGui::IsItemHovered())
      ImGui::SetTooltip("%s\n%s", label.c_str(), browser.loaded_path.c_str());
    return;
  }
  for (const auto& shelf : shelves) {
    const auto file = shelf.path.string();
    gui::IdScope id(file.c_str());
    const auto title = caption(shelf);
    const bool selected = shelf.path == active;
    const bool clicked = ImGui::Selectable(title.c_str(), selected);
    gui::AutoRegisterLastItem("selectable", title);
    if (selected)
      ImGui::SetItemDefaultFocus();
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s\n%s", shelf.title.c_str(), file.c_str());
    if (clicked && LoadCatalogTileBrowser(browser, file).ok()) {
      ClearCatalogFilters(browser);
      browser.show_thumbnails = true;
    }
  }
  ImGui::EndCombo();
}

namespace {
void DrawShelfPicker(CatalogTileBrowserState& browser) {
  DrawCatalogShelfPicker(browser, LocalPainterCatalogs());
}

void SizeCatalogSearch() {
  ImGui::SetNextItemWidth(std::max(1.f, ImGui::GetContentRegionAvail().x -
                                            ImGui::GetStyle().ItemSpacing.x -
                                            ImGui::GetFrameHeight()));
}

void SizeCatalogCombo(const char* label) {
  const float room = ImGui::GetContentRegionAvail().x -
                     ImGui::GetStyle().ItemInnerSpacing.x -
                     ImGui::CalcTextSize(label).x;
  ImGui::SetNextItemWidth(std::max(ImGui::GetFrameHeight(),
                                   std::min(ImGui::CalcItemWidth(), room)));
}

bool DrawAssetPicker(CatalogTileBrowserState& browser, bool planning = false) {
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  // InputText can add the first character during this frame. Keep its
  // clear button inside the pane without resizing the active field.
  SizeCatalogSearch();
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
    gui::AutoRegisterLastItem("button", "Clear source search");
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
  const auto draw_filter_combos = [&]() {
    SizeCatalogCombo("Resource kind");
    DrawKindFilter(browser);
    SizeCatalogCombo("Group");
    DrawMetadataFilter("Group", browser.group_filter, groups);
    SizeCatalogCombo("Category");
    DrawMetadataFilter("Category", browser.category_filter, categories);
  };
  if (!planning) {
    draw_filter_combos();
  } else if (ImGui::CollapsingHeader("Filters & view")) {
    draw_filter_combos();
    const auto preview_filter = BrowserFilter(browser);
    if (!preview_filter.palettes_only)
      gui::AutoCheckbox("Thumbnails", &browser.show_thumbnails);
    gui::AutoCheckbox("Hover details (Alt)", &browser.show_hover_details_);
  }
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
  if (!planning) {
    if (!filter.palettes_only)
      gui::AutoCheckbox("Thumbnails", &browser.show_thumbnails);
    gui::AutoCheckbox("Hover details (Alt)", &browser.show_hover_details_);
  }
  {
    gui::ScopedTabularFont tabular;
    const auto count =
        absl::StrFormat("%zu / %zu", matching_indices.size(), total_assets);
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    // Keep the grid at the same height as matches and filters change.
    const auto widest =
        absl::StrFormat("%zu / %zu", total_assets, total_assets);
    if (!planning && ImGui::GetItemRectMax().x + 2 * gap +
                             ImGui::CalcTextSize(widest.c_str()).x +
                             ImGui::GetFrameHeight() <=
                         row_right)
      ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", count.c_str());
  }
  if (has_active_filter) {
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
            ImGui::GetFrameHeight() <=
        row_right)
      ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_CLEAR "##ClearCatalogFilters")) {
      clear_filters();
    }
    gui::AutoRegisterLastItem("button", "Clear catalog filters");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
      ImGui::SetTooltip("Clear all catalog filters");
    }
  }
  if (matching_indices.empty()) {
    gui::DrawEmptyState({ICON_MD_FILTER_ALT_OFF, "No matching catalog entries",
                         "No sheets or assets match the current filter.",
                         "Clear filter", clear_filters, true});
  } else if (browser.show_thumbnails && !filter.palettes_only) {
    DrawCatalogGrid(browser, matching_indices);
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
    return false;
  const auto assembled = EnsureAssetPreview(browser);
  if (!assembled.ok()) {
    ImGui::TextWrapped("Asset preview unavailable: %s",
                       std::string(assembled.message()).c_str());
    return false;
  }
  return true;
}

void DrawBoundReference(const CatalogTileBrowserState& browser,
                        bool planning = false,
                        gui::CatalogArtDragPayload* picked = nullptr) {
  const auto& shelves = LocalPainterCatalogs();
  // Match the project shelf accepted by Plan Art even with a separate HOME.
  // A manually browsed catalog with the same basename is not a project shelf.
  const std::filesystem::path loaded_catalog(browser.loaded_path);
  if (loaded_catalog.filename() == "01.catalog.json") {
    const bool local =
        std::any_of(shelves.begin(), shelves.end(),
                    [&](const auto& s) { return s.path == loaded_catalog; });
    if (local || browser.loaded_path == browser.project_art_catalog_path) {
      std::error_code ec;
      const auto catalog = std::filesystem::canonical(loaded_catalog, ec);
      if (!ec && catalog.filename() == "01.catalog.json")
        DrawGardenStudy(catalog, planning ? &browser : nullptr, picked);
    }
  }
}
}  // namespace

bool OpenPlanningSelection(const CatalogTileBrowserState& from,
                           CatalogTileBrowserState& to) {
  if (&from == &to)
    return false;
  // The tab draws immediately after this explicit request. Even a refused
  // crop must keep its explanation instead of opening a default shelf.
  to.default_attempted = true;
  if (to.pending || to.object_pending || to.placement) {
    to.status = "Finish or cancel the current preview before opening plan art.";
    return false;
  }
  const auto* src = SelectedSource(from);
  if (!src || !from.asset_preview || from.loaded_path.empty()) {
    to.status = "Select a planning asset first.";
    return false;
  }
  // A failed handoff leaves the other editor's selected shelf, page,
  // filters and crop intact. Decode once, then publish that exact snapshot.
  auto pages = LoadCatalogSheetSources(from.loaded_path);
  if (!pages.ok()) {
    to.status =
        "Could not open planning art. " + std::string(pages.status().message());
    return false;
  }
  CatalogTileBrowserState next;
  next.sources = std::move(*pages);
  for (size_t i = 0; i < next.sources.size(); ++i) {
    const auto& candidate = next.sources[i];
    if (candidate.id != src->id || candidate.asset_id != src->asset_id ||
        candidate.page != src->page)
      continue;
    ResetSourceSelection(next, static_cast<int>(i));
    if (!next.asset_preview) {
      to.status = "Could not preview the requested source. Selection retained.";
      return false;
    }
    const auto& a = *from.asset_preview;
    const auto& b = *next.asset_preview;
    const auto& crop = from.art_selection;
    if (a.width != b.width || a.height != b.height || a.bpp != b.bpp ||
        a.indexed_pixels != b.indexed_pixels || a.palette != b.palette ||
        a.rgba_pixels != b.rgba_pixels || a.is_rgba != b.is_rgba ||
        a.rgba_source_loaded != b.rgba_source_loaded ||
        a.page_ids != b.page_ids || a.source_cells != b.source_cells ||
        crop.x < 0 || crop.y < 0 || crop.width <= 0 || crop.height <= 0 ||
        crop.x > b.width - crop.width || crop.y > b.height - crop.height) {
      to.status = "The artwork or crop changed. Select the crop again.";
      return false;
    }
    auto palettes = LoadCatalogPreviewPalettes(from.loaded_path);
    if (!palettes.ok()) {
      to.status = "Check the source palettes. Selection retained.";
      return false;
    }
    CancelCatalogArtPreview(to);
    to.thumbnails.clear();
    to.sources = std::move(next.sources);
    to.palettes = std::move(*palettes);
    to.loaded_path = to.path = from.loaded_path;
    to.source = next.source;
    to.selected.clear();
    to.last_source_tile = to.drag_start = -1;
    to.art_drag_x = to.art_drag_y = -1;
    to.art_right_drag_x = to.art_right_drag_y = -1;
    to.nudge_bbox = next.nudge_bbox;
    to.nudge_symmetry_mode = next.nudge_symmetry_mode;
    to.mirror_h_preview = next.mirror_h_preview;
    to.mirror_v_preview = next.mirror_v_preview;
    to.active_sheet_size = next.active_sheet_size;
    to.asset_cache_id = std::move(next.asset_cache_id);
    to.palette = b.palette.empty() ? -1 : -3;
    to.asset_preview = std::move(next.asset_preview);
    to.status = "Planning crop selected.";
    RegisterOpenShelf(to);
    InvalidateCatalogArtPayloadCache();
    to.search = from.search;
    to.kind_filter = from.kind_filter;
    to.category_filter = from.category_filter;
    to.group_filter = from.group_filter;
    to.show_thumbnails = from.show_thumbnails;
    to.art_selection = crop;
    return true;
  }
  to.status = "The selected asset is no longer on this shelf.";
  return false;
}

void DrawPlanningCatalog(CatalogTileBrowserState& browser) {
  DrawPlanningCatalog(browser, nullptr);
}

void DrawPlanningCatalog(CatalogTileBrowserState& browser,
                         gui::CatalogArtDragPayload* picked) {
  DrawPlanningCatalog(browser, picked, CatalogDestination::kMap);
}

void DrawPlanningCatalog(CatalogTileBrowserState& browser,
                         gui::CatalogArtDragPayload* picked,
                         CatalogDestination destination) {
  const bool object = destination == CatalogDestination::kObject;
  if (picked)
    *picked = {};
  gui::AutoWidgetScope widgets(object ? "Dungeon/Object Art"
                                      : "Overworld/Art Catalog");
  if (!browser.default_attempted) {
    browser.default_attempted = true;
    browser.show_thumbnails = true;
    if (!browser.project_art_catalog_path.empty())
      (void)LoadCatalogTileBrowser(browser, browser.project_art_catalog_path);
    else if (browser.sources.empty() && browser.path.empty()) {
      for (const auto& shelf : LocalPainterCatalogs()) {
        if (shelf.path.filename() == "01.catalog.json") {
          (void)LoadCatalogTileBrowser(browser, shelf.path.string());
          break;
        }
      }
    }
  }
  DrawShelfPicker(browser);
  DrawBoundReference(browser, /*planning=*/true, picked);
  if (browser.sources.empty() || ImGui::CollapsingHeader("Catalog files")) {
    if (gui::AutoButton("Browse catalog")) {
      util::FileDialogOptions options;
      options.filters.push_back({"Graphics catalog", "json"});
      const auto path = util::FileDialogWrapper::ShowOpenFileDialog(options);
      if (!path.empty() && LoadCatalogTileBrowser(browser, path).ok())
        ClearCatalogFilters(browser);
    }
    const bool retry_project = browser.loaded_path.empty() &&
                               !browser.project_art_catalog_path.empty();
    if (retry_project || !browser.loaded_path.empty()) {
      const char* label =
          retry_project ? "Retry project catalog" : "Reload shelf";
      const float right =
          ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
      if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
              ImGui::CalcTextSize(label).x +
              2 * ImGui::GetStyle().FramePadding.x <=
          right)
        ImGui::SameLine();
      if (gui::AutoButton(label)) {
        const auto path = retry_project ? browser.project_art_catalog_path
                                        : browser.loaded_path;
        (void)LoadCatalogTileBrowser(browser, path);
      }
    }
  }
  if (!browser.status.empty())
    ImGui::TextWrapped("%s", browser.status.c_str());
  if (browser.sources.empty()) {
    ImGui::TextWrapped("Open a catalog JSON to browse artwork.");
    return;
  }
  if (!DrawAssetPicker(browser, /*planning=*/true))
    return;
  Colors colors{};
  const auto& image = *browser.asset_preview;
  for (size_t i = 0; i < colors.size(); ++i) {
    const int level =
        std::min(255, static_cast<int>(i) * 255 / ((1 << image.bpp) - 1));
    colors[i] = i < image.palette.size()
                    ? Bgr555Color(image.palette[i])
                    : PackRgbaU32(level, level, level, 255);
  }
  DrawLogicalAsset(browser, colors, CatalogUse::kPlan, picked, object);
}

void DrawCatalogTileBrowser(CatalogTileBrowserState& browser,
                            GraphicsEditorState& destination,
                            UndoManager* undo_manager,
                            const std::string& destination_usage) {
  gui::AutoWidgetScope widgets("Graphics/Catalog");
  if (!browser.default_attempted) {
    browser.default_attempted = true;
    if (browser.sources.empty() && browser.path.empty()) {
      if (!browser.project_art_catalog_path.empty()) {
        // Keep the configured source and its error visible. A different
        // library may contain the same IDs. Bundled Minish remains explicit.
        browser.path = browser.project_art_catalog_path;
        (void)LoadCatalogTileBrowser(browser, browser.project_art_catalog_path);
      } else {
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
  // A failed shelf switch retains the old library. Never resolve a new
  // request against it, even when both shelves contain the same asset ID.
  const auto focus = ConsumeCatalogTileBrowserFocusRequest();
  if (focus && (focus->catalog_path.empty() ||
                focus->catalog_path == browser.loaded_path ||
                LoadCatalogTileBrowser(browser, focus->catalog_path).ok())) {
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
  DrawShelfPicker(browser);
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

  DrawBoundReference(browser);
  if (browser.sources.empty() || ImGui::CollapsingHeader("Catalog files")) {
    ImGui::TextDisabled("Catalog JSON");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##CatalogJsonPath", "references.catalog.json",
                                 &browser.path))
      browser.pending.reset();
    gui::AutoRegisterLastItem("input", "Catalog JSON");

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
      if (const auto bundled = AssetLoader::FindAssetFile(
              "graphics/catalog/minish/catalog.json");
          bundled.ok()) {
        same_line_if_fits("Bundled Minish");
        if (gui::AutoButton("Bundled Minish")) {
          browser.path = bundled->string();
          (void)LoadCatalogTileBrowser(browser, browser.path);
        }
      }
    }
    if (!browser.loaded_path.empty())
      ImGui::TextWrapped("Loaded source: %s", browser.loaded_path.c_str());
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
  if (!DrawAssetPicker(browser))
    return;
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
  ImGui::TextUnformatted("Filter palettes");
  SizeCatalogSearch();
  ImGui::InputTextWithHint("##FilterPalettes", "ROM, walls, sprites, overworld",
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
    gui::AutoRegisterLastItem("button", "Clear palette search");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
      ImGui::SetTooltip("Clear palette filter (Esc)");
    }
  }
  const char* palette_label =
      browser.palette == -3   ? "Source asset palette"
      : browser.palette == -1 ? "Grayscale"
      : browser.palette == -2 ? "Destination palette"
                              : browser.palettes[browser.palette].label.c_str();
  SizeCatalogCombo("Preview colors");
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
  std::array<uint32_t, 8> swatches{};
  std::copy_n(destination_colors.begin(), swatches.size(), swatches.begin());
  if (!destination_colors_available || browser.copy_palette != swatches) {
    if (browser.placement || browser.pending)
      browser.status = "Destination colors changed. Preview the copy again.";
    browser.placement.reset();
    browser.pending.reset();
    browser.copy_palette.reset();
    if (destination_colors_available)
      browser.copy_palette = swatches;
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
  DrawUseOnMapSection(browser, source, destination, on_sheet_click);
  const auto sheet = destination.current_sheet_id;
  if (sheet != browser.destination_sheet) {
    browser.pending.reset();
    CancelCatalogArtPreview(browser);
    return;  // A linked sheet jump changed the palette after it was resolved.
  }
  const bool two_bit = zelda3::GetGfxSheetStorageKind(sheet) ==
                       zelda3::GfxSheetStorageKind::kCompressed2bpp;
  if (destination.active_scratch_asset_id || two_bit) {
    browser.pending.reset();
    browser.placement.reset();
    ImGui::TextWrapped("%s",
                       destination.active_scratch_asset_id
                           ? "Scratch is active. Select a sheet for tile copy."
                           : "This sheet is 2bpp. Tile copy needs 3bpp.");
  }
  const auto world = CanEditOosgWorldSheet(destination, sheet)
                         ? std::optional{destination.oosg_edit_world}
                         : std::nullopt;
  if ((browser.pending && browser.pending->destination_world != world) ||
      (browser.placement &&
       browser.placement->copy.destination_world != world)) {
    browser.pending.reset();
    browser.placement.reset();
    browser.status = "Destination world changed. Preview again.";
  }
  const auto rom_sheet_depth = ValidateCatalogSourceForRomSheet(source);
  if (rom_sheet_depth.ok())
    ImGui::TextWrapped(
        "Apply replaces the existing source tiles. Objects sharing those "
        "tiles will also show the new artwork.");
  else
    ImGui::TextWrapped("%s", std::string(rom_sheet_depth.message()).c_str());
  DrawLogicalAsset(browser, colors, CatalogUse::kGraphics);
  if (destination_colors_available && !destination.active_scratch_asset_id &&
      !two_bit) {
    DrawPlacementReview(browser, destination, destination_colors,
                        destination_usage, undo_manager);
  }
  if (destination.source_context) {
    const auto& context = *destination.source_context;
    if (context.query_tile_users && destination.SourceTarget()) {
      ImGui::TextWrapped("%s", destination.SourceTarget()->label.c_str());
      ImGui::TextWrapped(
          "Preview shows the selected layer alone. Shared pixels also change "
          "in other views.");
      DrawSurfaceUsers(destination);
    }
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
        destination.active_scratch_asset_id.has_value() ||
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
      } else if (destination.active_scratch_asset_id) {
        ImGui::SetTooltip("Return to the object's sheet before trying art.");
      } else if (!destination.source_context) {
        ImGui::SetTooltip("Open an object's graphics source first.");
      } else {
        ImGui::SetTooltip(
            "Current object context does not support staged previews.");
      }
    }
  }
  if (browser.object_pending) {
    DrawObjectTransferDetails(browser);
    const bool reviewed = DrawStagedPreview(browser);
    {
      const bool apply_is_disabled =
          !reviewed || !undo_manager || destination.selection.is_floating;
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
            !reviewed ? "View the object preview before applying."
            : destination.selection.is_floating
                ? "Commit or cancel the floating pixel selection before "
                  "applying."
                : "Undo history is unavailable for applying imported art.");
      }
    }
    same_line_if_fits("Cancel imported art");
    if (gui::AutoButton("Cancel imported art")) {
      CancelCatalogArtPreview(browser);
      browser.status =
          "Detached candidate canceled; destination pixels were unchanged.";
    }
  }
  if (!destination_colors_available || destination.active_scratch_asset_id ||
      two_bit)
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
  // ImGui updates the drag maximum only while down. Count the release
  // displacement too, but never convert a click or jitter into a rectangle.
  const auto& io = ImGui::GetIO();
  bool released_drag = false;
  if (browser.drag_start >= 0 && hovered_source >= 0 &&
      ImGui::IsItemDeactivated() &&
      ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    const auto start = io.MouseClickedPos[ImGuiMouseButton_Left];
    const float dx = io.MousePos.x - start.x;
    const float dy = io.MousePos.y - start.y;
    const float held = io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Left];
    const float distance = std::max(held, dx * dx + dy * dy);
    released_drag = distance > 0 &&
                    distance >= io.MouseDragThreshold * io.MouseDragThreshold;
  }
  if (browser.drag_start >= 0 && hovered_source >= 0 &&
      (ImGui::IsMouseDragging(ImGuiMouseButton_Left) || released_drag)) {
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
  same_line_if_fits("Clear selection");
  if (gui::AutoButton("Clear selection")) {
    browser.selected.clear();
    browser.last_source_tile = browser.drag_start = -1;
    browser.pending.reset();
  }
  if (!browser.selected.empty()) {
    // A source page may be packed in a different order from the artwork.
    const auto& page = *SelectedSource(browser);
    const auto& key = page.asset_id.empty() ? page.id : page.asset_id;
    const auto crop = CatalogPageDragCrop(page, browser.selected);
    if (!crop.ok()) {
      ImGui::TextWrapped("%s", std::string(crop.status().message()).c_str());
    } else if (!CatalogDragIdentityFits(browser.loaded_path, key)) {
      ImGui::TextWrapped(
          "Check the catalog path and source ID before dragging.");
    } else {
      ImGui::Button(absl::StrFormat(ICON_MD_DRAG_INDICATOR " Drag %dx%d Tiles",
                                    crop->width / 8, crop->height / 8)
                        .c_str());
      gui::BeginCatalogArtDragSource(
          browser.loaded_path.c_str(), key.c_str(), crop->x, crop->y,
          crop->width, crop->height, page.bpp, &browser, page.title.c_str());
    }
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
        if (const auto check = CheckCopy(browser, true); !check.ok()) {
          browser.pending.reset();
          browser.status = std::string(check.message());
          return;
        }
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
          const auto bind = BindCatalogDestination(*plan, destination);
          if (!bind.ok()) {
            browser.status = std::string(bind.message());
            return;
          }
          browser.page_review = {};
          browser.pending = std::move(*plan);
          browser.status = "Review the changed tiles before applying.";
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
    DrawCopyDetails(browser, destination, *browser.pending, destination_colors,
                    true);
    DrawSheet("##CatalogAfterPixels", browser.pending->after_pixels,
              destination_colors, target_tiles, nullptr,
              browser.show_hover_details_, &browser.page_review);
    const bool replaces = DrawReplacementSummary(*browser.pending);
    const bool reviewed =
        ReviewedSheetChanges(browser.page_review, *browser.pending);
    bool apply = false;
    {
      gui::DisabledScope blocked(!reviewed || !undo_manager ||
                                 destination.selection.is_floating);
      apply =
          gui::AutoButton(replaces ? "Replace tile art" : "Apply tile copy");
    }
    if (apply && reviewed) {
      if (const auto check = CheckCopy(browser, true); !check.ok()) {
        browser.pending.reset();
        browser.status = std::string(check.message());
        return;
      }
      const auto result =
          ApplyCatalogTileTransfer(*browser.pending, destination, undo_manager);
      browser.status = !result.ok() ? std::string(result.message())
                       : browser.pending->changed_tiles.empty()
                           ? "No pixels changed; no undo step was added."
                           : "Copied tiles. Undo restores prior pixels.";
      browser.pending.reset();
    }
    same_line_if_fits("Cancel copy");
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
