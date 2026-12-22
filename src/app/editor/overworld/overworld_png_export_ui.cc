#include "app/editor/overworld/overworld_editor.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/minish_terrain.h"
#include "app/editor/overworld/overworld_png_export.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"
#include "util/image_clipboard.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::editor {

namespace {

constexpr const char* kExportPngPopupId = "ExportOverworldPng";

const char* PlacementLabel(zelda3::SubscreenLayerPlacement placement) {
  switch (placement) {
    case zelda3::SubscreenLayerPlacement::kBackground:
      return "BG override";
    case zelda3::SubscreenLayerPlacement::kForeground:
      return "FG override";
    case zelda3::SubscreenLayerPlacement::kAuto:
    default:
      return "Auto";
  }
}

struct CachedMinishLookAssets {
  MinishTerrain::Look look;
  std::vector<uint8_t> blockset;
  gfx::SnesPalette palette;
};

}  // namespace

OverworldSubscreenVisibility OverworldEditor::CaptureSubscreenVisibility()
    const {
  OverworldSubscreenVisibility visibility;
  visibility.show_background = show_bg_subscreen_layer_;
  visibility.show_foreground = show_fg_subscreen_layer_;
  visibility.per_screen = screen_subscreen_overrides_;
  return visibility;
}

void OverworldEditor::ApplySubscreenVisibility(
    const OverworldSubscreenVisibility& visibility) {
  show_bg_subscreen_layer_ = visibility.show_background;
  show_fg_subscreen_layer_ = visibility.show_foreground;
  screen_subscreen_overrides_ = visibility.per_screen;
}

bool OverworldEditor::bg_subscreen_layer_enabled_for(int map_id) const {
  if (auto it = screen_subscreen_overrides_.find(map_id);
      it != screen_subscreen_overrides_.end() &&
      it->second.show_background.has_value()) {
    return *it->second.show_background;
  }
  return show_bg_subscreen_layer_;
}

bool OverworldEditor::fg_subscreen_layer_enabled_for(int map_id) const {
  if (auto it = screen_subscreen_overrides_.find(map_id);
      it != screen_subscreen_overrides_.end() &&
      it->second.show_foreground.has_value()) {
    return *it->second.show_foreground;
  }
  return show_fg_subscreen_layer_;
}

bool OverworldEditor::has_screen_subscreen_override(int map_id) const {
  auto it = screen_subscreen_overrides_.find(map_id);
  return it != screen_subscreen_overrides_.end() && !it->second.empty();
}

void OverworldEditor::SetBgSubscreenLayerFor(int map_id, bool enabled) {
  auto visibility = CaptureSubscreenVisibility();
  visibility.SetBackgroundFor(map_id, enabled);
  screen_subscreen_overrides_ = std::move(visibility.per_screen);
}

void OverworldEditor::SetFgSubscreenLayerFor(int map_id, bool enabled) {
  auto visibility = CaptureSubscreenVisibility();
  visibility.SetForegroundFor(map_id, enabled);
  screen_subscreen_overrides_ = std::move(visibility.per_screen);
}

void OverworldEditor::ClearScreenSubscreenOverrides() {
  screen_subscreen_overrides_.clear();
}

void OverworldEditor::OpenPngExportDialog(OverworldPngExportTarget target) {
  png_export_dialog_.options.target = target;
  png_export_dialog_.options.subscreen = CaptureSubscreenVisibility();
  if (minish_) {
    png_export_dialog_.options.selected_minish_index = minish_->index();
  }
  png_export_dialog_.overlay_cache_valid = false;
  png_export_dialog_.status_message.clear();
  png_export_dialog_.status_is_error = false;
  png_export_dialog_.pending_open = true;
}

