#include "app/editor/graphics/sheet_browser_panel.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <vector>
#include "app/editor/graphics/link_sprite_panel.h"
#include "app/gfx/util/zspr_loader.h"
#include "zelda3/graphics/project_graphics_asset_catalog.h"

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/graphics/graphics_association_links.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/graphics_usage_palette.h"
#include "app/editor/graphics/palette_controls_panel.h"
#include "app/editor/graphics/usage_preview.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/color.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/graphics_sheet_labels.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/file_util.h"
#include "util/indexed_png.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_consumers.h"
#include "zelda3/gfx_sheet_png.h"
#include "zelda3/resource_labels.h"

namespace yaze {
namespace editor {

namespace {

std::string ToLowerCopy(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return text;
}

void DrawEllipsizedText(ImDrawList* draw, ImVec2 pos, float max_width,
                        ImU32 color, const std::string& text) {
  if (!draw || max_width <= 2.0f || text.empty()) {
    return;
  }
  const ImVec2 full_sz = ImGui::CalcTextSize(text.c_str());
  if (full_sz.x <= max_width) {
    draw->AddText(pos, color, text.c_str());
    return;
  }
  const float ellipsis_w = ImGui::CalcTextSize("...").x;
  const float clip_right = pos.x + std::max(0.0f, max_width - ellipsis_w);
  draw->PushClipRect(pos, ImVec2(clip_right, pos.y + full_sz.y + 2.0f), true);
  draw->AddText(pos, color, text.c_str());
  draw->PopClipRect();
  if (max_width >= ellipsis_w) {
    draw->AddText(ImVec2(clip_right, pos.y), color, "...");
  }
}

void DrawPillBadge(ImDrawList* draw, ImVec2 pos, const std::string& label,
                   ImU32 bg_col, ImU32 text_col) {
  const ImVec2 sz = ImGui::CalcTextSize(label.c_str());
  const float pad_x = 5.0f;
  const float pad_y = 1.0f;
  const ImVec2 max_pt(pos.x + sz.x + pad_x * 2.0f, pos.y + sz.y + pad_y * 2.0f);
  draw->AddRectFilled(pos, max_pt, bg_col, 3.0f);
  draw->AddText(ImVec2(pos.x + pad_x, pos.y + pad_y), text_col, label.c_str());
}

float CalcPillBadgeWidth(const std::string& label) {
  return ImGui::CalcTextSize(label.c_str()).x + 10.0f;
}

ImVec4 BadgeToneFill(SheetCardBadgeTone tone) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  switch (tone) {
    case SheetCardBadgeTone::kAccent:
      return gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.90f));
    case SheetCardBadgeTone::kInfo:
      return gui::ConvertColorToImVec4(theme.info.WithAlpha(0.88f));
    case SheetCardBadgeTone::kSuccess:
      return gui::ConvertColorToImVec4(theme.success.WithAlpha(0.88f));
    case SheetCardBadgeTone::kWarning:
      return gui::ConvertColorToImVec4(theme.warning.WithAlpha(0.90f));
    case SheetCardBadgeTone::kError:
      return gui::ConvertColorToImVec4(theme.error.WithAlpha(0.90f));
    case SheetCardBadgeTone::kNeutral:
      return ImGui::GetStyleColorVec4(ImGuiCol_FrameBgActive);
  }
  return ImGui::GetStyleColorVec4(ImGuiCol_FrameBgActive);
}

ImU32 BadgeToneTextU32(SheetCardBadgeTone tone, const ImVec4& fill) {
  if (tone == SheetCardBadgeTone::kNeutral) {
    return ImGui::GetColorU32(ImGuiCol_TextDisabled);
  }
  return ImGui::ColorConvertFloat4ToU32(
      gui::TextColorForFill(fill, ImGui::GetStyleColorVec4(ImGuiCol_Text),
                            ImGui::GetStyleColorVec4(ImGuiCol_WindowBg)));
}

struct SheetCardMetrics {
  float header_h = 0.0f;
  float footer_h = 0.0f;
  // Padding (top 3 + bottom 3) + 2 vertical item gaps (2 + 2) + 1px canvas border.
  static constexpr float kVerticalChromeExtra = 11.0f;
  float total_chrome_h() const {
    return header_h + footer_h + kVerticalChromeExtra;
  }
};

SheetCardMetrics ComputeSheetCardMetrics(float thumb_width) {
  const float line_h = ImGui::GetTextLineHeight();
  // Keep the clipper and the child on one measured stride at every zoom.
  const float lines =
      std::clamp(std::ceil(30.0f * line_h / std::max(1.0f, thumb_width - 4.0f)),
                 2.0f, 5.0f);
  return {
      .header_h = std::max(18.0f, line_h + 4.0f),
      .footer_h = lines * line_h + 6.0f,
  };
}

ImVec4 SemanticCategoryColor(SheetSemanticCategory category) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  switch (category) {
    case SheetSemanticCategory::kDungeonWallFloor:
      return gui::ConvertColorToImVec4(theme.info.WithAlpha(0.86f));
    case SheetSemanticCategory::kOverworldTerrain:
      return gui::ConvertColorToImVec4(theme.success.WithAlpha(0.86f));
    case SheetSemanticCategory::kSprite:
      return gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.88f));
    case SheetSemanticCategory::kHudFontMenu:
      return gui::ConvertColorToImVec4(theme.secondary.WithAlpha(0.86f));
    case SheetSemanticCategory::kAnimated:
      return gui::ConvertColorToImVec4(theme.warning.WithAlpha(0.88f));
    case SheetSemanticCategory::kCustomOracle: {
      ImVec4 col = gui::GetPrimaryVec4();
      col.w = 0.90f;
      return col;
    }
  }
  return gui::GetPrimaryVec4();
}

std::optional<uint16_t> TryParsePureHexSheetId(std::string_view raw) {
  while (!raw.empty() &&
         std::isspace(static_cast<unsigned char>(raw.front()))) {
    raw.remove_prefix(1);
  }
  while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) {
    raw.remove_suffix(1);
  }
  if (raw.empty()) {
    return std::nullopt;
  }
  if (raw.front() == '$') {
    raw.remove_prefix(1);
  } else if (raw.size() >= 2 && raw[0] == '0' &&
             (raw[1] == 'x' || raw[1] == 'X')) {
    raw.remove_prefix(2);
  }
  if (raw.empty() || raw.size() > 2) {
    return std::nullopt;
  }
  unsigned int value = 0;
  for (unsigned char c : raw) {
    if (!std::isxdigit(c)) {
      return std::nullopt;
    }
    value *= 16;
    if (c >= '0' && c <= '9') {
      value += static_cast<unsigned int>(c - '0');
    } else {
      value += static_cast<unsigned int>(std::tolower(c) - 'a' + 10);
    }
  }
  if (value >= gfx::kGraphicsSheetCapacity) {
    return std::nullopt;
  }
  return static_cast<uint16_t>(value);
}

int ResolveSheetSubsetSize(SheetBrowserPanel::ThumbnailDragMode mode,
                           bool shift_held, bool alt_held) {
  if (shift_held && !alt_held) {
    return 8;
  }
  if (alt_held && !shift_held) {
    return 16;
  }
  if (shift_held && alt_held) {
    return mode == SheetBrowserPanel::ThumbnailDragMode::kTile8 ? 8 : 16;
  }
  switch (mode) {
    case SheetBrowserPanel::ThumbnailDragMode::kTile8:
      return 8;
    case SheetBrowserPanel::ThumbnailDragMode::kBlock16:
      return 16;
    case SheetBrowserPanel::ThumbnailDragMode::kSheet:
      return 0;
  }
  return 0;
}

std::pair<int, int> SnapSheetSubsetOrigin(ImVec2 screen_pos, ImVec2 bmp_min,
                                          ImVec2 bmp_size, int subset_size) {
  const int snap = subset_size == 16 ? 16 : 8;
  const float safe_w = std::max(1.0f, bmp_size.x);
  const float safe_h = std::max(1.0f, bmp_size.y);
  const float norm_x =
      std::clamp((screen_pos.x - bmp_min.x) / safe_w, 0.0f, 0.9999f);
  const float norm_y =
      std::clamp((screen_pos.y - bmp_min.y) / safe_h, 0.0f, 0.9999f);
  const int raw_px = std::clamp(static_cast<int>(norm_x * 128.0f), 0, 127);
  const int raw_py = std::clamp(static_cast<int>(norm_y * 32.0f), 0, 31);
  const int snapped_x = std::clamp((raw_px / snap) * snap, 0, 128 - snap);
  const int snapped_y = std::clamp((raw_py / snap) * snap, 0, 32 - snap);
  return {snapped_x, snapped_y};
}

}  // namespace

SheetBrowserPanel::~SheetBrowserPanel() {
  if (owned_preview_cache_) {
    owned_preview_cache_->Clear();
  }
}

CustomGfxPreviewCache& SheetBrowserPanel::PreviewCache() {
  if (external_preview_cache_ != nullptr) {
    return *external_preview_cache_;
  }
  if (!owned_preview_cache_) {
    owned_preview_cache_ = std::make_unique<CustomGfxPreviewCache>();
  }
  return *owned_preview_cache_;
}

void SheetBrowserPanel::Initialize() {
  // Initialize with sensible defaults
  thumbnail_scale_ = 2.0f;
  columns_ = 2;
  thumbnail_canvas_.SetWheelZoomEnabled(false);
}

void SheetBrowserPanel::Draw(bool* p_open) {
  // WindowContent interface - delegate to existing Update() logic
  (void)Update();
}

absl::Status SheetBrowserPanel::Update() {
  const std::optional<zelda3::GfxSheetWindowWorld> desired_inventory_world =
      (state_ != nullptr && game_data_ != nullptr &&
       game_data_->gfx_sheet_window.has_value())
          ? std::optional<zelda3::GfxSheetWindowWorld>(state_->oosg_edit_world)
          : std::nullopt;
  if (rom_ != inventory_rom_ ||
      inventory_window_world_ != desired_inventory_world ||
      (!inventory_.has_value() && inventory_error_.empty())) {
    RefreshInventory();
  }
  if (rom_ != nullptr && rom_->is_loaded() && !default_palettes_seeded_ &&
      state_ != nullptr && state_->game_data != nullptr &&
      gfx::Arena::Get().gfx_sheets_owner() == state_->game_data) {
    // A source jump or manual choice can suppress the first seed. Retry
    // when the browser is free, preserving explicit per-sheet previews.
    if ((!state_->source_context ||
         state_->source_context->owner != state_->game_data) &&
        !state_->browser_palette.has_value()) {
      SeedBrowserDefaultPalettes(*state_, inventory_, sheet_associations(),
                                 palette_catalog());
      default_palettes_seeded_ = true;
    }
  }
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  catalog_browser_.project_art_catalog_path =
      (project && !project->art_catalog_file.empty())
          ? project->GetAbsolutePath(project->art_catalog_file)
          : std::string();
  DrawSourceContextBanner();
  DrawPendingSave();
  DrawSharedSheetWarning();
  if (ImGui::BeginTabBar("##SheetBrowserTabs",
                         ImGuiTabBarFlags_FittingPolicyScroll)) {
    if (pending_select_custom_sheets_tab_)
      collection_ = Collection::Custom;
    const auto flags = (pending_select_custom_sheets_tab_ || focus_search_)
                           ? ImGuiTabItemFlags_SetSelected
                           : ImGuiTabItemFlags_None;
    const bool show_sheets = ImGui::BeginTabItem(
        absl::StrFormat("%s###Sheets", tr("Graphics")).c_str(), nullptr, flags);
    gui::AutoRegisterLastItem("tab", "Graphics");
    if (show_sheets) {
      pending_select_custom_sheets_tab_ = false;
      EnsureCustomManifestLoaded();
      DrawSearchBar();
      if (collection_ == Collection::Sheets) {
        DrawSheetGrid();
      } else {
        if (ImGui::BeginChild("##CustomSheetsTab", ImVec2(0, 0))) {
          if (collection_ == Collection::Outfits)
            DrawOutfits();
          else
            DrawCustomSheetsTab();
        }
        ImGui::EndChild();
      }
      ImGui::EndTabItem();
    }
    const auto art_flags =
        (state_->open_plan_art || HasCatalogTileBrowserFocusRequest())
            ? ImGuiTabItemFlags_SetSelected
            : ImGuiTabItemFlags_None;
    const bool show_art = ImGui::BeginTabItem(
        absl::StrFormat("%s###ArtCatalog", tr("Art Catalog")).c_str(), nullptr,
        art_flags);
    gui::AutoRegisterLastItem("tab", "Art Catalog");
    if (show_art) {
      if (ImGui::BeginChild("##CatalogTileTransfer", ImVec2(0, 0))) {
        if (state_->open_plan_art && !HasCatalogTileBrowserFocusRequest()) {
          auto open = std::move(state_->open_plan_art);
          state_->open_plan_art = {};
          open(catalog_browser_);
        }
        if (state_->back_to_overworld && ImGui::SmallButton("Back to map")) {
          auto back = state_->back_to_overworld;
          back();
        }
        DrawCatalogTileBrowser(catalog_browser_, *state_, undo_manager_,
                               SheetUsageSummary(state_->current_sheet_id));
      }
      ImGui::EndChild();
      ImGui::EndTabItem();
    }
    const ImGuiTabItemFlags details_flags = pending_select_details_tab_
                                                ? ImGuiTabItemFlags_SetSelected
                                                : ImGuiTabItemFlags_None;
    pending_select_details_tab_ = false;
    const bool show_details = ImGui::BeginTabItem(
        absl::StrFormat("%s###Details", tr("Inspector")).c_str(), nullptr,
        details_flags);
    gui::AutoRegisterLastItem("tab", "Details");
    if (show_details) {
      ImGui::BeginChild("##SheetDetails", ImVec2(0, 0));
      DrawActiveCustomDetails();
      DrawSelectedSheetInfo();
      // DrawPngTransfer owns its collapsing "PNG export and import" header.
      DrawPngTransfer(state_->current_sheet_id);
      ImGui::EndChild();
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  return absl::OkStatus();
}

void SheetBrowserPanel::NotifyCustomSheetSynced(const std::string& asset_id,
                                                size_t page_index) {
  PreviewCache().InvalidatePage(asset_id, page_index);
}

void SheetBrowserPanel::DrawSourceContextBanner() {
  const auto active_custom =
      active_custom_sheet_query_ ? active_custom_sheet_query_() : std::nullopt;
  if (active_custom.has_value()) {
    EnsureCustomManifestLoaded();
    std::string label = active_custom->first;
    int bpp = 4;
    size_t total_pages = 1;
    if (custom_manifest_.has_value()) {
      for (const auto& candidate : custom_manifest_->assets) {
        if (candidate.id == active_custom->first) {
          label = candidate.label;
          bpp = candidate.bpp;
          total_pages = std::max<size_t>(1, candidate.pages.size());
          break;
        }
      }
    }
    ImGui::TextColored(gui::GetPrimaryVec4(), "[Custom %dbpp]", bpp);
    ImGui::SameLine();
    ImGui::TextDisabled("%s · Pg %zu/%zu", label.c_str(),
                        active_custom->second + 1, total_pages);
  } else if (const auto* src =
                 state_ != nullptr ? state_->SourceTarget() : nullptr;
             src != nullptr && src->is_4bpp_preview) {
    ImGui::TextColored(gui::GetPrimaryVec4(), "%s", src->FormatBadge().c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", src->label.c_str());
  } else if (state_ != nullptr && state_->active_scratch_asset_id.has_value()) {
    ImGui::TextColored(gui::GetPrimaryVec4(), "[Scratch]");
    ImGui::SameLine();
    ImGui::TextDisabled("%s", tr("Editing detached scratch asset"));
  } else if (state_ != nullptr) {
    const uint16_t sheet_id = state_->current_sheet_id;
    const SheetClassification cls = ClassifyGraphicsSheet(
        sheet_id, game_data_, inventory_, sheet_associations());
    const auto& arena_sheets = gfx::Arena::Get().gfx_sheets();
    const gfx::Bitmap* active_bmp =
        sheet_id < arena_sheets.size() && arena_sheets[sheet_id].is_active()
            ? &arena_sheets[sheet_id]
            : nullptr;
    const SheetSourceOrigin origin = ResolveSourceOrigin(sheet_id);
    std::string source_sha1;
    const SheetRomSyncState rom_sync =
        ResolveRomSyncState(sheet_id, origin, &source_sha1);
    const SheetCardPresentation card =
        BuildCardPresentation(sheet_id, cls, active_bmp);
    const auto* preview_sel = state_->PreviewPalette(sheet_id);
    const auto* src_target = state_->SourceTarget();
    const bool high_half =
        (preview_sel != nullptr && preview_sel->half_offset >= 8) ||
        (src_target != nullptr && src_target->IsHighHalf3bpp());
    const bool is_shared_global = sheet_id < 0xDF;
    if (!card.footer_label.empty())
      ImGui::TextWrapped("%s", card.footer_label.c_str());
    const bool compact_banner = ImGui::GetContentRegionAvail().x < 340.0f;
    ImGui::TextColored(SemanticCategoryColor(cls.category), "[%s]",
                       cls.short_badge.c_str());
    ImGui::SameLine(0.0f, 4.0f);
    if (compact_banner) {
      ImGui::TextDisabled("%s · %s", card.id_text.c_str(),
                          card.bpp_text.c_str());
    } else {
      ImGui::TextDisabled("Sheet %s · %s", card.id_text.c_str(),
                          cls.bpp_label.c_str());
    }
    if (!card.source_badge.empty()) {
      ImGui::SameLine(0.0f, 4.0f);
      ImGui::TextColored(BadgeToneFill(card.source_tone), "[%s]",
                         card.source_badge.c_str());
    }
    if (!card.state_badge.empty()) {
      ImGui::SameLine(0.0f, 4.0f);
      ImGui::TextColored(BadgeToneFill(card.state_tone), "[%s]",
                         card.state_badge.c_str());
    }
    if (ImGui::IsItemHovered()) {
      const std::string sheet_name = SheetLabel(sheet_id);
      std::string extra;
      if (origin.is_source_backed_in_plane) {
        extra = absl::StrFormat(
            "\nSource: %s (%s)\nROM Sync: %s", origin.source_filename,
            SheetSourceFormatLabel(origin.format), SheetRomSyncLabel(rom_sync));
      } else if (origin.has_source_in_other_worlds) {
        extra = absl::StrFormat("\nSource: %s", card.provenance_summary);
      }
      ImGui::SetTooltip(
          "Sheet $%02X (%d)%s\nRole: %s\nFormat: %s %s (%s)%s", sheet_id,
          sheet_id,
          sheet_name.empty() ? ""
                             : absl::StrFormat(" — %s", sheet_name).c_str(),
          cls.label.c_str(), cls.bpp_label.c_str(),
          high_half ? "Hi (8–15)" : "Lo (0–7)",
          is_shared_global ? "Shared Global $00–$DE" : "Isolated OOSG $DF–$FE",
          extra.c_str());
    }
  }
  gui::AutoRegisterLastItem("text", "Browser active source badge");
  const float btn_w = ImGui::CalcTextSize("Hover Details").x +
                      ImGui::GetStyle().FramePadding.x * 2.0f;
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + btn_w <=
      row_right) {
    ImGui::SameLine();
  }
  {
    gui::StyleVarGuard compact_pad(
        ImGuiStyleVar_FramePadding,
        ImVec2(ImGui::GetStyle().FramePadding.x, 0.0f));
    if (gui::ToggleButton("Hover Details##SheetBrowserHoverDetails",
                          show_hover_details_)) {
      show_hover_details_ = !show_hover_details_;
    }
  }
  HOVER_HINT(
      "Show magnified preview & inspector tooltips on hover (or hold Alt to "
      "peek)");
}

void SheetBrowserPanel::DrawActiveCustomDetails() {
  const auto active_custom =
      active_custom_sheet_query_ ? active_custom_sheet_query_() : std::nullopt;
  const std::string lookup_id = active_custom.has_value()
                                    ? active_custom->first
                                    : selected_custom_asset_id_;
  if (lookup_id.empty()) {
    return;
  }
  EnsureCustomManifestLoaded();
  if (!custom_manifest_.has_value()) {
    return;
  }
  const core::CustomGfxAsset* asset = nullptr;
  for (const auto& candidate : custom_manifest_->assets) {
    if (candidate.id == lookup_id) {
      asset = &candidate;
      break;
    }
  }
  if (asset == nullptr) {
    return;
  }
  if (!ImGui::CollapsingHeader(
          absl::StrFormat("Custom Asset: %s###ActiveCustomDetails",
                          asset->label.c_str())
              .c_str(),
          ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  ImGui::TextColored(gui::GetPrimaryVec4(), "[Custom %dbpp]", asset->bpp);
  ImGui::SameLine();
  ImGui::TextDisabled(
      "ID: %s | Category: %s", asset->id.c_str(),
      asset->category.empty() ? "Uncategorized" : asset->category.c_str());
  ImGui::TextDisabled("Size: %dx%d | Pages: %zu", asset->sheet_width,
                      asset->sheet_height,
                      std::max<size_t>(1, asset->pages.size()));
  if (active_custom.has_value()) {
    ImGui::TextDisabled("Active page: %zu/%zu", active_custom->second + 1,
                        std::max<size_t>(1, asset->pages.size()));
  }
  if (!asset->palette_label.empty()) {
    ImGui::TextWrapped("Palette: %s", asset->palette_label.c_str());
  }
  if (!asset->yaze_4bpp_bin.empty()) {
    ImGui::TextWrapped("Planar BIN: %s", asset->yaze_4bpp_bin.c_str());
  }
  if (!asset->dma_budget.empty() || asset->max_bytes > 0) {
    ImGui::TextDisabled(
        "Budget: %s (%llu bytes max)",
        asset->dma_budget.empty() ? "unspecified" : asset->dma_budget.c_str(),
        static_cast<unsigned long long>(asset->max_bytes));
  }
  if (!asset->preview_poses.empty()) {
    ImGui::TextDisabled("Preview poses: %zu", asset->preview_poses.size());
  }
  if (!asset->associations.empty()) {
    ImGui::Separator();
    const auto select_sheet = [this](int sheet_id) {
      if (state_ && game_data_ && sheet_id >= 0 &&
          sheet_id < static_cast<int>(gfx::kGraphicsSheetCapacity) &&
          game_data_->sheet_store.HasSheet(sheet_id) &&
          game_data_->gfx_bitmaps[sheet_id].is_active()) {
        const uint16_t sid = static_cast<uint16_t>(sheet_id);
        state_->SelectSheet(sid);
        state_->requested_sheet_tab = sid;
        ApplyUsageDefaultPaletteIfNeeded(
            *state_, sid, inventory_, sheet_associations(), palette_catalog())
            .IgnoreError();
        return;
      }
      PublishAssociationJump(AssociationLinkKind::kSheet, sheet_id);
    };
    DrawAssociationLinkPills(
        "custom_maps", "Linked Maps", asset->associations.maps,
        AssociationLinkKind::kMap, "Jump to Overworld Map");
    DrawAssociationLinkPills(
        "custom_rooms", "Linked Rooms", asset->associations.rooms,
        AssociationLinkKind::kRoom, "Jump to Dungeon Room");
    DrawAssociationLinkPills(
        "custom_sprites", "Linked Sprites", asset->associations.sprites,
        AssociationLinkKind::kSprite, "Jump to Sprite Directory");
    DrawAssociationLinkPills(
        "custom_sheets", "Linked Sheets", asset->associations.sheets,
        AssociationLinkKind::kSheet, "Select Sheet", select_sheet);
    DrawPlanningTargetPills("custom_planning", "Planning Targets",
                            asset->associations.planning_targets);
  }
}

void SheetBrowserPanel::SetDataSources(
    Rom* rom, zelda3::GameData* game_data,
    std::function<const project::YazeProject*()> project_getter) {
  if (rom_ != rom || game_data_ != game_data) {
    catalog_browser_.pending.reset();
    custom_manifest_loaded_ = false;
    sheet_associations_.reset();
    palette_catalog_.reset();
    associations_project_key_.clear();
    spec_metadata_.clear();
    spec_notes_key_.clear();
    source_sha1_cache_.clear();
    source_sha1_cache_key_.clear();
    inventory_window_world_.reset();
    default_palettes_seeded_ = false;
  }
  rom_ = rom;
  game_data_ = game_data;
  project_getter_ = std::move(project_getter);
}

std::optional<uint8_t> SheetBrowserPanel::ActiveOosgWorldId() const {
  if (state_ == nullptr || OosgEditableWorldCount(*state_) <= 0) {
    return std::nullopt;
  }
  return static_cast<uint8_t>(state_->oosg_edit_world);
}

SheetSourceOrigin SheetBrowserPanel::ResolveSourceOrigin(
    uint16_t sheet_id) const {
  EnsureSpecNotesLoaded();
  return ResolveSheetSourceOrigin(
      sheet_id, game_data_, ActiveOosgWorldId(),
      spec_metadata_.empty() ? nullptr : &spec_metadata_);
}

std::string SheetBrowserPanel::CachedSourceSha1Short(
    uint16_t sheet_id, const SheetSourceOrigin& origin) const {
  if (!origin.is_source_backed_in_plane || origin.active_sheet == nullptr) {
    return {};
  }
  const std::string key =
      (game_data_ != nullptr && game_data_->gfx_sheet_source.has_value())
          ? game_data_->gfx_sheet_source->spec_sha1()
          : std::string();
  if (key != source_sha1_cache_key_) {
    source_sha1_cache_key_ = key;
    source_sha1_cache_.clear();
  }
  const int world_key = ActiveOosgWorldId().has_value()
                            ? static_cast<int>(*ActiveOosgWorldId())
                            : -1;
  const std::pair<int, uint16_t> cache_key{world_key, sheet_id};
  if (const auto it = source_sha1_cache_.find(cache_key);
      it != source_sha1_cache_.end()) {
    return it->second;
  }
  std::string sha1 = ComputeSheet3bppSha1Short(origin.active_sheet->pixels);
  source_sha1_cache_.emplace(cache_key, sha1);
  return sha1;
}

SheetRomSyncState SheetBrowserPanel::ResolveRomSyncState(
    uint16_t sheet_id, const SheetSourceOrigin& origin,
    std::string* source_sha1_out) const {
  if (!origin.is_source_backed_in_plane) {
    return SheetRomSyncState::kNotApplicable;
  }
  const std::string sha1 = CachedSourceSha1Short(sheet_id, origin);
  if (source_sha1_out != nullptr) {
    *source_sha1_out = sha1;
  }
  const zelda3::GfxSheetInventoryEntry* rom_entry =
      (inventory_.has_value() && sheet_id < inventory_->sheets.size())
          ? &inventory_->sheets[sheet_id]
          : nullptr;
  return EvaluateSheetRomSyncState(origin, sha1, rom_entry);
}

SheetCardPresentation SheetBrowserPanel::BuildCardPresentation(
    uint16_t sheet_id, const SheetClassification& info,
    const gfx::Bitmap* bitmap) const {
  const SheetSourceOrigin origin = ResolveSourceOrigin(sheet_id);
  const SheetRomSyncState rom_sync = ResolveRomSyncState(sheet_id, origin);
  const bool is_modified =
      state_ != nullptr && state_->modified_sheets.count(sheet_id) > 0;

  bool loaded_match = true;
  if (origin.is_source_backed_in_plane && !is_modified) {
    if (bitmap != nullptr && bitmap->is_active() &&
        bitmap->vector().size() == 4096u) {
      loaded_match = LoadedPixelsMatchSource(origin, bitmap->vector());
    } else if (game_data_ != nullptr &&
               game_data_->sheet_store.HasSheet(sheet_id)) {
      loaded_match = LoadedPixelsMatchSource(
          origin, game_data_->sheet_store.Sheet(sheet_id));
    }
  }

  bool rom_reserved = false;
  bool rom_flagged = false;
  if (inventory_.has_value() && sheet_id < inventory_->sheets.size()) {
    rom_reserved = inventory_->sheets[sheet_id].reserved;
    rom_flagged = inventory_->sheets[sheet_id].flagged;
  }

  const bool is_4bpp_preview = state_ != nullptr &&
                               state_->SourceTarget() != nullptr &&
                               state_->SourceTarget()->sheet_id == sheet_id &&
                               state_->SourceTarget()->is_4bpp_preview;

  SheetCardPresentationInput input;
  input.sheet_id = sheet_id;
  input.classification = info;
  input.origin = origin;
  input.rom_sync = rom_sync;
  input.is_modified = is_modified;
  input.loaded_pixels_match_source = loaded_match;
  input.rom_reserved = rom_reserved;
  input.rom_flagged = rom_flagged;
  input.is_4bpp_preview = is_4bpp_preview;
  input.active_world = ActiveOosgWorldId();
  input.sheet_label = SheetLabel(sheet_id);
  return BuildSheetCardPresentation(input);
}

bool SheetBrowserPanel::IsSourceBackedSheet(int sheet_id) const {
  if (sheet_id < 0 ||
      sheet_id >= static_cast<int>(gfx::kGraphicsSheetCapacity)) {
    return false;
  }
  return ResolveSourceOrigin(static_cast<uint16_t>(sheet_id))
      .is_source_backed_in_plane;
}

namespace {
// Only the active roster is authoritative. Reserve and external source paths
// are deliberately ignored. Generated sheets are browse-only build inputs.
struct OutfitSource {
  int slot;
  std::string name;
  std::string stem;
  std::vector<uint8_t> graphics;
  std::array<uint16_t, 16> colors{};
  bool has_palette = false;
};

std::vector<OutfitSource> ReadActiveOutfits(const std::filesystem::path& root) {
  std::vector<OutfitSource> rows;
  if (root.empty())
    return rows;
  std::ifstream input(root / "Data/wardrobe_roster.json");
  if (!input)
    return rows;
  const auto doc = nlohmann::json::parse(input, nullptr, false);
  if (!doc.is_object() || !doc.contains("outfits") ||
      !doc["outfits"].is_array() || doc["outfits"].size() > 256)
    return rows;
  const auto generated = root / "Core/Generated";
  std::ifstream asm_in(generated / "wardrobe_sheets.asm");
  std::map<std::string, std::array<uint16_t, 16>> palettes;
  std::string line;
  while (std::getline(asm_in, line)) {
    if (line.ends_with('\r'))
      line.pop_back();
    if (!line.starts_with("WardrobePal_") || !line.ends_with(':'))
      continue;
    const auto key = line.substr(12, line.size() - 13);
    std::array<uint16_t, 16> colors{};
    size_t n = 0;
    while (n < colors.size() && std::getline(asm_in, line)) {
      std::istringstream stream(line);
      std::string op;
      if (!(stream >> op) || op.starts_with(';'))
        continue;
      if (op != "dw")
        break;
      char prefix;
      unsigned value;
      while (n < colors.size() && stream >> prefix && prefix == '$' &&
             stream >> std::hex >> value && value <= 0x7fff) {
        colors[n++] = value;
        if (stream.peek() == ',')
          stream.get();
      }
    }
    if (n == colors.size())
      palettes.emplace(key, colors);
  }
  std::set<int> seen;
  for (const auto& row : doc["outfits"]) {
    if (!row.is_object() || !row.contains("id") ||
        !row["id"].is_number_unsigned() || row["id"].get<uint64_t>() > 255 ||
        !row.contains("slug") || !row["slug"].is_string() ||
        !row.contains("name") || !row["name"].is_string())
      continue;
    const int id = row["id"].get<int>();
    auto slug = row["slug"].get<std::string>();
    if (slug.empty() || slug.size() > 96 ||
        slug.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") !=
            std::string::npos ||
        !seen.insert(id).second)
      continue;
    OutfitSource item{};
    item.slot = id;
    item.name = row["name"].get<std::string>();
    item.stem = (id < 10 ? "0" : "") + std::to_string(id) + "_" + slug;
    if (id != 0) {
      std::ifstream file(generated / "wardrobe" / (item.stem + ".4bpp"),
                         std::ios::binary | std::ios::ate);
      if (file && file.tellg() == 0x7000) {
        item.graphics.resize(0x7000);
        if (!file.seekg(0).read(reinterpret_cast<char*>(item.graphics.data()),
                                0x7000))
          item.graphics.clear();
      }
      if (auto it = palettes.find(item.stem); it != palettes.end()) {
        item.colors = it->second;
        item.has_palette = true;
      }
    }
    rows.push_back(std::move(item));
  }
  return rows;
}
}  // namespace

struct SheetBrowserPanel::OutfitLibrary {
  std::vector<OutfitSource> rows;
  int selected = -1;
  int cached_slot = -1;
  std::vector<uint8_t> cached_source;
  std::vector<uint8_t> decoded;
};

void SheetBrowserPanel::DrawOutfits() {
  if (!outfits_)
    return;
  if (outfit_matches_.empty()) {
    ImGui::TextWrapped("No matching outfits.");
    return;
  }
  if (std::none_of(outfit_matches_.begin(), outfit_matches_.end(),
                   [&](size_t i) {
                     return outfits_->rows[i].slot == outfits_->selected;
                   }))
    outfits_->selected = outfits_->rows[outfit_matches_.front()].slot;
  for (auto i : outfit_matches_) {
    const auto& row = outfits_->rows[i];
    gui::IdScope scope(row.slot);
    const auto label = row.name + (row.slot == 0 ? "  (ROM)" : "");
    if (ImGui::Selectable(label.c_str(), outfits_->selected == row.slot))
      outfits_->selected = row.slot;
  }
  const auto it =
      std::find_if(outfits_->rows.begin(), outfits_->rows.end(),
                   [&](const auto& r) { return r.slot == outfits_->selected; });
  if (it == outfits_->rows.end())
    return;
  ImGui::Separator();
  const uint8_t* data = it->graphics.data();
  auto colors = it->colors;
  if (it->slot == 0) {
    const auto base = gfx::ZsprLoader::kLinkPaletteBaseUS;
    if (!rom_ || !rom_->is_loaded() || rom_->size() < base + 30 ||
        rom_->size() < zelda3::kLinkGfxOffset + 0x7000) {
      ImGui::TextWrapped("Load a ROM to preview Link.");
      return;
    }
    data = rom_->data() + zelda3::kLinkGfxOffset;
    const auto* pal = rom_->data() + base;
    for (int i = 0; i < 15; ++i)
      colors[i + 1] = pal[2 * i] | (pal[2 * i + 1] << 8);
  } else if (it->graphics.empty() || !it->has_palette) {
    ImGui::TextWrapped(
        "Generated outfit or palette unavailable. Refresh after building.");
    return;
  }
  ImGui::TextWrapped("%s · %s", it->name.c_str(),
                     it->slot == 0 ? "ROM preview" : "Generated preview");
  if (outfits_->cached_slot != it->slot ||
      (it->slot == 0 &&
       (outfits_->cached_source.size() != 0x7000 ||
        std::memcmp(outfits_->cached_source.data(), data, 0x7000) != 0))) {
    auto sheet = zelda3::DecodePlanarSnesGraphics(
        std::span<const uint8_t>(data, 0x7000), 4, 16);
    if (!sheet.ok() || sheet->pixels.size() != 14 * 4096) {
      ImGui::TextWrapped("Unable to decode this outfit.");
      return;
    }
    outfits_->decoded = std::move(sheet->pixels);
    outfits_->cached_source.assign(data, data + 0x7000);
    outfits_->cached_slot = it->slot;
  }
  const float scale = ImGui::GetContentRegionAvail().x >= 256 ? 2.f : 1.f;
  ImGuiListClipper clipper;
  clipper.Begin(14, 32 * scale + ImGui::GetStyle().ItemSpacing.y);
  while (clipper.Step()) {
    for (int page = clipper.DisplayStart; page < clipper.DisplayEnd; ++page) {
      const auto pos = ImGui::GetCursorScreenPos();
      ImGui::Dummy(ImVec2(128 * scale, 32 * scale));
      if (!ImGui::IsItemVisible())
        continue;
      const auto* pixels = outfits_->decoded.data() + 4096 * page;
      auto* draw = ImGui::GetWindowDrawList();
      for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 128;) {
          const int start = x;
          const auto index = pixels[y * 128 + x++];
          while (x < 128 && pixels[y * 128 + x] == index)
            ++x;
          if (!index || index >= colors.size())
            continue;
          const auto c = colors[index];
          draw->AddRectFilled(
              {pos.x + start * scale, pos.y + y * scale},
              {pos.x + x * scale, pos.y + (y + 1) * scale},
              // yaze-lint: allow-color: Source pixels.
              IM_COL32((c & 31) * 255 / 31, ((c >> 5) & 31) * 255 / 31,
                       ((c >> 10) & 31) * 255 / 31, 255));
        }
      }
    }
  }
}

void SheetBrowserPanel::EnsureCustomManifestLoaded() {
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  const std::string desired_key =
      project != nullptr ? (project->code_folder + "|" +
                            project->graphics_sheets.custom_gfx_manifest)
                         : std::string();
  if (!custom_manifest_loaded_ || desired_key != custom_manifest_key_) {
    RefreshCustomManifest();
  }
}

void SheetBrowserPanel::RefreshCustomManifest() {
  PreviewCache().Clear();
  custom_manifest_.reset();
  outfits_ = std::make_shared<OutfitLibrary>();
  outfits_->rows.push_back({0, "Link", "rom_link", {}});
  outfits_->selected = 0;
  custom_manifest_error_.clear();
  custom_manifest_loaded_ = true;
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  if (project == nullptr) {
    custom_manifest_key_.clear();
    custom_manifest_error_ = "No project open";
    selected_custom_asset_id_.clear();
    return;
  }
  custom_manifest_key_ =
      project->code_folder + "|" + project->graphics_sheets.custom_gfx_manifest;
  auto loaded = core::CustomGfxManifest::Load(*project);
  const auto root = loaded.ok() ? loaded->code_root : project->code_folder;
  auto roster = ReadActiveOutfits(root);
  if (!roster.empty()) {
    outfits_->rows = std::move(roster);
    outfits_->selected = outfits_->rows.front().slot;
  }
  if (!loaded.ok()) {
    custom_manifest_error_ = std::string(loaded.status().message());
    selected_custom_asset_id_.clear();
    return;
  }
  custom_manifest_ = std::move(*loaded);
  if (!selected_custom_asset_id_.empty()) {
    const bool still_exists = std::any_of(
        custom_manifest_->assets.begin(), custom_manifest_->assets.end(),
        [this](const core::CustomGfxAsset& a) {
          return a.id == selected_custom_asset_id_;
        });
    if (!still_exists) {
      selected_custom_asset_id_.clear();
    }
  }
}

void SheetBrowserPanel::OpenCustomSheetPageAndReport(
    const core::CustomGfxManifest& manifest, const core::CustomGfxAsset& asset,
    size_t page_index) {
  if (!custom_sheet_opener_) {
    custom_status_ = "Scratch editor callback is unavailable";
    custom_status_is_error_ = true;
    return;
  }
  if (page_index >= asset.pages.size()) {
    custom_status_ = "Page index out of range";
    custom_status_is_error_ = true;
    return;
  }
  const auto status = custom_sheet_opener_(manifest, asset, page_index);
  if (status.ok()) {
    custom_status_ = absl::StrFormat("Opened %s (%s)", asset.id,
                                     asset.pages[page_index].hex);
    custom_status_is_error_ = false;
  } else {
    custom_status_ = std::string(status.message());
    custom_status_is_error_ = true;
  }
}

absl::Status SheetBrowserPanel::OpenCustomAssetPage(const std::string& asset_id,
                                                    size_t page_index) {
  EnsureCustomManifestLoaded();
  if (!custom_manifest_.has_value()) {
    return absl::FailedPreconditionError(
        custom_manifest_error_.empty() ? "No custom graphics manifest loaded"
                                       : custom_manifest_error_);
  }
  if (!custom_sheet_opener_) {
    return absl::FailedPreconditionError(
        "Scratch editor callback is unavailable");
  }
  for (const auto& asset : custom_manifest_->assets) {
    if (asset.id == asset_id) {
      if (page_index >= asset.pages.size()) {
        return absl::OutOfRangeError("Custom sheet page index out of range");
      }
      auto status = custom_sheet_opener_(*custom_manifest_, asset, page_index);
      if (status.ok()) {
        custom_status_ = absl::StrFormat("Opened %s (%s)", asset.id,
                                         asset.pages[page_index].hex);
        custom_status_is_error_ = false;
      } else {
        custom_status_ = std::string(status.message());
        custom_status_is_error_ = true;
      }
      return status;
    }
  }
  return absl::NotFoundError("Custom graphics asset not found: " + asset_id);
}

absl::Status SheetBrowserPanel::FocusCustomAsset(const std::string& asset_id) {
  if (asset_id.empty()) {
    return absl::InvalidArgumentError("Custom graphics asset ID is empty");
  }
  EnsureCustomManifestLoaded();
  if (!custom_manifest_.has_value()) {
    return absl::FailedPreconditionError(
        custom_manifest_error_.empty() ? "No custom graphics manifest loaded"
                                       : custom_manifest_error_);
  }
  const core::CustomGfxAsset* target = nullptr;
  for (const auto& asset : custom_manifest_->assets) {
    if (asset.id == asset_id) {
      target = &asset;
      break;
    }
  }
  if (target == nullptr) {
    return absl::NotFoundError("Custom graphics asset not found: " + asset_id);
  }
  if (!selected_custom_category_.empty() &&
      target->category != selected_custom_category_) {
    selected_custom_category_.clear();
  }
  search_buffer_[0] = '\0';
  selected_custom_asset_id_ = asset_id;
  pending_select_custom_sheets_tab_ = true;
  custom_status_ = absl::StrFormat("Selected %s (%zu page(s))", target->id,
                                   target->pages.size());
  custom_status_is_error_ = false;
  return absl::OkStatus();
}

bool SheetBrowserPanel::DrawCustomPageQuickPicker(const std::string& asset_id,
                                                  size_t current_page_index) {
  EnsureCustomManifestLoaded();
  if (!custom_manifest_.has_value()) {
    ImGui::TextDisabled("No custom manifest loaded.");
    return false;
  }
  const core::CustomGfxAsset* target = nullptr;
  for (const auto& asset : custom_manifest_->assets) {
    if (asset.id == asset_id) {
      target = &asset;
      break;
    }
  }
  if (target == nullptr || target->pages.empty()) {
    ImGui::TextDisabled("Asset has no pages.");
    return false;
  }

  auto& cache = PreviewCache();
  cache.BeginFrame(14);
  ImGui::TextUnformatted(target->label.c_str());
  ImGui::SameLine();
  ImGui::TextDisabled("(%zu pages)", target->pages.size());
  ImGui::Separator();

  const int cols = target->pages.size() >= 4 ? 2 : 1;
  const float cell_w = 210.0f;
  const float thumb_w = cell_w - 12.0f;
  const float thumb_h = thumb_w * 0.25f;
  const float line_h = ImGui::GetTextLineHeight();
  const float cell_h = line_h + thumb_h + 16.0f;
  const float popup_w = cols * cell_w + (cols - 1) * 6.0f + 22.0f;
  const size_t rows = (target->pages.size() + cols - 1) / cols;
  const float popup_h =
      std::min(380.0f, static_cast<float>(rows) * (cell_h + 6.0f) + 8.0f);

  bool picked = false;
  ImGui::BeginChild("##CustomQuickPageGrid", ImVec2(popup_w, popup_h),
                    ImGuiChildFlags_None,
                    ImGuiWindowFlags_AlwaysVerticalScrollbar);
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 active_border =
      ImGui::ColorConvertFloat4ToU32(gui::GetPrimaryVec4());
  const ImU32 normal_border =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.border));
  const ImU32 card_bg =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.surface));
  const ImU32 hover_bg = ImGui::GetColorU32(ImGuiCol_FrameBgHovered);
  const ImU32 text_col = ImGui::GetColorU32(ImGuiCol_Text);
  const ImU32 muted_col = ImGui::GetColorU32(ImGuiCol_TextDisabled);

  const int total_rows =
      static_cast<int>((target->pages.size() + static_cast<size_t>(cols) - 1) /
                       static_cast<size_t>(cols));
  const float row_height = cell_h + ImGui::GetStyle().ItemSpacing.y;
  ImGuiListClipper clipper;
  clipper.Begin(total_rows, row_height);
  while (clipper.Step()) {
    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
      for (int col = 0; col < cols; ++col) {
        const size_t i = static_cast<size_t>(row) * static_cast<size_t>(cols) +
                         static_cast<size_t>(col);
        if (i >= target->pages.size()) {
          break;
        }
        if (col > 0) {
          ImGui::SameLine(0.0f, 6.0f);
        }
        const auto& page = target->pages[i];
        gui::IdScope page_scope(static_cast<int>(i));
        const ImVec2 min_pt = ImGui::GetCursorScreenPos();
        const ImVec2 max_pt(min_pt.x + cell_w, min_pt.y + cell_h);
        const bool clicked =
            ImGui::InvisibleButton("##QuickPageCard", ImVec2(cell_w, cell_h));
        gui::AutoRegisterLastItem(
            "button", absl::StrFormat("Quick page %s %zu", target->id, i));
        const bool hovered = ImGui::IsItemHovered();
        const bool is_active = (i == current_page_index);

        const CustomGfxPagePreview* preview = nullptr;
        if (ImGui::IsRectVisible(ImVec2(min_pt.x, min_pt.y - 80.0f),
                                 ImVec2(max_pt.x, max_pt.y + 80.0f))) {
          preview = cache.GetOrLoad(*custom_manifest_, *target, i);
        }

        auto* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(min_pt, max_pt, hovered ? hover_bg : card_bg, 4.0f);
        draw->AddRect(min_pt, max_pt, is_active ? active_border : normal_border,
                      4.0f, is_active ? 2.0f : 1.0f);

        const std::string header =
            absl::StrFormat("#%zu %s %s", i + 1, page.hex, page.label);
        DrawEllipsizedText(draw, ImVec2(min_pt.x + 6.0f, min_pt.y + 4.0f),
                           cell_w - 12.0f, is_active ? active_border : text_col,
                           header);

        const ImVec2 thumb_min(min_pt.x + 6.0f, min_pt.y + line_h + 8.0f);
        const ImVec2 thumb_max(thumb_min.x + thumb_w, thumb_min.y + thumb_h);
        DrawCustomPageThumbnail(draw, preview, thumb_min, thumb_max);
        draw->AddRect(thumb_min, thumb_max, muted_col, 0.0f, 1.0f);

        if (hovered && ShouldShowHoverDetails()) {
          ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
          ImGui::Text("#%zu (%s) — %s", i + 1, page.hex.c_str(),
                      page.label.c_str());
          if (!page.palette_key.empty() && page.palette_key != "primary") {
            ImGui::TextDisabled("Palette: %s", page.palette_key.c_str());
          }
          ImGui::EndTooltip();
        }
        if (clicked) {
          OpenCustomSheetPageAndReport(*custom_manifest_, *target, i);
          picked = true;
        }
      }
    }
  }
  ImGui::EndChild();
  return picked;
}