absl::StatusOr<OverworldPngImage> OverworldEditor::RenderPngExport(
    const OverworldPngExportOptions& options) {
  if (!overworld_.is_loaded()) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }
  if (options.target != OverworldPngExportTarget::kMinishWorld &&
      options.target != OverworldPngExportTarget::kCurrentMinishPage) {
    return RenderOverworldPngTarget(overworld_, options);
  }

  if (!MinishAvailable() || !rom_ || !game_data_) {
    return absl::FailedPreconditionError(
        "Minish World maps are unavailable for this ROM/project");
  }

  // Reuse the open draft when present so unsaved Minish edits are captured;
  // otherwise load a temporary read-only snapshot from project metadata.
  std::unique_ptr<MinishTerrain> temp_minish;
  const MinishTerrain* draft_doc = minish_.get();
  if (!draft_doc) {
    const auto* project = TerrainProject();
    if (project && !project->minish_terrain.empty()) {
      temp_minish = std::make_unique<MinishTerrain>();
      const auto loaded = temp_minish->Load(project->minish_terrain);
      if (!loaded.ok()) {
        return loaded;
      }
      draft_doc = temp_minish.get();
    }
  }

  const auto* window =
      game_data_->gfx_sheet_window ? &(*game_data_->gfx_sheet_window) : nullptr;
  std::optional<std::vector<gfx::Tile32>> cached_tiles32;
  auto get_tiles32 = [&]() -> const std::vector<gfx::Tile32>& {
    if (!cached_tiles32.has_value()) {
      cached_tiles32 = overworld_.tiles32_unique();
    }
    return *cached_tiles32;
  };

  std::map<int, MinishTerrain::Page> pages;
  std::vector<std::string> warnings;
  auto try_load_slot = [&](int slot) -> absl::Status {
    if (slot < 0 || slot >= MinishTerrain::kCount) {
      return absl::InvalidArgumentError("Invalid Minish slot");
    }
    if (draft_doc && draft_doc->has(slot)) {
      pages[slot] = *draft_doc->PageAt(slot);
      return absl::OkStatus();
    }
    if (options.include_native_minish_pages && window) {
      if (const auto* area =
              window->FindMinishArea(zelda3::kMinishFirstArea + slot)) {
        auto page = MinishTerrain::ReadNative(*rom_, *area, get_tiles32());
        if (page.ok()) {
          pages[slot] = std::move(*page);
        } else {
          warnings.push_back(absl::StrFormat("Minish $%02X skipped: %s",
                                             zelda3::kMinishFirstArea + slot,
                                             page.status().message()));
        }
      }
    }
    return absl::OkStatus();
  };

  if (options.target == OverworldPngExportTarget::kCurrentMinishPage) {
    RETURN_IF_ERROR(try_load_slot(options.selected_minish_index));
    if (pages.empty()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Minish page $%02X has no data to export",
          zelda3::kMinishFirstArea + options.selected_minish_index));
    }
  } else {
    for (int slot = 0; slot < MinishTerrain::kCount; ++slot) {
      RETURN_IF_ERROR(try_load_slot(slot));
    }
    if (pages.empty()) {
      return absl::FailedPreconditionError(
          "No populated Minish World pages available to export");
    }
  }

  std::vector<int> slots;
  slots.reserve(pages.size());
  for (const auto& [slot, _] : pages) {
    slots.push_back(slot);
  }
  const auto plan = BuildOverworldPngLayoutPlan(
      options.target, overworld_.materialized_map_count(), slots,
      options.selected_minish_index);
  if (plan.width <= 0 || plan.height <= 0) {
    return absl::FailedPreconditionError("No Minish pages available to export");
  }

  const size_t tile_count = overworld_.tiles16().size();
  if (tile_count == 0) {
    return absl::FailedPreconditionError(
        "Tile16 definitions must be loaded before exporting Minish maps");
  }

  OverworldPngImage image;
  image.width = plan.width;
  image.height = plan.height;
  image.rgba.assign(static_cast<size_t>(plan.width) * plan.height * 4, 0);
  image.warnings = std::move(warnings);

  std::vector<CachedMinishLookAssets> look_cache;
  auto resolve_assets = [&](const MinishTerrain::Look& look)
      -> absl::StatusOr<const CachedMinishLookAssets*> {
    for (const auto& entry : look_cache) {
      if (entry.look == look) {
        return &entry;
      }
    }
    ASSIGN_OR_RETURN(auto source, ResolveMinishLook(look));
    RETURN_IF_ERROR(
        source.BuildTiles16Gfx(*overworld_.mutable_tiles16(), tile_count));
    CachedMinishLookAssets assets;
    assets.look = look;
    assets.blockset = source.current_tile16_blockset();
    assets.palette = source.current_palette();
    look_cache.push_back(std::move(assets));
    return &look_cache.back();
  };

  for (const auto& placement : plan.placements) {
    const int slot = placement.map_id - zelda3::kMinishFirstArea;
    const auto it = pages.find(slot);
    if (it == pages.end()) {
      continue;
    }
    ASSIGN_OR_RETURN(const auto* assets, resolve_assets(it->second.look));
    RETURN_IF_ERROR(CompositeMinishPageRgba(
        assets->blockset, assets->palette, static_cast<int>(tile_count),
        it->second, image.rgba.data(), image.width, image.height,
        placement.dst_x, placement.dst_y));
    image.rendered_screens.push_back(placement.map_id);
  }
  return image;
}