void SheetBrowserPanel::DrawCustomSheetsTab() {
  EnsureCustomManifestLoaded();

  if (!custom_manifest_.has_value()) {
    if (ImGui::SmallButton(ICON_MD_REFRESH " Refresh")) {
      RefreshCustomManifest();
    }
    HOVER_HINT(
        "Reload the project's custom planar graphics manifest from disk");
    ImGui::Spacing();
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       custom_manifest_error_.empty()
                           ? "No custom graphics manifest loaded"
                           : custom_manifest_error_.c_str());
    ImGui::TextWrapped(
        "Configure custom_gfx_manifest=<relative-path> under [graphics_sheets] "
        "in the project file, or place %s inside the code folder.",
        core::CustomGfxManifest::kDefaultRelativePath);
    return;
  }

  auto& cache = PreviewCache();
  cache.BeginFrame(8);

  const auto& manifest = *custom_manifest_;
  const std::optional<std::pair<std::string, size_t>> active_custom =
      active_custom_sheet_query_ ? active_custom_sheet_query_() : std::nullopt;

  auto filtered_indices = collection_ == Collection::Forms ? form_matches_
                          : collection_ == Collection::Sprites
                              ? sprite_matches_
                              : custom_matches_;
  if (!selected_custom_category_.empty()) {
    std::erase_if(filtered_indices, [&](size_t i) {
      return manifest.assets[i].category != selected_custom_category_;
    });
  }

  // When drilled into a specific asset's visual page gallery, show its sticky
  // breadcrumb directly at the top so visual page cards get maximum viewport.
  if (!selected_custom_asset_id_.empty()) {
    const core::CustomGfxAsset* selected_asset = nullptr;
    size_t filtered_pos = filtered_indices.size();
    for (size_t pos = 0; pos < filtered_indices.size(); ++pos) {
      const auto& candidate = manifest.assets[filtered_indices[pos]];
      if (candidate.id == selected_custom_asset_id_) {
        selected_asset = &candidate;
        filtered_pos = pos;
        break;
      }
    }
    if (selected_asset == nullptr) {
      for (const auto& candidate : manifest.assets) {
        if (candidate.id == selected_custom_asset_id_) {
          selected_asset = &candidate;
          break;
        }
      }
    }
    if (selected_asset != nullptr) {
      DrawCustomAssetPageGallery(manifest, *selected_asset, filtered_indices,
                                 filtered_pos, active_custom);
      return;
    }
    selected_custom_asset_id_.clear();
  }

  // Category filters only apply to the complete custom gallery.
  // Row 2: Wrapped Category Filter Pills (replaces dropdown).
  struct CategoryPill {
    std::string raw;
    std::string display;
    size_t count = 0;
  };
  std::map<std::string, size_t> cat_counts;
  for (const auto& asset : manifest.assets) {
    if (!asset.category.empty()) {
      ++cat_counts[asset.category];
    }
  }
  std::vector<CategoryPill> pills;
  pills.push_back({"", "All", manifest.assets.size()});
  for (const auto& [raw, count] : cat_counts) {
    pills.push_back({raw, FormatCustomCategoryDisplayName(raw), count});
  }
  std::sort(pills.begin() + 1, pills.end(),
            [](const CategoryPill& a, const CategoryPill& b) {
              return a.display < b.display;
            });

  if (!selected_custom_category_.empty() &&
      !cat_counts.contains(selected_custom_category_)) {
    selected_custom_category_.clear();
  }

  if (collection_ == Collection::Custom && pills.size() > 6) {
    const auto display =
        selected_custom_category_.empty()
            ? std::string("All categories")
            : FormatCustomCategoryDisplayName(selected_custom_category_);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##CustomCategory", display.c_str())) {
      for (const auto& pill : pills)
        if (ImGui::Selectable(
                absl::StrFormat("%s (%zu)", pill.display, pill.count).c_str(),
                selected_custom_category_ == pill.raw))
          selected_custom_category_ = pill.raw;
      ImGui::EndCombo();
    }
  } else if (collection_ == Collection::Custom && pills.size() > 1) {
    gui::StyleVarGuard pad_guard(ImGuiStyleVar_FramePadding,
                                 ImVec2(6.0f, 2.0f));
    gui::StyleVarGuard sp_guard(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 3.0f));
    const float row_right =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    bool first = true;
    for (const auto& pill : pills) {
      const std::string label =
          absl::StrFormat("%s (%zu)", pill.display, pill.count);
      const float pill_w = ImGui::CalcTextSize(label.c_str()).x +
                           ImGui::GetStyle().FramePadding.x * 2.0f;
      if (!first) {
        if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
                pill_w <=
            row_right) {
          ImGui::SameLine();
        }
      }
      first = false;
      const bool active = (selected_custom_category_ == pill.raw);
      std::optional<gui::StyleColorGuard> active_col;
      if (active) {
        active_col.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
      }
      const std::string btn_id = absl::StrFormat(
          "%s##CatPill_%s", label, pill.raw.empty() ? "all" : pill.raw);
      if (ImGui::SmallButton(btn_id.c_str())) {
        selected_custom_category_ = pill.raw;
        selected_custom_asset_id_.clear();
      }
      gui::AutoRegisterLastItem("button", "Custom category " + pill.display);
    }
  }

  if (!custom_status_.empty()) {
    ImGui::TextColored(
        custom_status_is_error_ ? gui::GetErrorColor() : gui::GetSuccessColor(),
        "%s", custom_status_.c_str());
  }
  ImGui::Separator();

  DrawCustomAssetGallery(manifest, filtered_indices, active_custom);
}

void SheetBrowserPanel::DrawCustomAssetGallery(
    const core::CustomGfxManifest& manifest,
    const std::vector<size_t>& filtered_indices,
    const std::optional<std::pair<std::string, size_t>>& active_custom) {
  auto& cache = PreviewCache();

  if (filtered_indices.empty()) {
    ImGui::TextDisabled("%s", tr("No custom sheets match the current filter."));
    return;
  }

  ImGui::TextDisabled("%zu assets", filtered_indices.size());

  ImGui::BeginChild("##CustomAssetGallery", ImVec2(0, 0),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_AlwaysVerticalScrollbar);

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 card_bg =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.surface));
  const ImU32 hover_bg = ImGui::GetColorU32(ImGuiCol_FrameBgHovered);
  const ImU32 normal_border =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.border));
  const ImU32 primary_col =
      ImGui::ColorConvertFloat4ToU32(gui::GetPrimaryVec4());
  const ImU32 success_col =
      ImGui::ColorConvertFloat4ToU32(gui::GetSuccessColor());
  const ImU32 warn_col = ImGui::ColorConvertFloat4ToU32(gui::GetWarningColor());
  const ImU32 text_col = ImGui::GetColorU32(ImGuiCol_Text);
  const ImU32 muted_col = ImGui::GetColorU32(ImGuiCol_TextDisabled);
  const ImU32 badge_bg = ImGui::GetColorU32(ImGuiCol_FrameBgActive);
  const ImU32 subtle_badge_bg = ImGui::GetColorU32(ImGuiCol_FrameBg);

  const float line_h = ImGui::GetTextLineHeight();
  const float avail_w = std::max(160.0f, ImGui::GetContentRegionAvail().x);
  const float pad = 6.0f;
  const float thumb_w = std::max(128.0f, avail_w - pad * 2.0f);
  const float thumb_h = std::clamp(thumb_w * 0.25f, 48.0f, 128.0f);
  const float swatch_h = 5.0f;
  const float card_h =
      pad + line_h + 4.0f + thumb_h + 3.0f + swatch_h + 4.0f + line_h + pad;

  auto* draw = ImGui::GetWindowDrawList();
  const float row_height = card_h + ImGui::GetStyle().ItemSpacing.y * 2.0f;
  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(filtered_indices.size()), row_height);
  while (clipper.Step()) {
    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
      const size_t idx = filtered_indices[static_cast<size_t>(row)];
      const auto& asset = manifest.assets[idx];
      gui::IdScope asset_scope(asset.id.c_str());

      const ImVec2 card_min = ImGui::GetCursorScreenPos();
      const ImVec2 card_max(card_min.x + avail_w, card_min.y + card_h);
      const bool clicked =
          ImGui::InvisibleButton("##CustomAssetCard", ImVec2(avail_w, card_h));
      gui::AutoRegisterLastItem("button", "Custom asset " + asset.id);
      const bool hovered = ImGui::IsItemHovered();
      const bool double_clicked =
          hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
      const bool is_editing =
          active_custom.has_value() && active_custom->first == asset.id;

      // Lazy visibility-culled preview load (with small prefetch margin).
      const CustomGfxPagePreview* preview = nullptr;
      if (!asset.pages.empty() &&
          ImGui::IsRectVisible(ImVec2(card_min.x, card_min.y - 160.0f),
                               ImVec2(card_max.x, card_max.y + 160.0f))) {
        preview = cache.GetOrLoad(manifest, asset, 0);
      }

      draw->AddRectFilled(card_min, card_max, hovered ? hover_bg : card_bg,
                          4.0f);
      draw->AddRect(
          card_min, card_max,
          is_editing ? primary_col : (hovered ? primary_col : normal_border),
          4.0f, is_editing ? 2.0f : 1.0f);

      // Header row: ellipsized asset title + right-aligned [Custom Xbpp] badges.
      const bool multi_page = asset.pages.size() > 1;
      const std::string page_badge =
          multi_page ? absl::StrFormat("Custom %dbpp · %zu pg", asset.bpp,
                                       asset.pages.size())
                     : absl::StrFormat("Custom %dbpp", asset.bpp);
      const uint16_t depth_mask = core::CustomGfxFullIndexMask(asset.bpp);
      const bool restricted =
          (asset.allowed_index_mask & depth_mask) != depth_mask;

      float right_cursor = card_max.x - pad;
      const float badge_w = CalcPillBadgeWidth(page_badge);
      right_cursor -= badge_w;
      DrawPillBadge(draw, ImVec2(right_cursor, card_min.y + pad - 1.0f),
                    page_badge, multi_page ? badge_bg : subtle_badge_bg,
                    multi_page ? text_col : muted_col);
      if (restricted) {
        const float lock_w = ImGui::CalcTextSize(ICON_MD_LOCK).x;
        right_cursor -= (lock_w + 4.0f);
        draw->AddText(ImVec2(right_cursor, card_min.y + pad), warn_col,
                      ICON_MD_LOCK);
      }
      const float title_max_w =
          std::max(24.0f, right_cursor - (card_min.x + pad) - 6.0f);
      DrawEllipsizedText(draw, ImVec2(card_min.x + pad, card_min.y + pad),
                         title_max_w, text_col, asset.label);

      // Page 0 Thumbnail preview.
      const ImVec2 thumb_min(card_min.x + pad,
                             card_min.y + pad + line_h + 4.0f);
      const ImVec2 thumb_max(thumb_min.x + thumb_w, thumb_min.y + thumb_h);
      DrawCustomPageThumbnail(draw, preview, thumb_min, thumb_max);
      draw->AddRect(thumb_min, thumb_max, normal_border, 0.0f, 1.0f);

      // Palette swatch strip.
      const ImVec2 swatch_min(thumb_min.x, thumb_max.y + 3.0f);
      const ImVec2 swatch_max(thumb_max.x, swatch_min.y + swatch_h);
      if (preview != nullptr && preview->loaded) {
        DrawPaletteSwatchStrip(draw, preview->palette, asset.bpp,
                               asset.allowed_index_mask, swatch_min,
                               swatch_max);
      } else {
        draw->AddRectFilled(swatch_min, swatch_max, subtle_badge_bg);
      }

      // Footer row: id + category on left; active / action hint on right.
      const float footer_y = swatch_max.y + 4.0f;
      std::string right_hint;
      ImU32 right_hint_col = muted_col;
      if (is_editing) {
        right_hint = absl::StrFormat("EDITING #%zu", active_custom->second + 1);
        right_hint_col = success_col;
      } else if (hovered) {
        right_hint = multi_page ? "Pages " ICON_MD_CHEVRON_RIGHT
                                : "Edit " ICON_MD_CHEVRON_RIGHT;
        right_hint_col = primary_col;
      }
      float footer_right = card_max.x - pad;
      if (!right_hint.empty()) {
        const float rw = ImGui::CalcTextSize(right_hint.c_str()).x;
        footer_right -= rw;
        draw->AddText(ImVec2(footer_right, footer_y), right_hint_col,
                      right_hint.c_str());
        footer_right -= 6.0f;
      }
      std::string meta = asset.id;
      if (selected_custom_category_.empty() && !asset.category.empty()) {
        meta += " | " + FormatCustomCategoryDisplayName(asset.category);
      }
      DrawEllipsizedText(draw, ImVec2(card_min.x + pad, footer_y),
                         std::max(24.0f, footer_right - (card_min.x + pad)),
                         muted_col, meta);

      // Rich magnified hover tooltip.
      if (hovered && ShouldShowHoverDetails()) {
        ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
        ImGui::TextUnformatted(asset.label.c_str());
        ImGui::TextDisabled(
            "ID: %s | %s | %dbpp | %zu page(s)", asset.id.c_str(),
            FormatCustomCategoryDisplayName(asset.category).c_str(), asset.bpp,
            asset.pages.size());
        if (preview != nullptr && preview->loaded) {
          const ImVec2 tip_pos = ImGui::GetCursorScreenPos();
          const ImVec2 tip_sz(320.0f, 80.0f);
          ImGui::Dummy(tip_sz);
          auto* tip_draw = ImGui::GetWindowDrawList();
          DrawCustomPageThumbnail(
              tip_draw, preview, tip_pos,
              ImVec2(tip_pos.x + tip_sz.x, tip_pos.y + tip_sz.y));
          tip_draw->AddRect(tip_pos,
                            ImVec2(tip_pos.x + tip_sz.x, tip_pos.y + tip_sz.y),
                            normal_border, 0.0f, 1.0f);
        }
        if (!asset.palette_label.empty()) {
          ImGui::TextWrapped("Palette: %s", asset.palette_label.c_str());
        }
        if (restricted) {
          ImGui::TextColored(gui::GetWarningColor(),
                             ICON_MD_LOCK " Allowed indices: %s",
                             core::FormatAllowedIndexSummary(
                                 asset.allowed_index_mask, asset.bpp)
                                 .c_str());
        }
        if (!asset.dma_budget.empty()) {
          ImGui::TextDisabled("Budget: %s", asset.dma_budget.c_str());
        }
        ImGui::TextDisabled(
            "%s", multi_page
                      ? "Click to browse pages | double-click to edit Page 1"
                      : "Click to open in Pixel Editor");
        ImGui::EndTooltip();
      }

      if (double_clicked && !asset.pages.empty()) {
        if (multi_page) {
          selected_custom_asset_id_ = asset.id;
        }
        OpenCustomSheetPageAndReport(manifest, asset, 0);
      } else if (clicked) {
        if (multi_page) {
          selected_custom_asset_id_ = asset.id;
        } else if (!asset.pages.empty()) {
          OpenCustomSheetPageAndReport(manifest, asset, 0);
        }
      }
      ImGui::Spacing();
    }
  }

  ImGui::EndChild();
}

void SheetBrowserPanel::DrawCustomAssetPageGallery(
    const core::CustomGfxManifest& manifest, const core::CustomGfxAsset& asset,
    const std::vector<size_t>& filtered_indices, size_t filtered_pos,
    const std::optional<std::pair<std::string, size_t>>& active_custom) {
  auto& cache = PreviewCache();

  // Sticky Breadcrumb & Prev/Next Asset Navigation Bar.
  if (ImGui::SmallButton(ICON_MD_ARROW_BACK
                         " All Custom Assets###BackCustom")) {
    selected_custom_asset_id_.clear();
    return;
  }
  gui::AutoRegisterLastItem("button", "Back to Custom Sheets");

  if (!filtered_indices.empty() && filtered_pos < filtered_indices.size()) {
    const bool has_prev = filtered_pos > 0;
    const bool has_next = (filtered_pos + 1) < filtered_indices.size();
    const std::string pos_text =
        absl::StrFormat("%zu/%zu", filtered_pos + 1, filtered_indices.size());
    const float stepper_w = ImGui::GetFrameHeight() * 2.0f +
                            ImGui::CalcTextSize(pos_text.c_str()).x +
                            ImGui::GetStyle().ItemSpacing.x * 2.0f + 8.0f;
    const float avail_x = ImGui::GetContentRegionAvail().x;
    if (avail_x > stepper_w) {
      ImGui::SameLine(ImGui::GetCursorPosX() + avail_x - stepper_w);
    } else {
      ImGui::SameLine();
    }
    {
      gui::DisabledScope prev_dis(!has_prev);
      if (gui::CenteredIconButton(ICON_MD_CHEVRON_LEFT "##PrevCustomAsset",
                                  ImGui::GetFrameHeight()) &&
          has_prev) {
        selected_custom_asset_id_ =
            manifest.assets[filtered_indices[filtered_pos - 1]].id;
        return;
      }
      gui::AutoRegisterLastItem("button", "Prev Custom Asset");
      HOVER_HINT("Previous custom sheet in current filter");
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", pos_text.c_str());
    ImGui::SameLine();
    {
      gui::DisabledScope next_dis(!has_next);
      if (gui::CenteredIconButton(ICON_MD_CHEVRON_RIGHT "##NextCustomAsset",
                                  ImGui::GetFrameHeight()) &&
          has_next) {
        selected_custom_asset_id_ =
            manifest.assets[filtered_indices[filtered_pos + 1]].id;
        return;
      }
      gui::AutoRegisterLastItem("button", "Next Custom Asset");
      HOVER_HINT("Next custom sheet in current filter");
    }
  }

  // Asset header & metadata summary.
  ImGui::TextColored(gui::GetPrimaryVec4(), "[Custom %dbpp]", asset.bpp);
  ImGui::SameLine();
  ImGui::TextWrapped("%s", asset.label.c_str());
  ImGui::TextDisabled("%s | %zu page(s)", asset.id.c_str(), asset.pages.size());
  const uint16_t depth_mask = core::CustomGfxFullIndexMask(asset.bpp);
  if ((asset.allowed_index_mask & depth_mask) != depth_mask) {
    ImGui::TextColored(
        gui::GetWarningColor(), ICON_MD_LOCK " Allowed: %s",
        core::FormatAllowedIndexSummary(asset.allowed_index_mask, asset.bpp)
            .c_str());
  }
  if (!asset.palette_label.empty()) {
    const ImVec2 pal_pos = ImGui::GetCursorScreenPos();
    const float pal_w = std::max(40.0f, ImGui::GetContentRegionAvail().x);
    const float pal_h = ImGui::GetTextLineHeight();
    DrawEllipsizedText(ImGui::GetWindowDrawList(), pal_pos, pal_w,
                       ImGui::GetColorU32(ImGuiCol_TextDisabled),
                       asset.palette_label);
    ImGui::Dummy(ImVec2(pal_w, pal_h));
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", asset.palette_label.c_str());
    }
  }
  if (!custom_status_.empty()) {
    ImGui::TextColored(
        custom_status_is_error_ ? gui::GetErrorColor() : gui::GetSuccessColor(),
        "%s", custom_status_.c_str());
  }
  ImGui::Separator();

  // Scrollable visual page cards.
  ImGui::BeginChild("##CustomPageGallery", ImVec2(0, 0),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_AlwaysVerticalScrollbar);

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 card_bg =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.surface));
  const ImU32 hover_bg = ImGui::GetColorU32(ImGuiCol_FrameBgHovered);
  const ImU32 normal_border =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.border));
  const ImU32 primary_col =
      ImGui::ColorConvertFloat4ToU32(gui::GetPrimaryVec4());
  const ImU32 success_col =
      ImGui::ColorConvertFloat4ToU32(gui::GetSuccessColor());
  const ImU32 text_col = ImGui::GetColorU32(ImGuiCol_Text);
  const ImU32 muted_col = ImGui::GetColorU32(ImGuiCol_TextDisabled);
  const ImU32 on_primary_col = ImGui::GetColorU32(gui::GetOnPrimaryVec4());
  const ImU32 subtle_badge_bg = ImGui::GetColorU32(ImGuiCol_FrameBg);
  const ImU32 companion_badge_bg = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.secondary.WithAlpha(0.85f)));

  const float line_h = ImGui::GetTextLineHeight();
  const float avail_w = std::max(160.0f, ImGui::GetContentRegionAvail().x);
  const float pad = 6.0f;
  const float thumb_w = std::max(128.0f, avail_w - pad * 2.0f);
  const float thumb_h = std::clamp(thumb_w * 0.25f, 48.0f, 128.0f);
  const float swatch_h = 4.0f;
  const float card_h = pad + line_h + 4.0f + thumb_h + 3.0f + swatch_h + pad;

  auto* draw = ImGui::GetWindowDrawList();
  const float row_height = card_h + ImGui::GetStyle().ItemSpacing.y * 2.0f;
  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(asset.pages.size()), row_height);
  while (clipper.Step()) {
    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
      const size_t page_idx = static_cast<size_t>(row);
      const auto& page = asset.pages[page_idx];
      gui::IdScope page_scope(static_cast<int>(page_idx));

      const ImVec2 card_min = ImGui::GetCursorScreenPos();
      const ImVec2 card_max(card_min.x + avail_w, card_min.y + card_h);
      const bool clicked =
          ImGui::InvisibleButton("##CustomPageCard", ImVec2(avail_w, card_h));
      gui::AutoRegisterLastItem(
          "button", absl::StrFormat("Custom page %s %zu", asset.id, page_idx));
      const bool hovered = ImGui::IsItemHovered();
      const bool is_active = active_custom.has_value() &&
                             active_custom->first == asset.id &&
                             active_custom->second == page_idx;

      const CustomGfxPagePreview* preview = nullptr;
      if (ImGui::IsRectVisible(ImVec2(card_min.x, card_min.y - 160.0f),
                               ImVec2(card_max.x, card_max.y + 160.0f))) {
        preview = cache.GetOrLoad(manifest, asset, page_idx);
      }

      draw->AddRectFilled(card_min, card_max, hovered ? hover_bg : card_bg,
                          4.0f);
      draw->AddRect(
          card_min, card_max,
          is_active ? primary_col : (hovered ? primary_col : normal_border),
          4.0f, is_active ? 2.0f : 1.0f);

      // Header row: #N badge + hex + page label + optional palette/active chip.
      float left_x = card_min.x + pad;
      const std::string idx_badge = absl::StrFormat("#%zu", page_idx + 1);
      const float idx_w = CalcPillBadgeWidth(idx_badge);
      DrawPillBadge(draw, ImVec2(left_x, card_min.y + pad - 1.0f), idx_badge,
                    is_active ? primary_col : subtle_badge_bg,
                    is_active ? on_primary_col : text_col);
      left_x += idx_w + 5.0f;

      float right_x = card_max.x - pad;
      if (is_active) {
        const std::string edit_badge = "EDIT";
        const float ew = CalcPillBadgeWidth(edit_badge);
        right_x -= ew;
        DrawPillBadge(draw, ImVec2(right_x, card_min.y + pad - 1.0f),
                      edit_badge, success_col, on_primary_col);
        right_x -= 4.0f;
      } else if (!page.palette_key.empty() && page.palette_key != "primary") {
        const float pw = CalcPillBadgeWidth(page.palette_key);
        right_x -= pw;
        DrawPillBadge(draw, ImVec2(right_x, card_min.y + pad - 1.0f),
                      page.palette_key, companion_badge_bg, text_col);
        right_x -= 4.0f;
      }

      const std::string page_title =
          page.label.empty() ? page.hex
                             : absl::StrFormat("%s - %s", page.hex, page.label);
      DrawEllipsizedText(draw, ImVec2(left_x, card_min.y + pad),
                         std::max(24.0f, right_x - left_x), text_col,
                         page_title);

      // Visual page thumbnail.
      const ImVec2 thumb_min(card_min.x + pad,
                             card_min.y + pad + line_h + 4.0f);
      const ImVec2 thumb_max(thumb_min.x + thumb_w, thumb_min.y + thumb_h);
      DrawCustomPageThumbnail(draw, preview, thumb_min, thumb_max);
      draw->AddRect(thumb_min, thumb_max, normal_border, 0.0f, 1.0f);

      // Per-page palette swatch strip.
      const ImVec2 swatch_min(thumb_min.x, thumb_max.y + 3.0f);
      const ImVec2 swatch_max(thumb_max.x, swatch_min.y + swatch_h);
      if (preview != nullptr && preview->loaded) {
        DrawPaletteSwatchStrip(draw, preview->palette, asset.bpp,
                               asset.allowed_index_mask, swatch_min,
                               swatch_max);
      } else {
        draw->AddRectFilled(swatch_min, swatch_max, subtle_badge_bg);
      }

      if (hovered && ShouldShowHoverDetails()) {
        ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
        ImGui::Text("#%zu (%s) — %s", page_idx + 1, page.hex.c_str(),
                    page.label.c_str());
        if (!page.palette_key.empty() && page.palette_key != "primary") {
          ImGui::TextDisabled("Companion palette: %s",
                              page.palette_key.c_str());
        }
        if (preview != nullptr && preview->loaded) {
          const ImVec2 tip_pos = ImGui::GetCursorScreenPos();
          const ImVec2 tip_sz(384.0f, 96.0f);
          ImGui::Dummy(tip_sz);
          auto* tip_draw = ImGui::GetWindowDrawList();
          DrawCustomPageThumbnail(
              tip_draw, preview, tip_pos,
              ImVec2(tip_pos.x + tip_sz.x, tip_pos.y + tip_sz.y));
          tip_draw->AddRect(tip_pos,
                            ImVec2(tip_pos.x + tip_sz.x, tip_pos.y + tip_sz.y),
                            normal_border, 0.0f, 1.0f);
        } else if (preview != nullptr && preview->failed) {
          ImGui::TextColored(gui::GetErrorColor(), "%s",
                             preview->error.c_str());
        }
        ImGui::TextDisabled("Click to edit this page in Pixel Editor");
        ImGui::EndTooltip();
      }

      if (clicked) {
        OpenCustomSheetPageAndReport(manifest, asset, page_idx);
      }
      ImGui::Spacing();
    }
  }

  ImGui::EndChild();
}