absl::Status OverworldEditor::ExportPngToFileWithDialog(
    const OverworldPngExportOptions& options) {
  const std::string default_name = OverworldPngDefaultFilename(
      options.target, options.selected_minish_index);
  const std::string chosen =
      util::FileDialogWrapper::ShowSaveFileDialog(default_name, "png");
  if (chosen.empty()) {
    return absl::CancelledError("PNG export cancelled");
  }
  std::filesystem::path out_path(chosen);
  if (out_path.extension().empty()) {
    out_path.replace_extension(".png");
  }
  ASSIGN_OR_RETURN(const auto image, RenderPngExport(options));
  RETURN_IF_ERROR(SaveOverworldPngToFile(image, out_path.string()));
  const std::string msg = absl::StrFormat(
      "Exported %dx%d PNG (%zu screen%s) to %s", image.width, image.height,
      image.rendered_screens.size(),
      image.rendered_screens.size() == 1 ? "" : "s", out_path.string());
  png_export_dialog_.status_message = msg;
  png_export_dialog_.status_is_error = false;
  if (dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(msg, ToastType::kSuccess);
  }
  return absl::OkStatus();
}

absl::Status OverworldEditor::CopyPngExportToClipboard(
    const OverworldPngExportOptions& options, const std::string& pasteboard) {
  ASSIGN_OR_RETURN(const auto image, RenderPngExport(options));
  RETURN_IF_ERROR(CopyOverworldPngToClipboard(image, pasteboard));
  const std::string msg = absl::StrFormat(
      "Copied %dx%d PNG (%s) to clipboard", image.width, image.height,
      OverworldPngExportTargetLabel(options.target));
  png_export_dialog_.status_message = msg;
  png_export_dialog_.status_is_error = false;
  if (dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(msg, ToastType::kSuccess);
  }
  return absl::OkStatus();
}