void SheetBrowserPanel::RefreshInventory() {
  inventory_.reset();
  inventory_error_.clear();
  inventory_rom_ = rom_;
  inventory_window_world_.reset();
  sheet_associations_.reset();
  palette_catalog_.reset();
  associations_project_key_.clear();
  spec_metadata_.clear();
  spec_notes_key_.clear();
  source_sha1_cache_.clear();
  source_sha1_cache_key_.clear();
  default_palettes_seeded_ = false;
  if (rom_ == nullptr || !rom_->is_loaded()) {
    inventory_error_ = "No ROM loaded";
    return;
  }
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  auto options = core::BuildGfxSheetInventoryOptions(project);
  if (game_data_ != nullptr && game_data_->gfx_sheet_window.has_value() &&
      state_ != nullptr) {
    options.window_world = state_->oosg_edit_world;
    inventory_window_world_ = state_->oosg_edit_world;
  }
  const auto areas = zelda3::CollectOverworldAreaGfx(*rom_, game_data_);
  const auto rooms = zelda3::CollectRoomGfx(
      *rom_, game_data_ && game_data_->project_direct_c9_row);
  auto inventory = zelda3::BuildGfxSheetInventory(*rom_, areas, rooms, options);
  if (!inventory.ok()) {
    inventory_error_ = std::string(inventory.status().message());
    return;
  }
  inventory_ = std::move(*inventory);
}

namespace {

std::string HexList(const std::vector<int>& values) {
  if (values.empty()) {
    return "-";
  }
  return absl::StrJoin(values, " ", [](std::string* out, int value) {
    out->append(absl::StrFormat("%02X", value));
  });
}

void DrawWrappedPill(const char* scope_id, const std::string& text,
                     const char* tooltip, const std::function<void()>& on_click,
                     bool& first_in_row, float row_right) {
  const float btn_w = ImGui::CalcTextSize(text.c_str()).x +
                      ImGui::GetStyle().FramePadding.x * 2.0f;
  DrawWrappedSmallButtonsBegin(btn_w, first_in_row, row_right);
  gui::IdScope item_scope(scope_id);
  if (ImGui::SmallButton(text.c_str()) && on_click) {
    on_click();
  }
  if (tooltip != nullptr && *tooltip != '\0' && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tooltip);
  }
}

}  // namespace

void SheetBrowserPanel::EnsureAssociationsAndCatalogLoaded() const {
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  if (project == nullptr) {
    if (!associations_project_key_.empty()) {
      sheet_associations_.reset();
      palette_catalog_.reset();
      associations_project_key_.clear();
    }
    return;
  }
  const std::string key =
      absl::StrFormat("%s|%s|%s|%s", project->filepath, project->code_folder,
                      project->graphics_sheets.sheet_associations_file,
                      project->palette_catalog_file);
  if (key == associations_project_key_) {
    return;
  }
  associations_project_key_ = key;
  sheet_associations_.reset();
  palette_catalog_.reset();

  if (auto assoc_or = core::SheetAssociations::Load(*project); assoc_or.ok()) {
    sheet_associations_ = std::move(*assoc_or);
  }
  if (!project->filepath.empty() && !project->palette_catalog_file.empty()) {
    if (auto pal_or = core::PaletteCatalog::LoadForProject(
            project->filepath, project->palette_catalog_file);
        pal_or.ok()) {
      palette_catalog_ = std::move(*pal_or);
    }
  }
}

void SheetBrowserPanel::EnsureSpecNotesLoaded() const {
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  std::string spec_path;
  if (game_data_ != nullptr && game_data_->gfx_sheet_source.has_value()) {
    spec_path = game_data_->gfx_sheet_source->spec_path();
  } else if (project != nullptr &&
             !project->graphics_sheets.source_spec.empty()) {
    spec_path = project->GetAbsolutePath(project->graphics_sheets.source_spec);
  }
  if (spec_path == spec_notes_key_) {
    return;
  }
  spec_notes_key_ = spec_path;
  spec_metadata_.clear();
  if (spec_path.empty()) {
    return;
  }
  std::ifstream in(spec_path, std::ios::binary);
  if (!in) {
    return;
  }
  std::string json_text((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
  spec_metadata_ = SheetSourceSpecMetadataIndex::ParseSpecJson(json_text);
}

std::string SheetBrowserPanel::SheetSpecNote(uint16_t sheet_id) const {
  const SheetSourceOrigin origin = ResolveSourceOrigin(sheet_id);
  if (!origin.spec_why.empty()) {
    return origin.spec_why;
  }
  EnsureSpecNotesLoaded();
  if (const auto* meta = spec_metadata_.Find(sheet_id, {}, ActiveOosgWorldId());
      meta != nullptr) {
    return meta->why;
  }
  return {};
}

std::string SheetBrowserPanel::SheetSourcePath(uint16_t sheet_id) const {
  const SheetSourceOrigin origin = ResolveSourceOrigin(sheet_id);
  if (origin.is_source_backed_in_plane && !origin.source_path.empty()) {
    return origin.source_path;
  }
  if (const auto* associations = sheet_associations()) {
    if (const auto* entry = associations->Find(sheet_id);
        entry != nullptr && !entry->source_file.empty()) {
      return entry->source_file;
    }
  }
  return {};
}

std::string SheetBrowserPanel::ResolveMapDisplayName(int area_id) const {
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  if (project != nullptr) {
    std::string proj_label = project->GetLabel("overworld_map", area_id);
    if (!proj_label.empty()) {
      return proj_label;
    }
  }
  return zelda3::GetOverworldMapLabel(area_id);
}

std::string SheetBrowserPanel::ResolveRoomDisplayName(int room_id) const {
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  if (project != nullptr) {
    std::string proj_label = project->GetLabel("room", room_id);
    if (!proj_label.empty()) {
      return proj_label;
    }
  }
  return zelda3::GetRoomLabel(room_id);
}

void SheetBrowserPanel::TriggerEditInPixelEditor(uint16_t sheet_id) {
  if (state_ != nullptr) {
    state_->SelectSheet(sheet_id);
    state_->requested_sheet_tab = sheet_id;
    ApplyUsageDefaultPaletteIfNeeded(*state_, sheet_id, inventory_,
                                     sheet_associations(), palette_catalog())
        .IgnoreError();
  }
  if (edit_in_pixel_editor_callback_) {
    edit_in_pixel_editor_callback_(sheet_id);
  } else {
    OpenAssociationWorkspacePanel("graphics.pixel_editor",
                                  /*pin_cross_category=*/false);
  }
  action_status_.clear();
  action_status_is_error_ = false;
}

void SheetBrowserPanel::TriggerSendToScratch(uint16_t sheet_id) {
  if (state_ != nullptr) {
    state_->SelectSheet(sheet_id);
    ApplyUsageDefaultPaletteIfNeeded(*state_, sheet_id, inventory_,
                                     sheet_associations(), palette_catalog())
        .IgnoreError();
  }
  if (!send_to_scratch_callback_) {
    action_status_ = "Scratch transfer is available inside Graphics Editor";
    action_status_is_error_ = true;
    return;
  }
  const absl::Status status = send_to_scratch_callback_(sheet_id);
  if (status.ok()) {
    action_status_ = absl::StrFormat("Sent Sheet $%02X to Scratch", sheet_id);
    action_status_is_error_ = false;
  } else {
    action_status_ = std::string(status.message());
    action_status_is_error_ = true;
  }
}

const core::SheetAssociations* SheetBrowserPanel::sheet_associations() const {
  EnsureAssociationsAndCatalogLoaded();
  return sheet_associations_.has_value() ? &*sheet_associations_ : nullptr;
}

const core::PaletteCatalog* SheetBrowserPanel::palette_catalog() const {
  EnsureAssociationsAndCatalogLoaded();
  return palette_catalog_.has_value() ? &*palette_catalog_ : nullptr;
}

std::string SheetBrowserPanel::SheetLabel(uint16_t sheet) const {
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  if (project != nullptr) {
    std::string label = core::GetGraphicsSheetLabel(*project, sheet);
    if (!label.empty()) {
      return label;
    }
  }
  if (const auto* associations = sheet_associations()) {
    if (const auto* entry = associations->Find(sheet);
        entry != nullptr && !entry->label.empty()) {
      return entry->label;
    }
  }
  return {};
}

void SheetBrowserPanel::DrawSheetLabelEditor(uint16_t sheet_id) {
  if (label_edit_sheet_ != sheet_id) {
    label_edit_sheet_ = sheet_id;
    label_buffer_ = SheetLabel(sheet_id);
  }
  const bool can_edit = static_cast<bool>(label_setter_);
  const float btn_sz = ImGui::GetFrameHeight();
  const float sp_x = ImGui::GetStyle().ItemSpacing.x;
  const float import_w = label_importer_ ? (btn_sz + sp_x) : 0.0f;
  {
    gui::DisabledScope disabled_edit(!can_edit);
    ImGui::SetNextItemWidth(
        std::max(80.0f, ImGui::GetContentRegionAvail().x - import_w));
    const bool submitted = ImGui::InputTextWithHint(
        "##SheetLabel", tr("Sheet label (stored in project)"), &label_buffer_,
        ImGuiInputTextFlags_EnterReturnsTrue);
    if ((submitted || ImGui::IsItemDeactivatedAfterEdit()) && can_edit) {
      const absl::Status status = label_setter_(sheet_id, label_buffer_);
      label_status_ = status.ok() ? "Save the project to keep this label"
                                  : std::string(status.message());
    }
    if (label_importer_) {
      ImGui::SameLine(0.0f, sp_x);
      if (gui::CenteredIconButton(ICON_MD_UPLOAD_FILE "##ImportSpritesetsCsv",
                                  btn_sz)) {
        const std::string path = util::FileDialogWrapper::ShowOpenFileDialog();
        if (!path.empty()) {
          std::ifstream file(path, std::ios::binary | std::ios::ate);
          if (!file || file.tellg() < 0 || file.tellg() > 1024 * 1024) {
            label_status_ = "Choose a readable INI or CSV up to 1 MiB";
          } else {
            file.seekg(0);
            std::stringstream text;
            text << file.rdbuf();
            auto imported = label_importer_(text.str());
            if (imported.ok()) {
              label_status_ =
                  *imported == 0
                      ? "All sheet names already set"
                      : absl::StrFormat(
                            "Added %d names. Save the project to keep them",
                            *imported);
              label_edit_sheet_ = -1;
            } else {
              label_status_ = std::string(imported.status().message());
            }
          }
        }
      }
      HOVER_HINT(
          "Fill unnamed sheets from a [labels_graphics] INI or Spritesets "
          "CSV.\nExisting names stay in place.");
    }
  }
  if (!label_status_.empty()) {
    ImGui::TextWrapped("%s", label_status_.c_str());
  }
}

void SheetBrowserPanel::DrawInspectorSummaryCard(
    uint16_t sheet_id, const SheetClassification& info) {
  if (expand_used_for_sheet_ != sheet_id) {
    expand_used_for_sheet_ = sheet_id;
    expand_all_ow_used_ = false;
    expand_all_room_used_ = false;
    action_status_.clear();
  }

  const bool is_modified = state_->modified_sheets.count(sheet_id) > 0;
  const SheetSourceOrigin origin = ResolveSourceOrigin(sheet_id);
  std::string source_sha1;
  const SheetRomSyncState rom_sync =
      ResolveRomSyncState(sheet_id, origin, &source_sha1);
  const auto& arena_sheets = gfx::Arena::Get().gfx_sheets();
  const gfx::Bitmap* active_bitmap =
      sheet_id < arena_sheets.size() ? &arena_sheets[sheet_id] : nullptr;
  const SheetCardPresentation card =
      BuildCardPresentation(sheet_id, info, active_bitmap);

  ImGui::BeginChild("##SheetSummaryCard", ImVec2(0, 0),
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);

  // Header line: Hex/Dec ID + dirty state pill + BPP badge.
  ImGui::AlignTextToFramePadding();
  ImGui::Text("Sheet $%02X", sheet_id);
  ImGui::SameLine();
  ImGui::TextDisabled("(%d)", sheet_id);
  ImGui::SameLine();
  if (is_modified) {
    ImGui::TextColored(gui::GetModifiedColor(), ICON_MD_EDIT " Modified");
  } else {
    ImGui::TextDisabled(ICON_MD_CHECK_CIRCLE_OUTLINE " Clean");
  }

  // Semantic role pill + BPP + Source format + Sync/State badge.
  {
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    float cursor_x = pos.x;
    const ImVec4 fill = SemanticCategoryColor(info.category);
    const ImU32 bg = ImGui::ColorConvertFloat4ToU32(fill);
    const ImU32 fg = ImGui::ColorConvertFloat4ToU32(
        gui::TextColorForFill(fill, ImGui::GetStyleColorVec4(ImGuiCol_Text),
                              ImGui::GetStyleColorVec4(ImGuiCol_WindowBg)));
    DrawPillBadge(draw, ImVec2(cursor_x, pos.y), info.label, bg, fg);
    cursor_x += CalcPillBadgeWidth(info.label) + 5.0f;

    const std::string& bpp_str =
        card.bpp_text.empty() ? info.bpp_label : card.bpp_text;
    DrawPillBadge(draw, ImVec2(cursor_x, pos.y), bpp_str,
                  ImGui::GetColorU32(ImGuiCol_Header),
                  ImGui::GetColorU32(ImGuiCol_Text));
    cursor_x += CalcPillBadgeWidth(bpp_str) + 5.0f;

    if (!card.source_badge.empty()) {
      const ImVec4 src_fill = BadgeToneFill(card.source_tone);
      DrawPillBadge(draw, ImVec2(cursor_x, pos.y), card.source_badge,
                    ImGui::ColorConvertFloat4ToU32(src_fill),
                    BadgeToneTextU32(card.source_tone, src_fill));
      cursor_x += CalcPillBadgeWidth(card.source_badge) + 5.0f;
    }

    if (!card.state_badge.empty()) {
      const ImVec4 state_fill = BadgeToneFill(card.state_tone);
      DrawPillBadge(draw, ImVec2(cursor_x, pos.y), card.state_badge,
                    ImGui::ColorConvertFloat4ToU32(state_fill),
                    BadgeToneTextU32(card.state_tone, state_fill));
      cursor_x += CalcPillBadgeWidth(card.state_badge) + 5.0f;
    }

    ImGui::Dummy(ImVec2(cursor_x - pos.x, ImGui::GetTextLineHeight() + 4.0f));
  }

  if (!info.secondary_note.empty()) {
    ImGui::TextDisabled("%s", info.secondary_note.c_str());
  }

  DrawSheetLabelEditor(sheet_id);

  // Provenance & source path / ROM sync / spec note.
  ImGui::TextDisabled("Origin:");
  ImGui::SameLine();
  ImGui::TextWrapped("%s", card.provenance_summary.c_str());

  if (origin.is_source_backed_in_plane) {
    ImGui::TextDisabled("ROM sync:");
    ImGui::SameLine();
    const ImVec4 sync_col =
        rom_sync == SheetRomSyncState::kMatchesRom
            ? gui::GetSuccessColor()
            : (rom_sync == SheetRomSyncState::kDiffersFromRom ||
                       rom_sync == SheetRomSyncState::kSourceOnly
                   ? gui::GetWarningColor()
                   : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextColored(sync_col, "%s", SheetRomSyncLabel(rom_sync));
    if (!is_modified && active_bitmap != nullptr &&
        active_bitmap->is_active() &&
        !LoadedPixelsMatchSource(origin, active_bitmap->vector())) {
      ImGui::TextColored(
          gui::GetWarningColor(), "%s",
          "Loaded thumbnail pixels do not match the active plane's source "
          "file.");
    }
  } else if (origin.has_source_in_other_worlds) {
    ImGui::TextDisabled(
        "Other worlds: source-backed in %s",
        FormatWorldListCompact(origin.other_source_worlds).c_str());
  }

  if (CanEditOosgWorldSheet(*state_, sheet_id)) {
    ImGui::TextDisabled("OOSG Plane:");
    ImGui::SameLine();
    ImGui::TextColored(gui::GetPrimaryVec4(), "%s",
                       OosgWorldDisplayName(state_->oosg_edit_world));
    const auto mod_it = state_->oosg_modified_worlds.find(sheet_id);
    if (mod_it != state_->oosg_modified_worlds.end() &&
        mod_it->second.contains(state_->oosg_edit_world)) {
      ImGui::SameLine();
      ImGui::TextColored(gui::GetModifiedColor(), "(modified)");
    }
  } else if (shared_sheet_query_ && shared_sheet_query_(sheet_id)) {
    ImGui::TextColored(
        gui::GetWarningColor(), ICON_MD_PUBLIC
        " Shared ROM sheet ($00-$DE) — edits affect all consumers");
  }

  const std::string src_path = SheetSourcePath(sheet_id);
  if (!src_path.empty()) {
    const std::string rel = std::filesystem::path(src_path).filename().string();
    ImGui::TextDisabled("File:");
    ImGui::SameLine();
    ImGui::TextWrapped("%s", src_path.c_str());
    if (ImGui::IsItemHovered() && rel != src_path) {
      ImGui::SetTooltip("%s", src_path.c_str());
    }
  }
  const std::string spec_note = SheetSpecNote(sheet_id);
  if (!spec_note.empty()) {
    ImGui::TextDisabled("Spec note:");
    ImGui::TextWrapped("%s", spec_note.c_str());
  }

  // Active preview palette name.
  if (const auto* sel = state_->PreviewPalette(sheet_id)) {
    const std::string pal_name =
        sel->group.empty()
            ? (!sel->label.empty() ? sel->label : "Custom .pal")
            : DescribePaletteEntry(sel->group, sel->palette, palette_catalog(),
                                   game_data_);
    const std::string row_name =
        sel->group.empty() ? absl::StrFormat("Row %d", sel->row + 1)
                           : DescribeSubpaletteRow(sel->group, sel->palette,
                                                   sel->row, palette_catalog());
    ImGui::TextDisabled("Palette: %s · %s", pal_name.c_str(), row_name.c_str());
  }

  // Primary Quick Actions: Edit in Pixel Editor + Send to Scratch.
  ImGui::Spacing();
  {
    const ImVec4 primary_col = gui::GetPrimaryVec4();
    const ImVec4 primary_text = gui::TextColorForFill(
        primary_col, ImGui::GetStyleColorVec4(ImGuiCol_Text),
        ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
    const auto hover_col =
        gui::ThemeManager::Get().DeriveInteractiveHover(gui::GetPrimary());
    gui::StyleColorGuard btn_col({
        {ImGuiCol_Button, primary_col},
        {ImGuiCol_ButtonHovered, hover_col},
        {ImGuiCol_Text, primary_text},
    });
    if (ImGui::Button(ICON_MD_BRUSH " Edit in Pixel Editor")) {
      TriggerEditInPixelEditor(sheet_id);
    }
    gui::AutoRegisterLastItem("button", "Edit in Pixel Editor");
  }
  HOVER_HINT("Select this sheet and focus it inside Pixel Editor");

  const float scratch_w =
      ImGui::CalcTextSize(ICON_MD_ADD_PHOTO_ALTERNATE " Send to Scratch").x +
      ImGui::GetStyle().FramePadding.x * 2.0f;
  if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + scratch_w <=
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x) {
    ImGui::SameLine();
  }
  if (ImGui::Button(ICON_MD_ADD_PHOTO_ALTERNATE " Send to Scratch")) {
    TriggerSendToScratch(sheet_id);
  }
  gui::AutoRegisterLastItem("button", "Send to Scratch");
  HOVER_HINT(
      "Copy this sheet's current pixels and palette into Graphics Scratch");

  if (!action_status_.empty()) {
    ImGui::TextColored(action_status_is_error_ ? gui::GetWarningColor()
                                               : gui::GetSuccessColor(),
                       "%s", action_status_.c_str());
  }

  ImGui::EndChild();
}

void SheetBrowserPanel::DrawInspectorWhereUsed(
    uint16_t sheet_id, const SheetClassification& info) {
  (void)info;
  if (!ImGui::CollapsingHeader(tr("Where Used###SheetWhereUsed"),
                               ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }

  const core::SheetAssociationEntry* assoc =
      sheet_associations() != nullptr ? sheet_associations()->Find(sheet_id)
                                      : nullptr;

  std::vector<usage_preview::SheetAreaUsage> ow_areas;
  std::vector<usage_preview::SheetRoomUsage> rooms;
  std::vector<int> spritesets;
  std::vector<int> main_blocksets;
  std::vector<int> room_blocksets;
  std::vector<std::string> sprite_labels;
  bool engine_loaded = false;

  if (inventory_.has_value() && sheet_id < inventory_->sheets.size()) {
    const auto& entry = inventory_->sheets[sheet_id];
    ow_areas = usage_preview::FindOverworldAreasUsingSheetInInventory(
        *inventory_, sheet_id);
    rooms =
        usage_preview::FindRoomsUsingSheetInInventory(*inventory_, sheet_id);
    spritesets = entry.usage.spritesets;
    main_blocksets = entry.usage.main_blocksets;
    room_blocksets = entry.usage.room_blocksets;
    sprite_labels = entry.labels;
    engine_loaded = entry.engine_loaded;
    if (auto consumers =
            zelda3::BuildGfxSheetConsumerReport(*inventory_, sheet_id);
        consumers.ok()) {
      std::map<std::string, int> counts;
      for (const auto& row : consumers->consumers) {
        ++counts[row.kind];
      }
      if (!counts.empty()) {
        std::string summary;
        for (const auto& [kind, count] : counts) {
          if (!summary.empty()) {
            summary += "  ";
          }
          summary += absl::StrFormat("%s %d", kind, count);
        }
        ImGui::TextDisabled("%s", summary.c_str());
        if (consumers->shared_sheet_domains > 1) {
          ImGui::TextColored(
              gui::GetWarningColor(), "%s",
              "Shared sheet: edits affect more than one domain.");
        }
      }
    }
  }

  const bool has_assoc_links =
      assoc != nullptr &&
      (!assoc->linked_maps.empty() || !assoc->linked_rooms.empty() ||
       !assoc->linked_sprites.empty() || !assoc->planning_targets.empty());
  const bool has_any = !ow_areas.empty() || !rooms.empty() ||
                       !spritesets.empty() || !main_blocksets.empty() ||
                       !room_blocksets.empty() || has_assoc_links;

  if (!inventory_.has_value() && !IsSourceBackedSheet(sheet_id)) {
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       inventory_error_.empty() ? "Inventory not built"
                                                : inventory_error_.c_str());
    if (ImGui::SmallButton(ICON_MD_REFRESH " Build Inventory")) {
      RefreshInventory();
    }
  }

  if (!has_any) {
    gui::DrawEmptyState(
        {engine_loaded ? ICON_MD_MEMORY : ICON_MD_LINK_OFF,
         engine_loaded ? "Engine-Loaded Sheet" : "No Table References",
         engine_loaded ? "Loaded directly by game engine routines (2bpp/raw)."
                       : "Not referenced by ROM group tables or associations.",
         nullptr,
         {},
         true});
    return;
  }

  // 1. Overworld Maps (1-click JumpToMapRequestEvent).
  if (!ow_areas.empty()) {
    ImGui::TextDisabled("Overworld Maps (%zu):", ow_areas.size());
    const float row_right =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    const size_t limit = expand_all_ow_used_
                             ? ow_areas.size()
                             : std::min<size_t>(ow_areas.size(), 10);
    bool first = true;
    for (size_t i = 0; i < limit; ++i) {
      const auto& area = ow_areas[i];
      const char* world_tag =
          area.world == 0 ? "LW" : (area.world == 1 ? "DW" : "SW");
      const std::string name = ResolveMapDisplayName(area.area_id);
      const std::string pill =
          name.empty() ? absl::StrFormat("$%02X %s", area.area_id, world_tag)
                       : absl::StrFormat("$%02X %s", area.area_id, name);
      const std::string tip = absl::StrFormat(
          "Jump to Overworld Map $%02X (%s)%s", area.area_id, world_tag,
          area.slot >= 0 ? absl::StrFormat(" · Slot %d%s", area.slot,
                                           area.is_sprite ? " (Sprite)" : "")
                         : (area.is_sprite ? " · Sprite" : ""));
      DrawWrappedPill(
          absl::StrFormat("ow_%d", area.area_id).c_str(), pill, tip.c_str(),
          [area_id = area.area_id]() {
            PublishAssociationJump(AssociationLinkKind::kMap, area_id);
          },
          first, row_right);
    }
    if (ow_areas.size() > 10) {
      ImGui::SameLine();
      if (ImGui::SmallButton(
              expand_all_ow_used_
                  ? "Show fewer##OwUsed"
                  : absl::StrFormat("+%zu more##OwUsed", ow_areas.size() - 10)
                        .c_str())) {
        expand_all_ow_used_ = !expand_all_ow_used_;
      }
    }
  }

  // 2. Dungeon Rooms & Blocksets (1-click JumpToRoomRequestEvent).
  if (!rooms.empty() || !room_blocksets.empty() || !main_blocksets.empty()) {
    // Prioritize direct roomset & spriteset rooms ahead of default main0 rooms.
    std::vector<usage_preview::SheetRoomUsage> ordered_rooms = rooms;
    std::stable_sort(
        ordered_rooms.begin(), ordered_rooms.end(),
        [](const auto& a, const auto& b) {
          const int pa = (a.in_bg_roomset ? 2 : 0) + (a.in_spriteset ? 1 : 0);
          const int pb = (b.in_bg_roomset ? 2 : 0) + (b.in_spriteset ? 1 : 0);
          return pa > pb;
        });
    if (!ordered_rooms.empty()) {
      ImGui::TextDisabled("Dungeon Rooms (%zu):", ordered_rooms.size());
      const float row_right =
          ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
      const size_t limit = expand_all_room_used_
                               ? ordered_rooms.size()
                               : std::min<size_t>(ordered_rooms.size(), 10);
      bool first = true;
      for (size_t i = 0; i < limit; ++i) {
        const auto& rm = ordered_rooms[i];
        const std::string name = ResolveRoomDisplayName(rm.room_id);
        const std::string pill =
            name.empty() ? absl::StrFormat("$%03X", rm.room_id)
                         : absl::StrFormat("$%03X %s", rm.room_id, name);
        std::vector<const char*> via;
        if (rm.in_bg_roomset)
          via.push_back("Room Blockset");
        if (rm.in_spriteset)
          via.push_back("Spriteset");
        if (rm.in_bg_main_default)
          via.push_back("Main Blockset 00");
        const std::string tip = absl::StrFormat(
            "Jump to Dungeon Room $%03X (%s)", rm.room_id,
            via.empty() ? "Blockset" : absl::StrJoin(via, ", "));
        DrawWrappedPill(
            absl::StrFormat("rm_%d", rm.room_id).c_str(), pill, tip.c_str(),
            [room_id = rm.room_id]() {
              PublishAssociationJump(AssociationLinkKind::kRoom, room_id);
            },
            first, row_right);
      }
      if (ordered_rooms.size() > 10) {
        ImGui::SameLine();
        if (ImGui::SmallButton(expand_all_room_used_
                                   ? "Show fewer##RmUsed"
                                   : absl::StrFormat("+%zu more##RmUsed",
                                                     ordered_rooms.size() - 10)
                                         .c_str())) {
          expand_all_room_used_ = !expand_all_room_used_;
        }
      }
    }
    if (!main_blocksets.empty()) {
      ImGui::TextDisabled("Main Blocksets (%zu): %s", main_blocksets.size(),
                          HexList(main_blocksets).c_str());
    }
    if (!room_blocksets.empty()) {
      ImGui::TextDisabled("Room Blocksets (%zu): %s", room_blocksets.size(),
                          HexList(room_blocksets).c_str());
    }
  }

  // 3. Spritesets & Sprite Labels.
  if (!spritesets.empty() || !sprite_labels.empty()) {
    if (!spritesets.empty()) {
      ImGui::TextDisabled("Spritesets (%zu): %s", spritesets.size(),
                          HexList(spritesets).c_str());
    }
    if (!sprite_labels.empty()) {
      ImGui::TextWrapped("Sprite labels: %s",
                         absl::StrJoin(sprite_labels, "; ").c_str());
    }
  }

  // 4. Project Sheet Associations (explicit linked maps/rooms/sprites/targets).
  if (assoc != nullptr && has_assoc_links) {
    DrawAssociationLinkPills("sheet_assoc_maps", "Linked Maps",
                             assoc->linked_maps, AssociationLinkKind::kMap,
                             "Jump to Overworld Map");
    DrawAssociationLinkPills("sheet_assoc_rooms", "Linked Rooms",
                             assoc->linked_rooms, AssociationLinkKind::kRoom,
                             "Jump to Dungeon Room");
    DrawAssociationLinkPills(
        "sheet_assoc_sprites", "Linked Sprites", assoc->linked_sprites,
        AssociationLinkKind::kSprite, "Jump to Sprite Directory");
    DrawPlanningTargetPills("sheet_assoc_planning", "Planning Targets",
                            assoc->planning_targets);
  }
}

void SheetBrowserPanel::DrawInspectorAdvancedDetails(
    uint16_t sheet_id, const SheetClassification& info) {
  (void)info;
  const bool open =
      ImGui::CollapsingHeader(tr("Advanced Details###SheetAdvancedDetails"));
  gui::AutoRegisterLastItem("header", "Advanced Details");
  if (!open) {
    return;
  }
  if (ImGui::SmallButton(ICON_MD_REFRESH " Refresh Inventory")) {
    RefreshInventory();
  }
  HOVER_HINT(
      "Re-read the ROM buffer (saved sheets, group tables, areas, rooms). "
      "Unsaved pixel edits are not included.");
  ImGui::SameLine();
  ImGui::Checkbox(tr("Show free 16x16"), &show_free_blocks_);
  HOVER_HINT("Outline empty, unreserved 16x16 blocks on the thumbnails");

  const SheetSourceOrigin origin = ResolveSourceOrigin(sheet_id);
  std::string source_sha1;
  const SheetRomSyncState rom_sync =
      ResolveRomSyncState(sheet_id, origin, &source_sha1);
  if (origin.is_source_backed_in_plane) {
    ImGui::TextDisabled("Source format: %s%s",
                        SheetSourceFormatLabel(origin.format),
                        origin.is_identity_override ? " (identity)" : "");
    if (!origin.worlds.empty()) {
      ImGui::TextDisabled("Source worlds: %s",
                          FormatWorldListCompact(origin.worlds).c_str());
    }
    if (!origin.flag.empty()) {
      ImGui::TextDisabled("Active define: !%s", origin.flag.c_str());
    }
    if (!source_sha1.empty()) {
      ImGui::TextDisabled("Source SHA-1 (3bpp): %s (%s)", source_sha1.c_str(),
                          SheetRomSyncLabel(rom_sync));
    }
    ImGui::TextWrapped("Source path: %s", origin.source_path.c_str());
    ImGui::TextWrapped(
        "Saved atomically to the repository source file on normal Save "
        "Project. Base ROM bytes are unchanged.");
  } else if (origin.has_source_in_other_worlds) {
    ImGui::TextDisabled(
        "No source file in active plane; source-backed in %s.",
        FormatWorldListCompact(origin.other_source_worlds).c_str());
  }

  if (const auto* sel = state_->PreviewPalette(sheet_id)) {
    if (sel->group.empty()) {
      ImGui::TextDisabled(
          "Raw palette: %s (row %d, %s)",
          sel->pal_file.empty() ? "Custom .pal" : sel->pal_file.c_str(),
          sel->row, sel->half_offset == 8 ? "HIGH" : "LOW");
    } else {
      ImGui::TextDisabled("Raw palette: %s[%d] row %d (%s)", sel->group.c_str(),
                          sel->palette, sel->row,
                          sel->half_offset == 8 ? "HIGH" : "LOW");
    }
  }

  if (inventory_.has_value() && sheet_id < inventory_->sheets.size()) {
    const auto& entry = inventory_->sheets[sheet_id];
    ImGui::Text("%s  PC 0x%06X", zelda3::GfxSheetInventoryKindName(entry.kind),
                entry.pc);
    if (entry.stored_bytes.has_value()) {
      ImGui::SameLine();
      ImGui::Text(tr("stored %zu bytes"), *entry.stored_bytes);
    }
    if (entry.sprite_value.has_value()) {
      ImGui::SameLine();
      ImGui::Text(tr("sprite byte 0x%02X"), *entry.sprite_value);
    }
    if (!entry.sha1.empty()) {
      ImGui::TextDisabled("SHA-1 (0x600): %s", entry.sha1.c_str());
    }
    if (!entry.error.empty()) {
      ImGui::TextColored(gui::GetErrorColor(), "%s", entry.error.c_str());
    }
    if (entry.reserved) {
      ImGui::TextColored(gui::GetErrorColor(),
                         ICON_MD_BLOCK " Reserved: never written, not free");
    }
    if (entry.flagged) {
      ImGui::TextColored(gui::GetWarningColor(),
                         ICON_MD_FLAG " Flagged: ask the owner before use");
    }
    if (entry.engine_loaded) {
      ImGui::TextColored(gui::GetInfoColor(),
                         ICON_MD_MEMORY " Engine-loaded (raw or 2bpp)");
    }
    const auto free_blocks = entry.FreeBlocks();
    if (entry.has_block_stats) {
      ImGui::Text(tr("Free 16x16 blocks: %zu of 16  (empty 8x8 tiles: %d)"),
                  free_blocks.size(), entry.empty_8x8);
      if (!free_blocks.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("[%s]", HexList(free_blocks).c_str());
      }
      if (!entry.reserved_blocks.empty()) {
        ImGui::Text(tr("Reserved blocks: %s"),
                    absl::StrJoin(entry.reserved_blocks, " ").c_str());
      }
    }
    auto format_u16_list = [](const std::vector<uint16_t>& ids) {
      return absl::StrJoin(ids, " ", [](std::string* out, uint16_t v) {
        out->append(absl::StrFormat("%02X", v));
      });
    };
    if (!entry.shares_pointer_with.empty()) {
      ImGui::TextDisabled("Shares pointer with: %s",
                          format_u16_list(entry.shares_pointer_with).c_str());
    }
    if (!entry.same_content_as.empty()) {
      ImGui::TextDisabled("Same content as: %s",
                          format_u16_list(entry.same_content_as).c_str());
    }
  }

  if (const auto* associations = sheet_associations()) {
    if (const auto* assoc = associations->Find(sheet_id)) {
      if (assoc->default_palette.has_value()) {
        const auto& dp = *assoc->default_palette;
        if (!dp.pal_file.empty()) {
          ImGui::TextWrapped("Assoc default .pal: %s", dp.pal_file.c_str());
        } else {
          ImGui::TextDisabled("Assoc default palette: %s[%d] row %d",
                              dp.group.c_str(), dp.index, dp.row);
        }
      }
    }
  }
}

void SheetBrowserPanel::DrawSelectedSheetInfo() {
  const uint16_t sheet_id = state_->current_sheet_id;
  const SheetClassification info = ClassifyGraphicsSheet(
      sheet_id, game_data_, inventory_, sheet_associations());
  DrawInspectorSummaryCard(sheet_id, info);
  ImGui::Spacing();
  DrawInspectorWhereUsed(sheet_id, info);
  DrawInspectorAdvancedDetails(sheet_id, info);
  ImGui::Separator();
}

std::string SheetBrowserPanel::SheetUsageSummary(uint16_t sheet_id) const {
  if (!inventory_.has_value() || sheet_id >= inventory_->sheets.size()) {
    return {};
  }
  const auto& use = inventory_->sheets[sheet_id].usage;
  std::vector<std::string> parts;
  auto add = [&parts](size_t count, const char* what) {
    if (count > 0) {
      parts.push_back(absl::StrFormat("%zu %s", count, what));
    }
  };
  add(use.main_blocksets.size(), "main blocksets");
  add(use.room_blocksets.size(), "room blocksets");
  add(use.spritesets.size(), "spritesets");
  add(use.ow_areas_static.size() + use.ow_areas_sprite.size(), "OW areas");
  add(use.rooms_sprite.size(), "rooms");
  return parts.empty() ? std::string("no table uses it")
                       : "used by " + absl::StrJoin(parts, ", ");
}

void SheetBrowserPanel::DrawSharedSheetWarning() {
  const uint16_t sheet_id = state_->current_sheet_id;
  if (!shared_sheet_query_ || !shared_sheet_query_(sheet_id))
    return;
  const std::string usage = SheetUsageSummary(sheet_id);
  const bool is_shared_global = sheet_id < 0xDF;
  ImGui::TextColored(
      gui::GetWarningColor(),
      is_shared_global ? ICON_MD_WARNING " Shared Global $%02X (%s)"
                       : ICON_MD_WARNING
          " Sheet $%02X is shared across areas (%s)",
      sheet_id, usage.empty() ? "multiple loaders" : usage.c_str());
  HOVER_HINT(
      "The project's graphics source does not isolate this sheet into a "
      "per-world OOSG slot ($DF–$FE). Saving writes directly to the shared ROM "
      "sheet and affects every area/blockset loading it.");
}

void SheetBrowserPanel::DrawPendingSave() {
  if (!save_planner_ || state_->modified_sheets.empty()) {
    return;
  }
  if (!ImGui::CollapsingHeader(
          absl::StrFormat("Pending graphics save (%zu)###PendingSave",
                          state_->modified_sheets.size())
              .c_str(),
          ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  if (ImGui::SmallButton(ICON_MD_FACT_CHECK " Check save plan")) {
    auto plan = save_planner_();
    save_plan_sheets_ = state_->modified_sheets;
    if (plan.ok()) {
      save_plan_ = std::move(*plan);
      save_plan_error_.clear();
    } else {
      save_plan_.clear();
      save_plan_error_ = std::string(plan.status().message());
    }
  }
  HOVER_HINT(
      "Checks every dirty sheet against its source or ROM save contract. "
      "Source sheets are published by normal Save Project; compiled ROM bytes "
      "stay unchanged.");
  if (!save_plan_error_.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), "%s", save_plan_error_.c_str());
    return;
  }
  if (save_plan_.empty()) {
    ImGui::TextDisabled("%s", tr("Check the plan before saving graphics."));
    return;
  }
  if (save_plan_sheets_ != state_->modified_sheets) {
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       tr("Edits changed since the check; check again."));
  }
  for (const auto& entry : save_plan_) {
    const ImVec4 color =
        !entry.refusal.empty() ? gui::GetErrorColor()
        : entry.placement == zelda3::GfxSheetPlacement::kRelocated
            ? gui::GetWarningColor()
            : gui::GetSuccessColor();
    ImGui::TextColored(color, "%s",
                       DescribeGraphicsSavePlanEntry(entry).c_str());
    if (shared_sheet_query_ && shared_sheet_query_(entry.sheet_id)) {
      ImGui::SameLine();
      ImGui::TextColored(gui::GetWarningColor(), "%s", tr("shared sheet"));
    }
    const std::string usage = SheetUsageSummary(entry.sheet_id);
    if (!usage.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("%s", usage.c_str());
    }
  }
}

void SheetBrowserPanel::SetPngStatus(std::string message, bool is_error) {
  png_status_ = std::move(message);
  png_status_is_error_ = is_error;
}

absl::StatusOr<zelda3::SheetPalette> SheetBrowserPanel::PngPalette(
    int sheet_id) {
  if (png_palette_mode_ == 0) {
    return zelda3::GrayscaleSheetPalette();
  }
  if (rom_ == nullptr || game_data_ == nullptr || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("Open a ROM to use room palettes");
  }
  if (png_palette_mode_ == 4) {
    const auto* target = state_->SourceTarget();
    if (target == nullptr || state_->game_data != game_data_ ||
        target->sheet_id != sheet_id || target->palette.size() != 8) {
      return absl::FailedPreconditionError(
          "Use Edit Graphics from a source tile to supply its palette");
    }
    zelda3::SheetPalette palette;
    for (int i = 0; i < 8; ++i) {
      const auto rgb = target->palette[i].rgb();
      palette[i] = {static_cast<uint8_t>(rgb.x), static_cast<uint8_t>(rgb.y),
                    static_cast<uint8_t>(rgb.z)};
    }
    return palette;
  }
  if (png_palette_mode_ == 3) {
    auto context = zelda3::ResolveRoomSheetPalette(
        *rom_, *game_data_, png_room_, png_room_slot_, png_palette_row_);
    if (!context.ok())
      return context.status();
    if (sheet_id != context->background.sheets[png_room_slot_]) {
      return absl::FailedPreconditionError(
          "Choose a room slot that loads the selected sheet");
    }
    return context->colors;
  }
  return png_palette_mode_ == 1
             ? zelda3::RoomBackgroundSheetPalette(*rom_, *game_data_, png_room_,
                                                  png_palette_row_)
             : zelda3::RoomSpriteSheetPalette(
                   *rom_, *game_data_, png_room_, png_palette_row_,
                   zelda3::IsHighHalfSpriteSheet(sheet_id));
}

void SheetBrowserPanel::DrawPngTransfer(uint16_t sheet_id) {
  if (!ImGui::CollapsingHeader(tr("PNG export and import###SheetPng"))) {
    gui::AutoRegisterLastItem("header", "PNG export and import");
    return;
  }
  gui::AutoRegisterLastItem("header", "PNG export and import");
  ImGui::BeginChild("##SheetTransfer", ImVec2(0, 220), ImGuiChildFlags_Borders);
  // The Arena holds the last loaded ROM's sheets; only work on this one's.
  const bool arena_is_ours = game_data_ != nullptr &&
                             gfx::Arena::Get().gfx_sheets_owner() == game_data_;
  if (!arena_is_ours) {
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       tr("The sheets in memory belong to another open ROM."));
    ImGui::EndChild();
    return;
  }

  const char* modes[] = {tr("Grayscale"), tr("Background row (left half)"),
                         tr("Room sprite row"), tr("Room background slot"),
                         tr("Selected source tile")};
  ImGui::SetNextItemWidth(gui::ScaledPx(180.0f));
  ImGui::Combo(tr("Palette##png"), &png_palette_mode_, modes,
               IM_ARRAYSIZE(modes));
  {
    gui::DisabledScope disabled_room(png_palette_mode_ == 4);
    ImGui::SetNextItemWidth(gui::ScaledPx(90.0f));
    ImGui::InputInt(tr("Room##png"), &png_room_, 1, 16,
                    ImGuiInputTextFlags_CharsHexadecimal);
    png_room_ = std::clamp(png_room_, 0, 295);
    if (png_palette_mode_ != 0) {
      ImGui::SameLine();
      ImGui::SetNextItemWidth(gui::ScaledPx(90.0f));
      ImGui::SliderInt(tr("Row##png"), &png_palette_row_, 0, 7);
    }
    HOVER_HINT(
        "The room picks the palette rows and, for room PNGs, the room's 8 "
        "background sheets.");
  }
  if (png_palette_mode_ == 4) {
    const auto* target = state_->SourceTarget();
    ImGui::TextWrapped(
        "%s", target != nullptr
                  ? target->label.c_str()
                  : "Use Edit Graphics from the tile you want to work on.");
  }
  if (png_palette_mode_ == 3 && rom_ != nullptr && game_data_ != nullptr) {
    const auto room = zelda3::LoadRoomHeaderFromRom(rom_, png_room_);
    const auto set = zelda3::ResolveRoomBackgroundSet(*game_data_, png_room_,
                                                      room.blockset());
    std::vector<int> matches;
    for (int slot = 0; slot < 8; ++slot) {
      if (set.sheets[slot] == sheet_id)
        matches.push_back(slot);
    }
    if (std::find(matches.begin(), matches.end(), png_room_slot_) ==
        matches.end()) {
      png_room_slot_ = matches.size() == 1 ? matches.front() : -1;
    }
    auto slot_label = [&](int slot) {
      return absl::StrFormat(
          "Slot %d / %s half", slot,
          zelda3::DungeonBackgroundPaletteOffset(set.main_blockset, slot) == 8
              ? "right"
              : "left");
    };
    const std::string selected =
        png_room_slot_ < 0 ? (matches.empty() ? "Sheet not loaded by this room"
                                              : "Choose a loaded slot")
                           : slot_label(png_room_slot_);
    if (ImGui::BeginCombo(tr("Loaded slot##png"), selected.c_str())) {
      for (int slot : matches) {
        if (ImGui::Selectable(slot_label(slot).c_str(),
                              slot == png_room_slot_)) {
          png_room_slot_ = slot;
        }
      }
      ImGui::EndCombo();
    }
    HOVER_HINT(
        "Uses the saved room header and its default entrance graphics. "
        "Inherited entrance "
        "choices may differ from a particular gameplay route. PNG "
        "indices stay 0-7; slot 7's animation overlay is not included.");
  }
  ImGui::SetNextItemWidth(gui::ScaledPx(320.0f));
  ImGui::InputTextWithHint("File##PngPath", tr("empty: choose in a dialog"),
                           &png_path_);
  HOVER_HINT(
      "PNG path for the export and import buttons. Leave it empty to choose "
      "the file in a dialog.");
  ImGui::SetNextItemWidth(gui::ScaledPx(90.0f));
  ImGui::InputInt(tr("At block##png"), &png_first_block_);
  png_first_block_ = std::clamp(png_first_block_, 0, 15);
  HOVER_HINT(
      "The 16x16 block (0-15, 8 per row) where an imported sheet PNG starts; "
      "pick a free block from the usage list above.");

  const auto& sheets = gfx::Arena::Get().gfx_sheets();
  const std::vector<uint8_t> pixels = sheet_id < sheets.size()
                                          ? sheets[sheet_id].vector()
                                          : std::vector<uint8_t>{};
  util::FileDialogOptions png_filter;
  png_filter.filters.push_back({"PNG image", "png"});
  // The typed path wins; otherwise ask with a dialog.
  auto save_path = [this](const std::string& default_name) {
    return png_path_.empty() ? util::FileDialogWrapper::ShowSaveFileDialog(
                                   default_name, "png")
                             : png_path_;
  };
  auto open_path = [this, &png_filter]() {
    return png_path_.empty()
               ? util::FileDialogWrapper::ShowOpenFileDialog(png_filter)
               : png_path_;
  };

  if (ImGui::Button(ICON_MD_FILE_DOWNLOAD " Export sheet PNG")) {
    ExportSheetPngWithDialog(sheet_id);
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_FILE_UPLOAD " Import into sheet")) {
    auto palette = PngPalette(sheet_id);
    const std::string path = palette.ok() ? open_path() : std::string();
    if (!palette.ok()) {
      SetPngStatus(std::string(palette.status().message()), true);
    } else if (!path.empty()) {
      auto bytes = util::ReadBinaryFile(path);
      auto preview =
          bytes.ok() ? PreviewSheetPngImport(sheet_id, pixels, *bytes, *palette,
                                             png_first_block_)
                     : absl::StatusOr<SheetPngImportPreview>(bytes.status());
      if (!preview.ok()) {
        png_pending_.clear();
        SetPngStatus(std::string(preview.status().message()), true);
      } else {
        png_pending_ = {*preview};
        SetPngStatus("Preview of " + path, false);
      }
    }
  }

  {
    gui::DisabledScope disabled_room_png(png_palette_mode_ >= 3);
    if (ImGui::Button(ICON_MD_FILE_DOWNLOAD " Export room PNG")) {
      auto palette = PngPalette();
      if (!palette.ok()) {
        SetPngStatus(std::string(palette.status().message()), true);
      } else if (rom_ != nullptr && game_data_ != nullptr) {
        const auto sets =
            zelda3::ResolveAllRoomBackgroundSets(*rom_, *game_data_);
        auto png =
            zelda3::ExportRoomBackgroundPng(*rom_, sets[png_room_], *palette);
        if (!png.ok()) {
          SetPngStatus(std::string(png.status().message()), true);
        } else {
          const std::string path =
              save_path(absl::StrFormat("room_%03X_background", png_room_));
          if (!path.empty()) {
            const absl::Status status = util::WriteBinaryFile(path, *png);
            SetPngStatus(status.ok() ? "Exported " + path +
                                           " (sheets as saved in the ROM)"
                                     : std::string(status.message()),
                         !status.ok());
          }
        }
      }
    }
    HOVER_HINT(
        "128x256: the room's 8 background sheets in slot order, read from the "
        "ROM (save pixel edits first to include them). This legacy layout uses "
        "one uniform palette for all slots.");
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_FILE_UPLOAD " Import room PNG")) {
      auto palette = PngPalette();
      const std::string path = palette.ok() ? open_path() : std::string();
      if (!palette.ok()) {
        SetPngStatus(std::string(palette.status().message()), true);
      } else if (!path.empty() && rom_ != nullptr && game_data_ != nullptr) {
        const auto sets =
            zelda3::ResolveAllRoomBackgroundSets(*rom_, *game_data_);
        auto bytes = util::ReadBinaryFile(path);
        auto previews =
            bytes.ok()
                ? PreviewRoomPngImport(*rom_, sets[png_room_], *bytes, *palette)
                : absl::StatusOr<std::vector<SheetPngImportPreview>>(
                      bytes.status());
        png_pending_.clear();
        if (!previews.ok()) {
          SetPngStatus(std::string(previews.status().message()), true);
        } else {
          // The room preview starts from the ROM's sheets, so it would discard
          // unsaved pixel edits to the same sheets.
          std::vector<std::string> unsaved;
          for (const auto& preview : *previews) {
            if (state_->modified_sheets.count(preview.sheet_id) != 0) {
              unsaved.push_back(absl::StrFormat("0x%02X", preview.sheet_id));
            }
          }
          if (!unsaved.empty()) {
            SetPngStatus(absl::StrFormat("Save or discard the pixel edits to "
                                         "sheet(s) %s before a room import",
                                         absl::StrJoin(unsaved, ", ")),
                         true);
          } else {
            png_pending_ = *previews;
            SetPngStatus("Preview of " + path, false);
          }
        }
      }
    }
  }
  if (png_palette_mode_ >= 3) {
    ImGui::TextWrapped(
        "Room slot colors apply to one sheet. Use Export sheet "
        "PNG for the selected slot.");
  }
  if (!png_status_.empty()) {
    ImGui::TextColored(
        png_status_is_error_ ? gui::GetErrorColor() : gui::GetInfoColor(), "%s",
        png_status_.c_str());
  }
  if (png_pending_.empty()) {
    ImGui::EndChild();
    return;
  }
  bool any_change = false;
  for (const auto& preview : png_pending_) {
    ImGui::BulletText("%s", DescribeSheetPngImport(preview).c_str());
    any_change = any_change || !preview.changed_tiles.empty();
  }
  {
    gui::DisabledScope disabled_apply(!any_change);
    if (ImGui::Button(ICON_MD_CHECK " Apply import")) {
      std::vector<std::string> errors;
      for (const auto& preview : png_pending_) {
        const absl::Status status =
            ApplySheetPngImport(preview, *state_, undo_manager_);
        if (!status.ok()) {
          errors.push_back(std::string(status.message()));
        }
      }
      SetPngStatus(
          errors.empty()
              ? std::string("Imported; save the ROM to write the sheets")
              : absl::StrJoin(errors, "; "),
          !errors.empty());
      png_pending_.clear();
    }
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_CLOSE " Cancel")) {
    png_pending_.clear();
    SetPngStatus("Import cancelled", false);
  }
  ImGui::EndChild();
}