void OverworldEditor::DrawPngExportModal() {
  if (png_export_dialog_.pending_open) {
    ImGui::OpenPopup(kExportPngPopupId);
    png_export_dialog_.pending_open = false;
  }
  if (!ImGui::BeginPopupModal(kExportPngPopupId, nullptr,
                              ImGuiWindowFlags_AlwaysAutoResize)) {
    return;
  }

  auto& opts = png_export_dialog_.options;
  const bool minish_available = MinishAvailable();

  ImGui::Text(ICON_MD_IMAGE " %s", tr("Export Overworld PNG Render"));
  ImGui::Separator();

  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 20.0f);
  if (ImGui::BeginCombo(tr("Target"),
                        OverworldPngExportTargetLabel(opts.target))) {
    static constexpr OverworldPngExportTarget kTargets[] = {
        OverworldPngExportTarget::kKalyxo,
        OverworldPngExportTarget::kEonAbyss,
        OverworldPngExportTarget::kSpecialOverworld,
        OverworldPngExportTarget::kStitchedKalyxoSpecial,
        OverworldPngExportTarget::kMinishWorld,
        OverworldPngExportTarget::kCurrentMinishPage,
    };
    for (const auto target : kTargets) {
      const bool is_minish =
          target == OverworldPngExportTarget::kMinishWorld ||
          target == OverworldPngExportTarget::kCurrentMinishPage;
      const bool enabled = !is_minish || minish_available;
      const bool selected = opts.target == target;
      if (ImGui::Selectable(OverworldPngExportTargetLabel(target), selected,
                            enabled ? ImGuiSelectableFlags_None
                                    : ImGuiSelectableFlags_Disabled)) {
        opts.target = target;
        png_export_dialog_.overlay_cache_valid = false;
        png_export_dialog_.status_message.clear();
      }
      if (!enabled &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s", tr("Minish World maps require an Oracle project with Minish "
                     "graphics."));
      }
      if (selected) {
        ImGui::SetItemDefaultFocus();
      }
    }
    ImGui::EndCombo();
  }

  const bool is_minish_target =
      opts.target == OverworldPngExportTarget::kMinishWorld ||
      opts.target == OverworldPngExportTarget::kCurrentMinishPage;

  if (is_minish_target) {
    ImGui::Checkbox(tr("Include native ROM Minish pages (when no draft)"),
                    &opts.include_native_minish_pages);
    if (opts.target == OverworldPngExportTarget::kCurrentMinishPage) {
      ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
      const std::string page_label = absl::StrFormat(
          "$%02X", zelda3::kMinishFirstArea + opts.selected_minish_index);
      if (ImGui::BeginCombo(tr("Minish Page"), page_label.c_str())) {
        for (int i = 0; i < MinishTerrain::kCount; ++i) {
          const bool has_draft = minish_ && minish_->has(i);
          const bool has_native = game_data_ && game_data_->gfx_sheet_window &&
                                  game_data_->gfx_sheet_window->FindMinishArea(
                                      zelda3::kMinishFirstArea + i) != nullptr;
          const std::string item_label = absl::StrFormat(
              "$%02X (%s)", zelda3::kMinishFirstArea + i,
              has_draft ? "Draft" : (has_native ? "Native" : "Empty"));
          if (ImGui::Selectable(item_label.c_str(),
                                opts.selected_minish_index == i)) {
            opts.selected_minish_index = i;
          }
        }
        ImGui::EndCombo();
      }
    }
    ImGui::TextDisabled(
        "%s", tr("Minish pages export at native 512x512 px per page (packed "
                 "edge-to-edge in a square grid)."));
  } else {
    const auto plan = BuildOverworldPngLayoutPlan(
        opts.target, overworld_.materialized_map_count());
    ImGui::TextDisabled(tr("Output: %d x %d px (%zu screen%s, 0 px gutter)"),
                        plan.width, plan.height, plan.placements.size(),
                        plan.placements.size() == 1 ? "" : "s");
    ImGui::Spacing();
    ImGui::SeparatorText(tr("Subscreen Overlays"));
    if (ImGui::Checkbox(tr("Background subscreen overlays"),
                        &opts.subscreen.show_background)) {
      opts.subscreen.ClearBackgroundOverrides();
    }
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("Foreground subscreen overlays"),
                        &opts.subscreen.show_foreground)) {
      opts.subscreen.ClearForegroundOverrides();
    }

    if (ImGui::Button(tr("Sync from Canvas"))) {
      opts.subscreen = CaptureSubscreenVisibility();
      png_export_dialog_.overlay_cache_valid = false;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Apply to Canvas"))) {
      ApplySubscreenVisibility(opts.subscreen);
      png_export_dialog_.status_message =
          "Applied subscreen overlay toggles to canvas.";
      png_export_dialog_.status_is_error = false;
    }
    if (!opts.subscreen.per_screen.empty()) {
      ImGui::SameLine();
      if (ImGui::Button(tr("Reset Overrides"))) {
        opts.subscreen.ClearOverrides();
      }
    }

    const size_t map_count =
        static_cast<size_t>(overworld_.materialized_map_count());
    if (!png_export_dialog_.overlay_cache_valid ||
        png_export_dialog_.cached_target != opts.target ||
        png_export_dialog_.cached_map_count != map_count) {
      png_export_dialog_.overlay_cache =
          CollectTargetSubscreenOverlays(overworld_, opts.target);
      png_export_dialog_.cached_target = opts.target;
      png_export_dialog_.cached_map_count = map_count;
      png_export_dialog_.overlay_cache_valid = true;
    }

    const auto& overlays = png_export_dialog_.overlay_cache;
    if (overlays.empty()) {
      ImGui::TextDisabled(
          "%s",
          tr("No screens in this target have active subscreen overlays."));
    } else {
      ImGui::Spacing();
      ImGui::TextDisabled(
          tr("Per-screen overrides (%zu screen%s with overlays):"),
          overlays.size(), overlays.size() == 1 ? "" : "s");
      const float table_h = std::min(
          ImGui::GetFontSize() * 12.0f,
          (overlays.size() + 1.5f) * ImGui::GetFrameHeightWithSpacing());
      if (ImGui::BeginTable("##ExportSubscreenTable", 5,
                            ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                ImGuiTableFlags_BordersInnerH |
                                ImGuiTableFlags_SizingFixedFit,
                            ImVec2(ImGui::GetFontSize() * 34.0f, table_h))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(tr("Screen"));
        ImGui::TableSetupColumn(tr("Overlay"));
        ImGui::TableSetupColumn(tr("Role"));
        ImGui::TableSetupColumn(tr("BG"));
        ImGui::TableSetupColumn(tr("FG"));
        ImGui::TableHeadersRow();
        for (const auto& info : overlays) {
          gui::IdScope row_id(info.map_id);
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          ImGui::Text("$%02X", info.map_id);
          ImGui::TableSetColumnIndex(1);
          ImGui::Text("$%02X", info.overlay_id);
          ImGui::TableSetColumnIndex(2);
          ImGui::TextDisabled("%s%s (%s)", info.background ? "BG" : "FG",
                              info.additive ? "+" : "",
                              PlacementLabel(info.placement));
          ImGui::TableSetColumnIndex(3);
          if (info.background) {
            bool bg_on = opts.subscreen.BackgroundEnabledFor(info.map_id);
            if (ImGui::Checkbox("##bg", &bg_on)) {
              opts.subscreen.SetBackgroundFor(info.map_id, bg_on);
            }
          } else {
            ImGui::TextDisabled("-");
          }
          ImGui::TableSetColumnIndex(4);
          if (!info.background) {
            bool fg_on = opts.subscreen.ForegroundEnabledFor(info.map_id);
            if (ImGui::Checkbox("##fg", &fg_on)) {
              opts.subscreen.SetForegroundFor(info.map_id, fg_on);
            }
          } else {
            ImGui::TextDisabled("-");
          }
        }
        ImGui::EndTable();
      }
    }
  }

  ImGui::Separator();
  const bool clipboard_supported = util::ImageClipboardSupported();
  if (ImGui::Button(ICON_MD_FILE_DOWNLOAD " Save PNG...")) {
    const auto status = ExportPngToFileWithDialog(opts);
    if (!status.ok() && !absl::IsCancelled(status)) {
      png_export_dialog_.status_message = std::string(status.message());
      png_export_dialog_.status_is_error = true;
      if (dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(std::string(status.message()),
                                          ToastType::kError);
      }
    }
  }
  ImGui::SameLine();
  {
    gui::DisabledScope clip_disabled(!clipboard_supported);
    if (ImGui::Button(ICON_MD_CONTENT_COPY " Copy to Clipboard")) {
      const auto status = CopyPngExportToClipboard(opts);
      if (!status.ok()) {
        png_export_dialog_.status_message = std::string(status.message());
        png_export_dialog_.status_is_error = true;
        if (dependencies_.toast_manager) {
          dependencies_.toast_manager->Show(std::string(status.message()),
                                            ToastType::kError);
        }
      }
    }
  }
  if (!clipboard_supported &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s",
                      tr("Image clipboard is not supported on this platform."));
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_CLOSE " Close")) {
    ImGui::CloseCurrentPopup();
  }

  if (!png_export_dialog_.status_message.empty()) {
    gui::StyleColorGuard status_color(ImGuiCol_Text,
                                      png_export_dialog_.status_is_error
                                          ? gui::GetErrorColor()
                                          : gui::GetSuccessColor());
    ImGui::TextWrapped("%s", png_export_dialog_.status_message.c_str());
  }

  ImGui::EndPopup();
}

}  // namespace yaze::editor