bool SheetBrowserPanel::PassesBrowserFilter(int sheet_id) const {
  const auto id = static_cast<uint16_t>(sheet_id);
  switch (browser_mode_) {
    case BrowserMode::kAll:
      if (show_only_modified_ && state_->modified_sheets.count(id) == 0) {
        return false;
      }
      break;
    case BrowserMode::kModified:
      if (state_->modified_sheets.count(id) == 0) {
        return false;
      }
      break;
    case BrowserMode::kUsed:
      if (!inventory_ ||
          sheet_id >= static_cast<int>(inventory_->sheets.size()) ||
          inventory_->sheets[sheet_id].unreferenced) {
        return false;
      }
      break;
    case BrowserMode::kUnused:
      if (inventory_ &&
          sheet_id < static_cast<int>(inventory_->sheets.size()) &&
          !inventory_->sheets[sheet_id].unreferenced) {
        return false;
      }
      break;
    case BrowserMode::kSourceTargets: {
      if (!state_->source_context ||
          state_->source_context->owner != state_->game_data) {
        return false;
      }
      bool in_targets = false;
      for (const auto& target : state_->source_context->targets) {
        if (target.sheet_id == id) {
          in_targets = true;
          break;
        }
      }
      if (!in_targets) {
        return false;
      }
      break;
    }
  }

  std::string_view search_raw(search_buffer_);
  while (!search_raw.empty() &&
         std::isspace(static_cast<unsigned char>(search_raw.front()))) {
    search_raw.remove_prefix(1);
  }
  while (!search_raw.empty() &&
         std::isspace(static_cast<unsigned char>(search_raw.back()))) {
    search_raw.remove_suffix(1);
  }
  const bool has_text_query =
      !search_raw.empty() && !TryParsePureHexSheetId(search_raw).has_value();

  if (!role_filter_.has_value() && !has_text_query) {
    return true;
  }

  const SheetClassification info =
      ClassifyGraphicsSheet(id, game_data_, inventory_, sheet_associations());
  if (role_filter_.has_value() && info.category != *role_filter_) {
    return false;
  }
  if (!has_text_query) {
    return true;
  }

  const std::string q = ToLowerCopy(std::string(search_raw));
  const auto matches = [&q](std::string_view haystack) {
    if (haystack.empty()) {
      return false;
    }
    return ToLowerCopy(std::string(haystack)).find(q) != std::string::npos;
  };
  if (matches(absl::StrFormat("%02x $%02x 0x%02x %d", sheet_id, sheet_id,
                              sheet_id, sheet_id))) {
    return true;
  }
  if (matches(SheetLabel(id)) || matches(info.label) ||
      matches(info.short_badge) || matches(info.provenance) ||
      matches(info.secondary_note) || matches(SheetSourcePath(id)) ||
      matches(SheetSpecNote(id)) || matches(SheetUsageSummary(id))) {
    return true;
  }
  if (inventory_ && sheet_id < static_cast<int>(inventory_->sheets.size())) {
    for (const auto& entry_label : inventory_->sheets[sheet_id].labels) {
      if (matches(entry_label)) {
        return true;
      }
    }
  }
  return false;
}

void SheetBrowserPanel::DrawHoverInspector(int sheet_id,
                                           const gfx::Bitmap& bitmap) {
  const uint16_t sid = static_cast<uint16_t>(sheet_id);
  const bool is_modified = state_->modified_sheets.count(sid) > 0;
  const SheetClassification info =
      ClassifyGraphicsSheet(sid, game_data_, inventory_, sheet_associations());
  const SheetSourceOrigin origin = ResolveSourceOrigin(sid);
  std::string source_sha1;
  const SheetRomSyncState rom_sync =
      ResolveRomSyncState(sid, origin, &source_sha1);
  const SheetCardPresentation card = BuildCardPresentation(sid, info, &bitmap);

  ImGui::BeginTooltip();
  ImGui::Text(tr("Sheet: 0x%02X (%d)"), sheet_id, sheet_id);
  if (const std::string label = SheetLabel(sid); !label.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("- %s", label.c_str());
  }
  ImGui::TextColored(SemanticCategoryColor(info.category), "[%s] %s",
                     info.short_badge.c_str(), info.label.c_str());
  const std::string& bpp_str =
      card.bpp_text.empty() ? info.bpp_label : card.bpp_text;
  if (!bpp_str.empty() || bitmap.is_active()) {
    if (bitmap.is_active()) {
      ImGui::Text(tr("%s | %dx%d | %d bpp buffer"), bpp_str.c_str(),
                  bitmap.width(), bitmap.height(), bitmap.depth());
    } else {
      ImGui::Text(tr("%s | (Inactive)"), bpp_str.c_str());
    }
  }
  if (!card.provenance_summary.empty()) {
    ImGui::TextDisabled("%s", card.provenance_summary.c_str());
  }
  if (!info.secondary_note.empty()) {
    ImGui::TextDisabled("%s", info.secondary_note.c_str());
  }
  if (is_modified) {
    ImGui::TextColored(gui::GetModifiedColor(), "%s", tr("Modified"));
  }
  const bool is_source_backed = origin.is_source_backed_in_plane;
  if (is_source_backed) {
    ImGui::TextColored(
        gui::GetPrimaryVec4(), "%s (%s)", SheetSourceFormatLabel(origin.format),
        origin.source_filename.empty() ? origin.source_path.c_str()
                                       : origin.source_filename.c_str());
    const std::string world_info = origin.worlds.empty()
                                       ? std::string("All planes")
                                       : FormatWorldListCompact(origin.worlds);
    ImGui::TextDisabled(
        "%s | %s%s",
        origin.is_global ? "Expanded $DF-$FE"
                         : (origin.is_identity_override ? "Identity Sprite"
                                                        : "Sprite Override"),
        world_info.c_str(),
        origin.flag.empty() ? ""
                            : absl::StrFormat(" | !%s", origin.flag).c_str());
    const ImVec4 sync_col =
        rom_sync == SheetRomSyncState::kMatchesRom
            ? gui::GetSuccessColor()
            : (rom_sync == SheetRomSyncState::kDiffersFromRom ||
                       rom_sync == SheetRomSyncState::kSourceOnly
                   ? gui::GetWarningColor()
                   : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextColored(sync_col, "ROM sync: %s", SheetRomSyncLabel(rom_sync));
    if (rom_sync == SheetRomSyncState::kDiffersFromRom &&
        !source_sha1.empty() && inventory_ &&
        sheet_id < static_cast<int>(inventory_->sheets.size()) &&
        !inventory_->sheets[sheet_id].sha1.empty()) {
      ImGui::TextDisabled("Source %s vs ROM %s", source_sha1.c_str(),
                          inventory_->sheets[sheet_id].sha1.c_str());
    }
    if (!is_modified && bitmap.is_active() &&
        !LoadedPixelsMatchSource(origin, bitmap.vector())) {
      ImGui::TextColored(
          gui::GetWarningColor(), "%s",
          "Loaded pixels differ from active plane's source file");
    }
  } else if (origin.has_source_in_other_worlds) {
    ImGui::TextDisabled(
        "ROM in active plane (source-backed in %s)",
        FormatWorldListCompact(origin.other_source_worlds).c_str());
  }
  if (const std::string spec_note = SheetSpecNote(sid); !spec_note.empty()) {
    ImGui::TextWrapped("Spec: %s", spec_note.c_str());
  }
  const std::string usage = SheetUsageSummary(sid);
  if (!usage.empty()) {
    ImGui::TextWrapped("%s", usage.c_str());
  }
  if (inventory_ && sheet_id < static_cast<int>(inventory_->sheets.size())) {
    const auto& entry = inventory_->sheets[sheet_id];
    if (!is_source_backed) {
      if (entry.reserved) {
        ImGui::TextColored(gui::GetErrorColor(), "%s", tr("Reserved"));
      } else if (entry.flagged) {
        ImGui::TextColored(gui::GetWarningColor(), "%s", tr("Flagged"));
      }
    }
    if (entry.has_block_stats) {
      ImGui::Text(tr("Free 16x16 blocks: %zu"), entry.FreeBlocks().size());
    }
    const auto& use = entry.usage;
    int shown = 0;
    auto chip = [&](const char* chip_label, const std::vector<int>& ids) {
      if (ids.empty() || shown >= 3) {
        return;
      }
      ImGui::BulletText("%s: %s", chip_label, HexList(ids).c_str());
      ++shown;
    };
    chip("Spritesets", use.spritesets);
    chip("Main blocksets", use.main_blocksets);
    chip("Room blocksets", use.room_blocksets);
    chip("OW areas", use.ow_areas_static);
    chip("Rooms (sprites)", use.rooms_sprite);
    if (!entry.labels.empty()) {
      ImGui::TextUnformatted(absl::StrJoin(entry.labels, "; ").c_str());
    }
  }
  if (const auto* sel = state_->PreviewPalette(sid)) {
    const bool is_browser = state_->browser_palette.has_value();
    const char* mode_tag = is_browser ? tr("Browser") : tr("Auto/Sheet");
    if (sel->group.empty()) {
      ImGui::Text(tr("Preview (%s): %s (row %d)"), mode_tag,
                  sel->label.empty() ? tr("Custom .pal") : sel->label.c_str(),
                  sel->row + 1);
    } else {
      const std::string pal_desc = DescribePaletteEntry(
          sel->group, sel->palette, palette_catalog(), game_data_);
      const std::string row_desc = DescribeSubpaletteRow(
          sel->group, sel->palette, sel->row, palette_catalog());
      const char* half_tag = "";
      if (game_data_ != nullptr) {
        const auto layout =
            InspectGraphicsPreviewPaletteLayout(*game_data_, *sel);
        if (layout.ok() && layout->supports_half_offset) {
          half_tag = sel->half_offset == 8 ? " [HIGH]" : " [LOW]";
        }
      }
      ImGui::Text(
          tr("Preview (%s): %s / %s | %s%s"), mode_tag,
          core::PaletteCatalog::DefaultGroupDisplayName(sel->group).c_str(),
          pal_desc.c_str(), row_desc.c_str(), half_tag);
    }
  }
  ImGui::TextDisabled(
      "%s",
      tr("Drag card: sheet | Shift+drag: 8x8 tile | Alt+drag: 16x16 block"));
  ImGui::EndTooltip();
}

void SheetBrowserPanel::DrawCuratedPaletteSwitcher(
    const SheetClassification& classification) {
  const bool can_preview =
      state_ != nullptr && state_->game_data != nullptr &&
      gfx::Arena::Get().gfx_sheets_owner() == state_->game_data;
  const bool is_browser_override =
      state_ != nullptr && state_->browser_palette.has_value();
  const GraphicsPaletteSelection* browser_sel =
      is_browser_override ? &*state_->browser_palette : nullptr;
  const GraphicsPaletteSelection* sheet_sel =
      state_ != nullptr ? state_->PreviewPalette(state_->current_sheet_id)
                        : nullptr;
  const GraphicsPaletteSelection* active_sel =
      browser_sel != nullptr ? browser_sel : sheet_sel;
  const std::string selected_group = active_sel ? active_sel->group : "";

  const bool auto_active = !is_browser_override && sheet_sel != nullptr;
  ImGui::AlignTextToFramePadding();
  if (auto_active) {
    ImGui::TextColored(gui::GetPrimaryVec4(), "%s", tr("Auto:"));
  } else {
    ImGui::TextUnformatted(tr("Palette:"));
  }
  HOVER_HINT(
      "Preview palette for sheets (display only; Auto tracks each sheet's "
      "role & ROM usage)");
  ImGui::SameLine(0.0f, 4.0f);

  std::string combo_label;
  if (active_sel == nullptr) {
    combo_label = tr("Loaded colors");
  } else if (active_sel->group.empty()) {
    combo_label = active_sel->label.empty() ? std::string(tr("Custom .pal"))
                                            : active_sel->label;
  } else {
    const std::string group_name =
        core::PaletteCatalog::DefaultGroupDisplayName(active_sel->group);
    combo_label =
        auto_active ? absl::StrFormat("Auto · %s", group_name) : group_name;
  }

  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const auto same_line_if_fits = [row_right](float needed_w) {
    const float sp_x = ImGui::GetStyle().ItemSpacing.x;
    if (ImGui::GetItemRectMax().x + sp_x + needed_w <= row_right) {
      ImGui::SameLine(0.0f, 4.0f);
    }
  };

  {
    gui::DisabledScope disabled_preview(!can_preview);
    const float combo_w =
        std::min(148.0f, std::max(84.0f, ImGui::GetContentRegionAvail().x));
    ImGui::SetNextItemWidth(combo_w);
    const bool open =
        ImGui::BeginCombo("##PreviewPalette", combo_label.c_str());
    gui::AutoRegisterLastItem("combo", "Preview palette");
    if (open) {
      const bool is_loaded_selected =
          !is_browser_override && sheet_sel == nullptr;
      if (ImGui::Selectable(tr("Loaded colors"), is_loaded_selected)) {
        state_->preview_palettes.clear();
        SetGraphicsPreviewPaletteForAllSheets(*state_, std::nullopt)
            .IgnoreError();
      }
      gui::AutoRegisterLastItem("selectable", "Loaded colors");

      if (rom_ != nullptr && rom_->is_loaded()) {
        if (ImGui::Selectable(tr("Auto by role & usage"), auto_active)) {
          SetGraphicsPreviewPaletteForAllSheets(*state_, std::nullopt)
              .IgnoreError();
          SeedBrowserDefaultPalettes(*state_, inventory_, sheet_associations(),
                                     palette_catalog());
        }
        gui::AutoRegisterLastItem("selectable", "Auto preview palette");
      }

      const std::vector<CuratedPaletteGroup> curated =
          BuildCuratedPaletteGroups(classification, state_->game_data);
      std::set<std::string> emitted_groups;
      bool has_recommended = false;
      for (const auto& grp : curated) {
        if (grp.recommended_for_role) {
          has_recommended = true;
          break;
        }
      }
      if (has_recommended) {
        ImGui::Separator();
        ImGui::TextDisabled("%s (%s)", tr("Recommended"),
                            classification.label.c_str());
      }
      bool emitted_other_header = false;
      for (const auto& grp : curated) {
        if (!emitted_groups.insert(grp.group_name).second) {
          continue;
        }
        if (has_recommended && !grp.recommended_for_role &&
            !emitted_other_header) {
          ImGui::Separator();
          ImGui::TextDisabled("%s", tr("All palette groups"));
          emitted_other_header = true;
        }
        const std::string item_text =
            absl::StrFormat("%s##palgrp_%s", grp.display_name, grp.group_name);
        if (ImGui::Selectable(item_text.c_str(),
                              selected_group == grp.group_name)) {
          GraphicsPaletteSelection sel;
          sel.group = grp.group_name;
          SetGraphicsPreviewPaletteForAllSheets(*state_, sel).IgnoreError();
        }
        gui::AutoRegisterLastItem(
            "selectable", absl::StrFormat("Preview group %s", grp.group_name));
      }
      ImGui::EndCombo();
    }
  }

  active_sel =
      is_browser_override
          ? (state_->browser_palette ? &*state_->browser_palette : nullptr)
          : state_->PreviewPalette(state_->current_sheet_id);
  if (!active_sel || !can_preview) {
    return;
  }

  auto choice = *active_sel;
  const auto resolved =
      ResolveGraphicsPreviewPalette(*state_->game_data, choice);
  if (!resolved.ok()) {
    return;
  }
  const core::PaletteCatalog* catalog = palette_catalog();
  const auto apply_choice = [&](const GraphicsPaletteSelection& next) {
    if (is_browser_override) {
      SetGraphicsPreviewPaletteForAllSheets(*state_, next).IgnoreError();
    } else {
      SetGraphicsPreviewPalette(*state_, state_->current_sheet_id, next)
          .IgnoreError();
    }
  };

  if (resolved->palette_count > 1 && !choice.group.empty()) {
    const std::string current_entry = DescribePaletteEntry(
        choice.group, choice.palette, catalog, state_->game_data);
    same_line_if_fits(104.0f);
    ImGui::SetNextItemWidth(
        std::min(148.0f, std::max(84.0f, ImGui::GetContentRegionAvail().x)));
    const bool entry_open =
        ImGui::BeginCombo("##CuratedPaletteIndex", current_entry.c_str());
    gui::AutoRegisterLastItem("combo", "Browser curated palette index");
    if (ImGui::IsItemHovered() && !current_entry.empty()) {
      ImGui::SetTooltip("%s", current_entry.c_str());
    }
    if (entry_open) {
      for (int idx = 0; idx < resolved->palette_count; ++idx) {
        const std::string item_desc =
            DescribePaletteEntry(choice.group, idx, catalog, state_->game_data);
        if (ImGui::Selectable(
                absl::StrFormat("%s##pal_idx_%d", item_desc, idx).c_str(),
                choice.palette == idx)) {
          choice.palette = idx;
          choice.row = 0;
          apply_choice(choice);
        }
      }
      ImGui::EndCombo();
    }
  }

  if (resolved->row_count > 1) {
    const std::string row_desc = DescribeSubpaletteRow(
        choice.group, choice.palette, choice.row, catalog);
    const std::string row_short =
        absl::StrFormat("R%d/%d", choice.row + 1, resolved->row_count);
    const float btn_sz = ImGui::GetFrameHeight();
    const float sp_x = ImGui::GetStyle().ItemSpacing.x;
    const float group_w =
        ImGui::CalcTextSize(row_short.c_str()).x + btn_sz * 2.0f + sp_x * 2.0f;
    same_line_if_fits(group_w);
    ImGui::BeginGroup();
    bool previous = false;
    {
      gui::DisabledScope disabled_prev(choice.row <= 0);
      previous = ImGui::ArrowButton("##RowDown", ImGuiDir_Left);
      gui::AutoRegisterLastItem("button", is_browser_override
                                              ? "Previous palette row"
                                              : "Browser previous palette row");
    }
    ImGui::SameLine(0.0f, 3.0f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(row_short.c_str());
    if (ImGui::IsItemHovered() && !row_desc.empty()) {
      ImGui::SetTooltip("%s", row_desc.c_str());
    }
    ImGui::SameLine(0.0f, 3.0f);
    bool next = false;
    {
      gui::DisabledScope disabled_next(choice.row + 1 >= resolved->row_count);
      next = ImGui::ArrowButton("##RowUp", ImGuiDir_Right);
      gui::AutoRegisterLastItem("button", is_browser_override
                                              ? "Next palette row"
                                              : "Browser next palette row");
    }
    if (previous || next) {
      choice.row =
          std::clamp(choice.row + (next ? 1 : -1), 0, resolved->row_count - 1);
      apply_choice(choice);
    }
    ImGui::EndGroup();
    if (ImGui::IsItemHovered() && !row_desc.empty()) {
      ImGui::SetTooltip("%s", row_desc.c_str());
    }

    if (!row_desc.empty() &&
        row_desc != absl::StrFormat("Row %d", choice.row + 1)) {
      const float max_desc_w = 130.0f;
      if (ImGui::GetItemRectMax().x + 4.0f + 72.0f <= row_right) {
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::AlignTextToFramePadding();
        const float text_w =
            std::min(max_desc_w, ImGui::CalcTextSize(row_desc.c_str()).x);
        ImGui::TextDisabled("%.*s", static_cast<int>(row_desc.size()),
                            row_desc.c_str());
        (void)text_w;
      }
    }
  }

  const auto layout_or =
      InspectGraphicsPreviewPaletteLayout(*state_->game_data, choice);
  if (layout_or.ok() && layout_or->supports_half_offset) {
    const float half_w =
        ImGui::CalcTextSize("HIGH").x + ImGui::GetFrameHeight() * 1.6f;
    same_line_if_fits(half_w);
    ImGui::SetNextItemWidth(half_w);
    int half = choice.half_offset == 8 ? 1 : 0;
    const char* halves[] = {"LOW", "HIGH"};
    if (ImGui::Combo("##PreviewHalf", &half, halves, IM_ARRAYSIZE(halves))) {
      choice.half_offset = half == 1 ? 8 : 0;
      apply_choice(choice);
    }
    gui::AutoRegisterLastItem("combo", is_browser_override
                                           ? "Preview palette half"
                                           : "Browser palette half");
    HOVER_HINT(
        "3bpp sheets use eight colors from LOW (0-7) or HIGH (8-15) of "
        "this 16-color CGRAM row");
  }

  // Compact 7-color preview swatch strip for the active subpalette row/half.
  if (resolved->colors.size() >= 8) {
    const float swatch_sz = 11.0f;
    const float strip_w = 7.0f * (swatch_sz + 2.0f);
    same_line_if_fits(strip_w);
    gui::IdScope swatch_scope("BrowserSwatchStrip");
    const ImVec2 base_pos = ImGui::GetCursorScreenPos();
    const float y_off =
        std::max(0.0f, (ImGui::GetFrameHeight() - swatch_sz) * 0.5f);
    for (int i = 1; i < 8; ++i) {
      if (i > 1) {
        ImGui::SameLine(0.0f, 2.0f);
      }
      const ImVec2 cell_pos(
          base_pos.x + static_cast<float>(i - 1) * (swatch_sz + 2.0f),
          base_pos.y + y_off);
      ImGui::SetCursorScreenPos(cell_pos);
      gui::IdScope idx_scope(i);
      ImGui::ColorButton(
          "##Sw", gui::ConvertSnesColorToImVec4(resolved->colors[i]),
          ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop |
              ImGuiColorEditFlags_NoPicker,
          ImVec2(swatch_sz, swatch_sz));
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Index %d: $%04X", i, resolved->colors[i].snes());
      }
    }
  }
}

std::vector<int> SheetBrowserPanel::VisibleSheets() const {
  const auto& sheets = gfx::Arena::Get().gfx_sheets();
  std::vector<int> visible_sheets;
  visible_sheets.reserve(zelda3::kNumGfxSheets);
  for (int i = filter_min_; i <= filter_max_ && i < zelda3::kNumGfxSheets;
       ++i) {
    if (!sheets[i].is_active()) {
      continue;
    }
    if (!PassesBrowserFilter(i)) {
      continue;
    }
    if (range_filter_ == SheetRangeFilter::kSourceBacked &&
        !IsSourceBackedSheet(i)) {
      continue;
    }
    if (range_filter_ == SheetRangeFilter::kExpandedSource &&
        (i < 0xDF || i > 0xFE)) {
      continue;
    }
    visible_sheets.push_back(i);
  }

  return visible_sheets;
}

void SheetBrowserPanel::DrawCollections(bool changed) {
  visible_sheets_ = VisibleSheets();
  const auto query = ToLowerCopy(search_buffer_);
  custom_matches_.clear();
  sprite_matches_.clear();
  form_matches_.clear();
  outfit_matches_.clear();
  if (custom_manifest_) {
    for (size_t i = 0; i < custom_manifest_->assets.size(); ++i) {
      const auto& a = custom_manifest_->assets[i];
      const bool form = LinkSpritePanel::IsFormAsset(a);
      const bool sprite = form || a.category == "sprites" ||
                          a.category == "enemies" || a.category == "npcs" ||
                          a.category == "bosses" || a.category == "mounts" ||
                          a.category == "packs" || a.category == "items";
      if (!query.empty() &&
          ToLowerCopy(a.id + " " + a.label + " " + a.category + " " +
                      a.palette_label + (form ? " link forms" : "") +
                      (sprite ? " custom sprites" : ""))
                  .find(query) == std::string::npos)
        continue;
      custom_matches_.push_back(i);
      if (sprite)
        sprite_matches_.push_back(i);
      if (form)
        form_matches_.push_back(i);
    }
  }
  if (outfits_) {
    for (size_t i = 0; i < outfits_->rows.size(); ++i) {
      const auto& r = outfits_->rows[i];
      if (query.empty() ||
          ToLowerCopy(r.name + " " + r.stem + " link outfits wardrobe" +
                      (r.slot == 0 ? " rom link" : ""))
                  .find(query) != std::string::npos)
        outfit_matches_.push_back(i);
    }
  }
  if (changed) {
    selected_custom_asset_id_.clear();
    selected_custom_category_.clear();
    if (!query.empty() && !TryParsePureHexSheetId(query)) {
      if (query == "sprites" || query == "custom sprites")
        collection_ = Collection::Sprites;
      else if (!outfit_matches_.empty() &&
               (query == "outfits" || query == "wardrobe" ||
                (custom_matches_.empty() && visible_sheets_.empty())))
        collection_ = Collection::Outfits;
      else if (query == "link" ||
               (!form_matches_.empty() &&
                form_matches_.size() == custom_matches_.size()))
        collection_ = Collection::Forms;
      else if (!custom_matches_.empty() &&
               (visible_sheets_.empty() ||
                (collection_ == Collection::Forms && form_matches_.empty()) ||
                (collection_ == Collection::Outfits &&
                 outfit_matches_.empty()) ||
                (collection_ == Collection::Sprites &&
                 sprite_matches_.empty())))
        collection_ = Collection::Custom;
      else if (!visible_sheets_.empty() && custom_matches_.empty() &&
               outfit_matches_.empty())
        collection_ = Collection::Sheets;
    }
  }
  gui::StyleVarGuard compact(ImGuiStyleVar_FramePadding, ImVec2(3.f, 2.f));
  gui::StyleVarGuard gaps(ImGuiStyleVar_ItemSpacing, ImVec2(3.f, 3.f));
  const float right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  bool first = true;
  const auto choice = [&](Collection col, const char* label,
                          const char* automation, size_t count) {
    const std::string title(label);
    const auto& style = ImGui::GetStyle();
    if (!first && ImGui::GetItemRectMax().x + style.ItemSpacing.x +
                          ImGui::CalcTextSize(title.c_str()).x +
                          2 * style.FramePadding.x <=
                      right)
      ImGui::SameLine();
    first = false;
    std::optional<gui::StyleColorGuard> active;
    if (col == collection_)
      active.emplace(ImGuiCol_Button, gui::GetSelectedColor());
    if (ImGui::SmallButton((title + "###" + automation).c_str())) {
      collection_ = col;
      selected_custom_asset_id_.clear();
      selected_custom_category_.clear();
    }
    gui::AutoRegisterLastItem("button", automation);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s (%zu)", label, count);
  };
  choice(Collection::Sheets, "Sheets", "Sheets", visible_sheets_.size());
  choice(Collection::Sprites, "Sprites", "Custom sprites",
         sprite_matches_.size());
  const bool narrow = ImGui::GetWindowWidth() < ImGui::GetFontSize() * 25;
  choice(Collection::Forms, narrow ? "Link" : "Link forms", "Link forms",
         form_matches_.size());
  choice(Collection::Outfits, "Outfits", "Outfits", outfit_matches_.size());
  choice(Collection::Custom, "Custom", "Custom Sheets", custom_matches_.size());
}

void SheetBrowserPanel::DrawSearchBar() {
  const std::string previous_query = search_buffer_;
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const bool compact = avail_w < 25 * ImGui::GetFontSize();
  const float row_right = ImGui::GetCursorScreenPos().x + avail_w;
  const float sp_x = 4.0f;
  const float frame_h = ImGui::GetFrameHeight();
  const auto same_line_if_fits = [row_right, sp_x](float needed_w) {
    if (ImGui::GetItemRectMax().x + sp_x + needed_w <= row_right + 0.5f) {
      ImGui::SameLine(0.0f, sp_x);
    }
  };

  const bool has_query = search_buffer_[0] != '\0';
  const bool filtered =
      browser_mode_ != BrowserMode::kAll || role_filter_ ||
      range_filter_ != SheetRangeFilter::kAll || filter_min_ != 0 ||
      filter_max_ != gfx::kGraphicsSheetCapacity - 1 || show_only_modified_;
  const float gear_w = std::max(ImGui::CalcTextSize("Filters *").x,
                                ImGui::CalcTextSize("Refresh").x) +
                       ImGui::GetStyle().FramePadding.x * 2.0f;
  const float search_w =
      std::max(52.f, avail_w - frame_h - gear_w - sp_x * 2 - 2);
  ImGui::SetNextItemWidth(search_w);
  if (focus_search_) {
    ImGui::SetKeyboardFocusHere();
    focus_search_ = false;
  }
  if (ImGui::InputTextWithHint("##SheetSearch", tr("Search graphics"),
                               search_buffer_, sizeof(search_buffer_),
                               ImGuiInputTextFlags_EnterReturnsTrue)) {
    if (const auto parsed = TryParsePureHexSheetId(search_buffer_);
        parsed.has_value() && !state_->selection.is_floating) {
      collection_ = Collection::Sheets;
      const int value = *parsed;
      if (game_data_ && game_data_->sheet_store.HasSheet(value) &&
          game_data_->gfx_bitmaps[value].is_active()) {
        state_->SelectSheet(static_cast<uint16_t>(value));
        ApplyUsageDefaultPaletteIfNeeded(*state_, static_cast<uint16_t>(value),
                                         inventory_, sheet_associations(),
                                         palette_catalog())
            .IgnoreError();
      }
    }
  }
  if (has_query && ImGui::IsItemActive() &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
    search_buffer_[0] = '\0';
  }
  HOVER_HINT(
      "Press Enter on a hex ID to open a sheet. Search names, forms, outfits, "
      "role, or source path");

  if (has_query) {
    same_line_if_fits(frame_h);
    if (ImGui::SmallButton(ICON_MD_CLOSE "##ClearSheetSearch")) {
      search_buffer_[0] = '\0';
    }
    HOVER_HINT("Clear search");
  }

  same_line_if_fits(gear_w);
  if (collection_ != Collection::Sheets) {
    if (ImGui::Button("Refresh##RefreshCustomManifest", ImVec2(gear_w, 0)))
      RefreshCustomManifest();
    gui::AutoRegisterLastItem("button", "Refresh custom sheets");
    DrawCollections(previous_query != search_buffer_);
    if (collection_ != Collection::Sheets)
      return;
  } else {
    if (ImGui::Button(
            filtered ? "Filters *###SheetFilters" : "Filters###SheetFilters",
            ImVec2(gear_w, 0))) {
      ImGui::OpenPopup("Sheet filters");
    }
    gui::AutoRegisterLastItem("button", "Sheet filters");
    HOVER_HINT("Sheet filters, palette preview, world and drag mode");
    if (ImGui::BeginPopup("Sheet filters")) {
      if (compact) {
        DrawSheetPreviewControls();
        ImGui::Separator();
      }
      if (ImGui::SmallButton("Reset filters")) {
        browser_mode_ = BrowserMode::kAll;
        role_filter_.reset();
        range_filter_ = SheetRangeFilter::kAll;
        show_only_modified_ = false;
        filter_min_ = 0;
        filter_max_ = gfx::kGraphicsSheetCapacity - 1;
      }
      ImGui::Separator();
      const float mode_w = 12 * ImGui::GetFontSize();
      const float role_w = mode_w;
      const char* mode_labels[] = {"All", "Used", "Unused", "Modified",
                                   "Source"};
      int mode = static_cast<int>(browser_mode_);
      ImGui::SetNextItemWidth(mode_w);
      if (ImGui::Combo("Mode###BrowserMode", &mode, mode_labels,
                       IM_ARRAYSIZE(mode_labels))) {
        browser_mode_ = static_cast<BrowserMode>(mode);
        show_only_modified_ = browser_mode_ == BrowserMode::kModified;
      }
      gui::AutoRegisterLastItem("combo", "Sheet browser mode");
      HOVER_HINT(
          "All sheets, table-used, unreferenced, dirty, or source-context "
          "targets");

      const char* role_preview = role_filter_
                                     ? SheetSemanticCategoryLabel(*role_filter_)
                                     : tr("All Roles");
      ImGui::SetNextItemWidth(role_w);
      const bool role_open =
          ImGui::BeginCombo("Role###RoleFilter", role_preview);
      gui::AutoRegisterLastItem("combo", "Sheet role filter");
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", role_filter_.has_value()
                                    ? SheetSemanticCategoryLabel(*role_filter_)
                                    : tr("Filter grid by semantic role "
                                         "(Dungeon, Overworld, Sprite, "
                                         "HUD, Animated, Custom)"));
      }
      if (role_open) {
        if (ImGui::Selectable(tr("All Roles"), !role_filter_.has_value())) {
          role_filter_.reset();
        }
        constexpr SheetSemanticCategory kCategories[] = {
            SheetSemanticCategory::kDungeonWallFloor,
            SheetSemanticCategory::kOverworldTerrain,
            SheetSemanticCategory::kSprite,
            SheetSemanticCategory::kHudFontMenu,
            SheetSemanticCategory::kAnimated,
            SheetSemanticCategory::kCustomOracle,
        };
        for (SheetSemanticCategory cat : kCategories) {
          const bool selected = role_filter_ == cat;
          if (ImGui::Selectable(
                  absl::StrFormat("[%s] %s", SheetSemanticCategoryBadge(cat),
                                  SheetSemanticCategoryLabel(cat))
                      .c_str(),
                  selected)) {
            role_filter_ = cat;
          }
        }
        ImGui::EndCombo();
      }

      // Quick scope toggles for source-backed sheets and expanded slots
      // ($DF-$FE).
      size_t source_count = 0;
      if (game_data_ != nullptr && game_data_->gfx_sheet_source.has_value()) {
        for (int i = 0; i < zelda3::kNumGfxSheets; ++i) {
          if (IsSourceBackedSheet(i)) {
            ++source_count;
          }
        }
      }
      auto& arena_sheets = gfx::Arena::Get().gfx_sheets();
      int expanded_active_count = 0;
      for (int i = 0xDF; i <= 0xFE && i < zelda3::kNumGfxSheets; ++i) {
        if (arena_sheets[i].is_active()) {
          ++expanded_active_count;
        }
      }
      auto draw_filter_pill = [&](const std::string& label,
                                  SheetRangeFilter target) {
        const bool active = (range_filter_ == target);
        std::optional<gui::StyleColorGuard> guard;
        if (active) {
          guard.emplace(ImGuiCol_Button, gui::GetSelectedColor());
        }
        if (ImGui::SmallButton(label.c_str())) {
          range_filter_ = target;
        }
      };
      draw_filter_pill("All", SheetRangeFilter::kAll);
      if (source_count > 0) {
        ImGui::SameLine();
        draw_filter_pill(absl::StrFormat("Source (%zu)", source_count),
                         SheetRangeFilter::kSourceBacked);
        HOVER_HINT("Source-backed PNG / text-grid sheets");
      }
      if (expanded_active_count > 0) {
        ImGui::SameLine();
        draw_filter_pill(
            absl::StrFormat("Expanded (%d)", expanded_active_count),
            SheetRangeFilter::kExpandedSource);
        HOVER_HINT("Expanded global sheets ($DF-$FE)");
      }

      ImGui::SetNextItemWidth(gui::ScaledPx(70));
      ImGui::DragInt("First", &filter_min_, 1.0f, 0,
                     gfx::kGraphicsSheetCapacity - 1, "%02X");
      ImGui::SetNextItemWidth(gui::ScaledPx(70));
      ImGui::DragInt("Last", &filter_max_, 1.0f, 0,
                     gfx::kGraphicsSheetCapacity - 1, "%02X");
      filter_min_ = std::clamp(
          filter_min_, 0, static_cast<int>(gfx::kGraphicsSheetCapacity) - 1);
      filter_max_ =
          std::clamp(filter_max_, filter_min_,
                     static_cast<int>(gfx::kGraphicsSheetCapacity) - 1);
      ImGui::Separator();
      ImGui::Checkbox(tr("Show free 16x16 blocks"), &show_free_blocks_);
      ImGui::Checkbox(tr("Hover details (Alt peeks)"), &show_hover_details_);
      ImGui::Separator();
      ImGui::SetNextItemWidth(10 * ImGui::GetFontSize());
      ImGui::SliderFloat("Thumbnails", &thumbnail_scale_, 1.f, 5.f, "%.1fx");
      if (ImGui::CollapsingHeader("Batch operations"))
        DrawBatchOperations();
      ImGui::EndPopup();
    }

    DrawCollections(previous_query != search_buffer_);
    if (collection_ != Collection::Sheets)
      return;
  }
  if (!compact)
    DrawSheetPreviewControls();
}

void SheetBrowserPanel::DrawSheetPreviewControls() {
  const float avail_w = ImGui::GetContentRegionAvail().x;
  // Role-curated palette + subpalette switcher (display only).
  if (state_ != nullptr) {
    const SheetClassification active_cls = ClassifyGraphicsSheet(
        state_->current_sheet_id, game_data_, inventory_, sheet_associations());
    DrawCuratedPaletteSwitcher(active_cls);
  }

  // OOSG v2 world plane selector when expanded world-scoped sheets exist.
  const int oosg_worlds = OosgEditableWorldCount(*state_);
  if (oosg_worlds > 0) {
    const bool bound = state_->SourceTarget() &&
                       state_->source_context->bound_world.has_value();
    gui::DisabledScope locked_world(bound);
    gui::StyleVarGuard w_pad(ImGuiStyleVar_FramePadding, ImVec2(5.0f, 1.0f));
    gui::StyleVarGuard w_sp(ImGuiStyleVar_ItemSpacing, ImVec2(3.0f, 2.0f));
    ImGui::AlignTextToFramePadding();
    ImGui::SetNextItemWidth(
        std::max(1.f, std::min(avail_w, 14 * ImGui::GetFontSize())));
    if (ImGui::BeginCombo("##SheetWorld",
                          OosgWorldDisplayName(state_->oosg_edit_world))) {
      for (int wi = 0; wi < std::min(oosg_worlds, 5); ++wi) {
        const auto world = static_cast<zelda3::GfxSheetWindowWorld>(wi);
        const bool active = state_->oosg_edit_world == world;
        if (ImGui::Selectable(OosgWorldDisplayName(world), active) && !active) {
          if (CanEditOosgWorldSheet(*state_, state_->current_sheet_id) &&
              state_->modified_sheets.contains(state_->current_sheet_id)) {
            SyncEditorSheetToOosgWindow(*state_, state_->current_sheet_id,
                                        state_->oosg_edit_world);
          }
          state_->oosg_edit_world = world;
          for (uint16_t sid = 0xDF; sid <= 0xFE; ++sid) {
            if (CanEditOosgWorldSheet(*state_, sid)) {
              LoadOosgWorldIntoEditor(*state_, sid, world).IgnoreError();
            }
          }
          if (game_data_ != nullptr &&
              game_data_->gfx_sheet_window.has_value()) {
            RefreshInventory();
          }
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("Switch $DF-$FE thumbnails & editor plane to %s",
                            OosgWorldDisplayName(world));
        }
      }
      ImGui::EndCombo();
    }
    HOVER_HINT("World for expanded sheets ($DF-$FE)");
  }

  // Compact drag mode selector: keep inline with filter pills when space allows
  // so narrow docks keep maximum height for the sheet grid.
  {
    const float row_right =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    gui::StyleVarGuard pad_guard(ImGuiStyleVar_FramePadding,
                                 ImVec2(6.0f, 0.0f));
    gui::StyleVarGuard sp_guard(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 3.0f));
    const float sp_x = ImGui::GetStyle().ItemSpacing.x;
    const float pad_x2 = ImGui::GetStyle().FramePadding.x * 2.0f;
    const float drag_w = ImGui::CalcTextSize(tr("Drag:")).x;
    const float pills_min_w =
        drag_w + sp_x + ImGui::CalcTextSize("Sheet", nullptr, true).x + pad_x2 +
        sp_x + ImGui::CalcTextSize("8x8", nullptr, true).x + pad_x2 + sp_x +
        ImGui::CalcTextSize("16x16", nullptr, true).x + pad_x2;
    if (ImGui::GetItemRectMax().x + sp_x * 2.0f + pills_min_w <= row_right) {
      ImGui::SameLine();
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", tr("Drag:"));
    auto draw_drag_pill = [&](const char* label, ThumbnailDragMode target,
                              const char* hint) {
      const float pill_w = ImGui::CalcTextSize(label, nullptr, true).x + pad_x2;
      if (ImGui::GetItemRectMax().x + sp_x + pill_w <= row_right) {
        ImGui::SameLine();
      }
      const bool active = (thumbnail_drag_mode_ == target);
      std::optional<gui::StyleColorGuard> guard;
      if (active) {
        guard.emplace(ImGuiCol_Button, gui::GetSelectedColor());
      }
      if (ImGui::SmallButton(label)) {
        thumbnail_drag_mode_ = target;
      }
      if (ImGui::IsItemHovered() && hint != nullptr) {
        ImGui::SetTooltip("%s", hint);
      }
    };
    draw_drag_pill("Sheet##SheetDragMode", ThumbnailDragMode::kSheet,
                   "Drag whole sheet card (hold Shift for 8x8, Alt/Option for "
                   "16x16)");
    draw_drag_pill("8x8##SheetDragMode", ThumbnailDragMode::kTile8,
                   "Drag any hovered 8x8 Tile8 tile from sheet previews");
    draw_drag_pill("16x16##SheetDragMode", ThumbnailDragMode::kBlock16,
                   "Drag any hovered 16x16 block (2x2 Tile8) from sheet "
                   "previews");
  }
}

void SheetBrowserPanel::DrawBatchOperations() {
  if (ImGui::Button(ICON_MD_SELECT_ALL " Select All")) {
    for (int i = filter_min_; i <= filter_max_; i++) {
      state_->selected_sheets.insert(static_cast<uint16_t>(i));
    }
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_DESELECT " Clear")) {
    state_->selected_sheets.clear();
  }

  if (!state_->selected_sheets.empty()) {
    ImGui::SameLine();
    ImGui::Text(tr("(%zu selected)"), state_->selected_sheets.size());
  }
}

void SheetBrowserPanel::DrawSheetGrid() {
  ImGui::BeginChild("##SheetGridChild", ImVec2(0, 0), ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_AlwaysVerticalScrollbar);

  auto& sheets = gfx::Arena::Get().gfx_sheets();

  // Calculate thumbnail size and responsive columns accounting for card borders
  // and spacing so thumbnails never clip against the right edge.
  const float available_width = ImGui::GetContentRegionAvail().x;
  constexpr float kCardChromeW = 8.0f;
  const float spacing_x = ImGui::GetStyle().ItemSpacing.x;
  const float fit_scale = std::min(
      thumbnail_scale_,
      std::max(0.25f, (available_width - kCardChromeW - 4.0f) / 128.0f));
  const float thumb_width = 128.0f * fit_scale;
  const float thumb_height = 32.0f * fit_scale;
  const SheetCardMetrics card_metrics = ComputeSheetCardMetrics(thumb_width);
  const float card_width = thumb_width + kCardChromeW;
  const float stride = card_width + spacing_x;
  columns_ =
      std::max(1, static_cast<int>((available_width + spacing_x) / stride));

  const auto& visible_sheets = visible_sheets_;
  if (visible_sheets.empty()) {
    const char* empty_detail =
        range_filter_ == SheetRangeFilter::kExpandedSource
            ? tr("No expanded source sheets ($DF-$FE) match the current "
                 "filter.")
        : range_filter_ == SheetRangeFilter::kSourceBacked
            ? tr("No source-backed sheets match the current filter.")
            : tr("No loaded graphics sheets match the current filters.");
    const bool can_reset =
        role_filter_.has_value() || browser_mode_ != BrowserMode::kAll ||
        range_filter_ != SheetRangeFilter::kAll || search_buffer_[0] != '\0' ||
        filter_min_ != 0 || filter_max_ != gfx::kGraphicsSheetCapacity - 1;
    gui::EmptyStateOptions opts;
    opts.icon = ICON_MD_IMAGE_NOT_SUPPORTED;
    opts.title = tr("No matching sheets");
    opts.detail = empty_detail;
    opts.compact = true;
    if (can_reset) {
      opts.action_label = tr("Reset Filters");
      opts.on_action = [this]() {
        role_filter_.reset();
        browser_mode_ = BrowserMode::kAll;
        show_only_modified_ = false;
        range_filter_ = SheetRangeFilter::kAll;
        search_buffer_[0] = '\0';
        filter_min_ = 0;
        filter_max_ = gfx::kGraphicsSheetCapacity - 1;
      };
    }
    gui::DrawEmptyState(opts);
  } else {
    if (state_ != nullptr && !ImGui::GetIO().WantTextInput &&
        ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) {
      int step = 0;
      if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
        step = -1;
      } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
        step = 1;
      }
      if (step != 0) {
        auto it = std::find(visible_sheets.begin(), visible_sheets.end(),
                            static_cast<int>(state_->current_sheet_id));
        int next_idx = 0;
        if (it != visible_sheets.end()) {
          const int cur_idx = static_cast<int>(it - visible_sheets.begin());
          next_idx = std::clamp(cur_idx + step, 0,
                                static_cast<int>(visible_sheets.size()) - 1);
        }
        const uint16_t next_sheet =
            static_cast<uint16_t>(visible_sheets[next_idx]);
        if (next_sheet != state_->current_sheet_id) {
          state_->SelectSheet(next_sheet);
          ApplyUsageDefaultPaletteIfNeeded(*state_, next_sheet, inventory_,
                                           sheet_associations(),
                                           palette_catalog())
              .IgnoreError();
        }
      }
    }

    const int total_rows =
        (static_cast<int>(visible_sheets.size()) + columns_ - 1) / columns_;
    const float row_height = thumb_height + card_metrics.total_chrome_h() +
                             ImGui::GetStyle().ItemSpacing.y;
    ImGuiListClipper clipper;
    clipper.Begin(total_rows, row_height);
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        for (int col = 0; col < columns_; ++col) {
          const size_t idx = static_cast<size_t>(row) * columns_ + col;
          if (idx >= visible_sheets.size()) {
            break;
          }
          if (col > 0) {
            ImGui::SameLine();
          }
          const int sheet_id = visible_sheets[idx];
          gui::IdScope id_scope(sheet_id);
          DrawSheetThumbnail(sheet_id, sheets[sheet_id], fit_scale);
        }
      }
    }
  }

  ImGui::EndChild();
}

void SheetBrowserPanel::ExportSheetPngWithDialog(uint16_t sheet_id) {
  const auto& sheets = gfx::Arena::Get().gfx_sheets();
  const std::vector<uint8_t> pixels = sheet_id < sheets.size()
                                          ? sheets[sheet_id].vector()
                                          : std::vector<uint8_t>{};
  auto palette = PngPalette(sheet_id);
  auto png = palette.ok()
                 ? ExportSheetPixelsPng(sheet_id, pixels, *palette)
                 : absl::StatusOr<std::vector<uint8_t>>(palette.status());
  if (!png.ok()) {
    SetPngStatus(std::string(png.status().message()), true);
    return;
  }
  const std::string path =
      png_path_.empty() ? util::FileDialogWrapper::ShowSaveFileDialog(
                              absl::StrFormat("sheet_%02X", sheet_id), "png")
                        : png_path_;
  if (!path.empty()) {
    const absl::Status status = util::WriteBinaryFile(path, *png);
    SetPngStatus(
        status.ok() ? "Exported " + path : std::string(status.message()),
        !status.ok());
  }
}

bool SheetBrowserPanel::BuildSheetSubsetPayload(
    int sheet_id, const gfx::Bitmap& bitmap, int subset_size, int origin_x,
    int origin_y, gui::GfxSubsetDragPayload* out) const {
  if (out == nullptr || sheet_id < 0 ||
      sheet_id >= static_cast<int>(gfx::kGraphicsSheetCapacity) ||
      (subset_size != 8 && subset_size != 16)) {
    return false;
  }
  if (origin_x < 0 || origin_y < 0 || origin_x + subset_size > 128 ||
      origin_y + subset_size > 32) {
    return false;
  }

  absl::Span<const uint8_t> pixels;
  if (game_data_ != nullptr &&
      game_data_->sheet_store.HasSheet(static_cast<uint16_t>(sheet_id))) {
    pixels = game_data_->sheet_store.Sheet(static_cast<uint16_t>(sheet_id));
  } else if (bitmap.is_active() && bitmap.vector().size() >= 128 * 32) {
    pixels = bitmap.vector();
  } else {
    const auto& arena_sheets = gfx::Arena::Get().gfx_sheets();
    if (sheet_id < static_cast<int>(arena_sheets.size()) &&
        arena_sheets[sheet_id].is_active() &&
        arena_sheets[sheet_id].vector().size() >= 128 * 32) {
      pixels = arena_sheets[sheet_id].vector();
    }
  }
  if (pixels.size() < 128 * 32) {
    return false;
  }

  gui::GfxSubsetDragPayload payload;
  payload.source_sheet_id = sheet_id;
  payload.x = origin_x;
  payload.y = origin_y;
  payload.width = subset_size;
  payload.height = subset_size;
  int bpp = 3;
  if (const auto* src = state_ != nullptr ? state_->SourceTarget() : nullptr;
      src != nullptr && src->sheet_id == sheet_id && src->is_4bpp_preview) {
    bpp = 4;
  }
  for (int dy = 0; dy < subset_size; ++dy) {
    for (int dx = 0; dx < subset_size; ++dx) {
      const uint8_t px = pixels[static_cast<size_t>(origin_y + dy) * 128 +
                                static_cast<size_t>(origin_x + dx)];
      payload.pixels[static_cast<size_t>(dy) * subset_size + dx] = px;
      if (px > 7) {
        bpp = 4;
      }
    }
  }
  payload.bpp = bpp;
  *out = payload;
  return true;
}

void SheetBrowserPanel::DrawSubsetDragTooltip(
    const gui::GfxSubsetDragPayload& subset, const gfx::Bitmap& bitmap) const {
  const int tile_x = subset.x / 8;
  const int tile_y = subset.y / 8;
  const int tile_idx = tile_y * 16 + tile_x;
  ImGui::TextDisabled("Sheet $%02X · Tile $%02X (%d,%d)",
                      subset.source_sheet_id, tile_idx, tile_x, tile_y);
  if (subset.width <= 0 || subset.height <= 0 ||
      subset.width > gui::GfxSubsetDragPayload::kMaxWidth ||
      subset.height > gui::GfxSubsetDragPayload::kMaxHeight) {
    return;
  }

  const float zoom = subset.width <= 8 ? 3.0f : 2.0f;
  const ImVec2 preview_sz(subset.width * zoom, subset.height * zoom);
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImGui::Dummy(preview_sz);
  auto* draw = ImGui::GetWindowDrawList();
  if (draw == nullptr) {
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 bg_col =
      ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.surface));
  const ImU32 border_col =
      ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.border));
  const ImU32 fallback_fg = ImGui::GetColorU32(ImGuiCol_Text);
  draw->AddRectFilled(
      origin, ImVec2(origin.x + preview_sz.x, origin.y + preview_sz.y), bg_col);
  const auto& palette = bitmap.palette();
  for (int py = 0; py < subset.height; ++py) {
    for (int px = 0; px < subset.width; ++px) {
      const uint8_t idx =
          subset.pixels[static_cast<size_t>(py) * subset.width + px];
      if (idx == 0) {
        continue;
      }
      ImU32 col = fallback_fg;
      if (idx < palette.size()) {
        col = ImGui::GetColorU32(gui::ConvertSnesColorToImVec4(palette[idx]));
      }
      draw->AddRectFilled(
          ImVec2(origin.x + px * zoom, origin.y + py * zoom),
          ImVec2(origin.x + (px + 1) * zoom, origin.y + (py + 1) * zoom), col);
    }
  }
  draw->AddRect(origin,
                ImVec2(origin.x + preview_sz.x, origin.y + preview_sz.y),
                border_col);
}

void SheetBrowserPanel::DrawSheetThumbnail(int sheet_id, gfx::Bitmap& bitmap,
                                           float fit_scale) {
  const float thumb_width = 128.0f * fit_scale;
  const float thumb_height = 32.0f * fit_scale;
  const ImGuiIO& io = ImGui::GetIO();
  const ImGuiPayload* current_drag_payload = ImGui::GetDragDropPayload();
  if (current_drag_payload == nullptr) {
    active_drag_sheet_id_ = -1;
  }
  const int effective_subset_size =
      ResolveSheetSubsetSize(thumbnail_drag_mode_, io.KeyShift, io.KeyAlt);

  bool is_selected =
      state_->current_sheet_id == static_cast<uint16_t>(sheet_id);
  bool is_multi_selected =
      state_->selected_sheets.count(static_cast<uint16_t>(sheet_id)) > 0;
  bool is_modified =
      state_->modified_sheets.count(static_cast<uint16_t>(sheet_id)) > 0;

  // Selection highlight
  std::optional<gui::StyleColorGuard> sel_bg_guard;
  if (is_selected) {
    ImVec4 sel_bg = gui::GetSelectedColor();
    sel_bg.w = 0.3f;
    sel_bg_guard.emplace(ImGuiCol_ChildBg, sel_bg);
  } else if (is_multi_selected) {
    ImVec4 multi_bg = gui::GetModifiedColor();
    multi_bg.w = 0.3f;
    sel_bg_guard.emplace(ImGuiCol_ChildBg, multi_bg);
  }

  const uint16_t sid = static_cast<uint16_t>(sheet_id);
  const SheetClassification info =
      ClassifyGraphicsSheet(sid, game_data_, inventory_, sheet_associations());
  const SheetCardPresentation card = BuildCardPresentation(sid, info, &bitmap);
  const SheetCardMetrics card_metrics = ComputeSheetCardMetrics(thumb_width);

  gui::StyleVarGuard card_pad(ImGuiStyleVar_WindowPadding, ImVec2(3.0f, 3.0f));
  gui::StyleVarGuard card_sp(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 2.0f));
  ImGui::BeginChild(
      absl::StrFormat("##Sheet%02X", sheet_id).c_str(),
      ImVec2(thumb_width + 8.0f, thumb_height + card_metrics.total_chrome_h()),
      ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);

  // Header strip ABOVE the thumbnail art: ID + BPP on the left,
  // sync/status + source origin pills on the right. Never overlaps art pixels.
  {
    const ImVec2 hdr_pos = ImGui::GetCursorScreenPos();
    const float hdr_w = thumb_width + 1.0f;
    ImGui::Dummy(ImVec2(hdr_w, card_metrics.header_h));
    if (ImDrawList* draw_list = ImGui::GetWindowDrawList()) {
      const float text_y =
          hdr_pos.y +
          std::max(0.0f,
                   (card_metrics.header_h - ImGui::GetTextLineHeight()) * 0.5f);
      const float pill_y = hdr_pos.y + 1.0f;
      const ImU32 id_col = ImGui::GetColorU32(
          is_modified
              ? gui::GetModifiedColor()
              : (is_selected ? gui::GetPrimaryVec4()
                             : ImGui::GetStyleColorVec4(ImGuiCol_Text)));
      draw_list->AddText(ImVec2(hdr_pos.x + 1.0f, text_y), id_col,
                         card.id_text.c_str());
      const float id_right =
          hdr_pos.x + 1.0f + ImGui::CalcTextSize(card.id_text.c_str()).x;

      float right_x = hdr_pos.x + hdr_w;
      if (!card.world_tag.empty()) {
        const float tag_width = ImGui::CalcTextSize(card.world_tag.c_str()).x;
        const float keep = card.state_badge.empty()
                               ? 0.0f
                               : CalcPillBadgeWidth(card.state_badge) + 4.0f;
        if (right_x - tag_width - keep > id_right + 8.0f) {
          right_x -= tag_width;
          draw_list->AddText(ImVec2(right_x, text_y),
                             ImGui::GetColorU32(ImGuiCol_Text),
                             card.world_tag.c_str());
          right_x -= 4.0f;
        }
      }
      if (!card.source_badge.empty()) {
        const float src_w = CalcPillBadgeWidth(card.source_badge);
        // Preserve a status such as RES or ASK when only one pill fits.
        const float reserved =
            card.state_badge.empty()
                ? 0.0f
                : CalcPillBadgeWidth(card.state_badge) + 3.0f;
        if (right_x - src_w - reserved > id_right + 4.0f) {
          right_x -= src_w;
          const ImVec4 src_fill = BadgeToneFill(card.source_tone);
          DrawPillBadge(draw_list, ImVec2(right_x, pill_y), card.source_badge,
                        ImGui::ColorConvertFloat4ToU32(src_fill),
                        BadgeToneTextU32(card.source_tone, src_fill));
        }
      }
      if (!card.state_badge.empty()) {
        const float state_w = CalcPillBadgeWidth(card.state_badge);
        if (right_x - state_w - 3.0f > id_right + 4.0f) {
          right_x -= (state_w + 3.0f);
          const ImVec4 state_fill = BadgeToneFill(card.state_tone);
          DrawPillBadge(draw_list, ImVec2(right_x, pill_y), card.state_badge,
                        ImGui::ColorConvertFloat4ToU32(state_fill),
                        BadgeToneTextU32(card.state_tone, state_fill));
        }
      }
      if (!card.bpp_text.empty()) {
        const float bpp_x = id_right + 5.0f;
        const float bpp_w = ImGui::CalcTextSize(card.bpp_text.c_str()).x;
        if (bpp_x + bpp_w + 4.0f <= right_x) {
          draw_list->AddText(ImVec2(bpp_x, text_y),
                             ImGui::GetColorU32(ImGuiCol_TextDisabled),
                             card.bpp_text.c_str());
        }
      }
    }
  }

  gui::BitmapPreviewOptions preview_opts;
  preview_opts.canvas_size = ImVec2(thumb_width + 1, thumb_height + 1);
  preview_opts.dest_pos = ImVec2(2, 2);
  preview_opts.dest_size = ImVec2(thumb_width - 2, thumb_height - 2);
  preview_opts.grid_step = 8.0f * fit_scale;
  preview_opts.draw_context_menu = false;
  preview_opts.ensure_texture = true;

  gui::CanvasFrameOptions frame_opts;
  frame_opts.canvas_size = preview_opts.canvas_size;
  frame_opts.draw_context_menu = preview_opts.draw_context_menu;
  frame_opts.draw_grid = preview_opts.draw_grid;
  frame_opts.grid_step = preview_opts.grid_step;
  frame_opts.draw_overlay = preview_opts.draw_overlay;
  frame_opts.render_popups = preview_opts.render_popups;

  {
    thumbnail_canvas_.SetWheelZoomEnabled(false);
    thumbnail_canvas_.GetConfig().role = gui::CanvasRole::kPreviewOnly;
    auto rt = gui::BeginCanvas(thumbnail_canvas_, frame_opts);
    gui::DrawBitmapPreview(rt, bitmap, preview_opts);

    if (show_free_blocks_ && inventory_.has_value() &&
        sheet_id < static_cast<int>(inventory_->sheets.size())) {
      const auto& entry = inventory_->sheets[sheet_id];
      const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
      const float block_w = preview_opts.dest_size.x / 8.0f;
      const float block_h = preview_opts.dest_size.y / 2.0f;
      const ImU32 free_block_color =
          ImGui::GetColorU32(gui::ConvertColorToImVec4(
              (entry.flagged ? theme.warning : theme.success)
                  .WithAlpha(0.27f)));
      for (int block : entry.FreeBlocks()) {
        thumbnail_canvas_.AddRectFilledAt(
            ImVec2(preview_opts.dest_pos.x + (block % 8) * block_w,
                   preview_opts.dest_pos.y + (block / 8) * block_h),
            ImVec2(block_w, block_h), free_block_color);
      }
    }
    if (effective_subset_size > 0 && thumbnail_canvas_.IsMouseHovering() &&
        (current_drag_payload == nullptr ||
         active_drag_sheet_id_ == sheet_id) &&
        rt.draw_list != nullptr) {
      const ImVec2 bmp_min(rt.canvas_p0.x + preview_opts.dest_pos.x,
                           rt.canvas_p0.y + preview_opts.dest_pos.y);
      const auto [hover_x, hover_y] = SnapSheetSubsetOrigin(
          io.MousePos, bmp_min, preview_opts.dest_size, effective_subset_size);
      const float cell_w = preview_opts.dest_size.x *
                           (static_cast<float>(effective_subset_size) / 128.0f);
      const float cell_h = preview_opts.dest_size.y *
                           (static_cast<float>(effective_subset_size) / 32.0f);
      const ImVec2 rect_min(
          bmp_min.x +
              preview_opts.dest_size.x * (static_cast<float>(hover_x) / 128.0f),
          bmp_min.y +
              preview_opts.dest_size.y * (static_cast<float>(hover_y) / 32.0f));
      rt.draw_list->AddRect(rect_min,
                            ImVec2(rect_min.x + cell_w, rect_min.y + cell_h),
                            ImGui::GetColorU32(gui::GetAccentColor()), 0.0f,
                            2.0f, ImDrawFlags_None);
    }
    gui::EndCanvas(thumbnail_canvas_, rt, frame_opts);
  }

  // Defer navigation until release. A drag needs its original destination sheet.
  const ImRect thumbnail(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
  if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
      thumbnail.Contains(io.MouseClickedPos[0]) &&
      io.MouseDragMaxDistanceSqr[0] <
          io.MouseDragThreshold * io.MouseDragThreshold) {
    if (ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeySuper) {
      // Cmd/Ctrl+click for multi-select
      if (is_multi_selected) {
        state_->selected_sheets.erase(static_cast<uint16_t>(sheet_id));
      } else {
        state_->selected_sheets.insert(static_cast<uint16_t>(sheet_id));
      }
    } else {
      // Normal click to select
      state_->SelectSheet(static_cast<uint16_t>(sheet_id));
      ApplyUsageDefaultPaletteIfNeeded(*state_, static_cast<uint16_t>(sheet_id),
                                       inventory_, sheet_associations(),
                                       palette_catalog())
          .IgnoreError();
    }
  }

  // Double-click to open in new tab
  if (ImGui::IsItemHovered() &&
      ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    state_->open_sheets.insert(static_cast<uint16_t>(sheet_id));
  }

  const bool continuing_subset_drag =
      current_drag_payload != nullptr &&
      current_drag_payload->IsDataType(gui::kDragPayloadGfxSubset) &&
      active_drag_sheet_id_ == sheet_id;
  const bool continuing_sheet_drag =
      current_drag_payload != nullptr &&
      current_drag_payload->IsDataType(gui::kDragPayloadGfxSheet);
  if (continuing_subset_drag) {
    if (gui::BeginGfxSubsetDragSource(active_drag_subset_,
                                      ImGuiDragDropFlags_SourceAllowNullID)) {
      DrawSubsetDragTooltip(active_drag_subset_, bitmap);
      ImGui::EndDragDropSource();
    }
  } else if (!continuing_sheet_drag && effective_subset_size > 0) {
    const ImVec2 bmp_min(
        thumbnail_canvas_.zero_point().x + preview_opts.dest_pos.x,
        thumbnail_canvas_.zero_point().y + preview_opts.dest_pos.y);
    const auto [snap_x, snap_y] =
        SnapSheetSubsetOrigin(io.MouseClickedPos[0], bmp_min,
                              preview_opts.dest_size, effective_subset_size);
    gui::GfxSubsetDragPayload subset_payload;
    if (BuildSheetSubsetPayload(sheet_id, bitmap, effective_subset_size, snap_x,
                                snap_y, &subset_payload)) {
      if (gui::BeginGfxSubsetDragSource(subset_payload,
                                        ImGuiDragDropFlags_SourceAllowNullID)) {
        active_drag_sheet_id_ = sheet_id;
        active_drag_subset_ = subset_payload;
        DrawSubsetDragTooltip(active_drag_subset_, bitmap);
        ImGui::EndDragDropSource();
      }
    } else {
      gui::BeginGfxSheetDragSource(static_cast<uint16_t>(sheet_id), game_data_);
    }
  } else {
    gui::BeginGfxSheetDragSource(static_cast<uint16_t>(sheet_id), game_data_);
  }

  if (ImGui::BeginPopupContextWindow("##SheetThumbCtx",
                                     ImGuiPopupFlags_MouseButtonRight)) {
    const uint16_t sid = static_cast<uint16_t>(sheet_id);
    if (ImGui::MenuItem(ICON_MD_EDIT " Edit in Pixel Editor")) {
      TriggerEditInPixelEditor(sid);
    }
    if (ImGui::MenuItem(ICON_MD_LAYERS " Send to Scratch")) {
      TriggerSendToScratch(sid);
    }
    if (ImGui::MenuItem(ICON_MD_INFO_OUTLINE " Inspect Metadata & Usage")) {
      state_->SelectSheet(sid);
      ApplyUsageDefaultPaletteIfNeeded(*state_, sid, inventory_,
                                       sheet_associations(), palette_catalog())
          .IgnoreError();
      pending_select_details_tab_ = true;
    }
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_MD_TAB " Open in New Tab")) {
      state_->SelectSheet(sid);
      ApplyUsageDefaultPaletteIfNeeded(*state_, sid, inventory_,
                                       sheet_associations(), palette_catalog())
          .IgnoreError();
    }
    if (ImGui::MenuItem(ICON_MD_OPEN_IN_NEW " Pop Out Canvas")) {
      state_->SelectSheet(sid);
      ApplyUsageDefaultPaletteIfNeeded(*state_, sid, inventory_,
                                       sheet_associations(), palette_catalog())
          .IgnoreError();
      state_->requested_popout_sheet = sid;
    }
    if (ImGui::MenuItem(ICON_MD_CONTENT_COPY " Copy Sheet ID")) {
      const std::string hex = absl::StrFormat("0x%02X", sid);
      ImGui::SetClipboardText(hex.c_str());
    }
    if (ImGui::MenuItem(ICON_MD_FILE_DOWNLOAD " Export PNG")) {
      ExportSheetPngWithDialog(sid);
    }
    ImGui::EndPopup();
  }

  // Reserve the full width for the name. The header retains the plane tag.
  {
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x - 4.0f);
    ImGui::Dummy(ImVec2(width, card_metrics.footer_h));
    auto* draw = ImGui::GetWindowDrawList();
    const auto color = ImGui::GetColorU32(ImGuiCol_Text);
    const auto& label = card.footer_label;
    const ImVec2 origin(pos.x + 2.0f, pos.y + 2.0f);
    draw->PushClipRect(
        origin, ImVec2(origin.x + width, pos.y + card_metrics.footer_h), true);
    draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), origin, color,
                  label.c_str(), label.c_str() + label.size(), width);
    draw->PopClipRect();
  }

  ImGui::EndChild();

  sel_bg_guard.reset();

  // Tooltip with sheet info
  if (ImGui::IsItemHovered() && current_drag_payload == nullptr &&
      ShouldShowHoverDetails()) {
    DrawHoverInspector(sheet_id, bitmap);
  }
}

bool SheetBrowserPanel::ShouldShowHoverDetails() const {
  return gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_details_,
                                                         ImGui::GetIO().KeyAlt);
}

}  // namespace editor
}  // namespace yaze
