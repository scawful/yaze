#include "app/editor/overworld/canvas/overworld_canvas_renderer.h"
#include "app/editor/overworld/ui/shared/overworld_live_layout.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "util/i18n/tr.h"
#include "zelda3/resource_labels.h"

namespace yaze::editor {

namespace {
void DrawTileAction(const gui::CanvasMenuItem& item) {
  if (ImGui::MenuItem(item.label.c_str(), item.shortcut.c_str(), false,
                      item.enabled_condition())) {
    item.callback();
  }
  if (!item.tooltip.empty() &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", item.tooltip.c_str());
  }
}
}  // namespace

absl::Status OverworldCanvasRenderer::DrawTile16Selector() {
  if (!editor_->blockset_selector_) {
    gui::TileSelectorWidget::Config selector_config;
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    selector_config.tile_size = 16;
    selector_config.display_scale = kTile16SelectorScale;
    selector_config.tiles_per_row = kTile16SelectorColumns;
    selector_config.total_tiles = zelda3::kNumTile16Individual;
    selector_config.draw_offset = ImVec2(kTile16SelectorDrawOffsetX, 0.0f);
    selector_config.highlight_color = theme.selection_primary;

    selector_config.enable_drag = true;
    selector_config.show_hover_tooltip = show_tile_hover_tooltips_;

    editor_->blockset_selector_ = std::make_unique<gui::TileSelectorWidget>(
        "OwBlocksetSelector", selector_config);
    editor_->blockset_selector_->AttachCanvas(&editor_->blockset_canvas_);
    editor_->blockset_canvas_.SetContextMenuOpenCallback(
        [](const ImVec2&) { return false; });
    editor_->blockset_selector_->SetHoverDetailProvider(
        [this](int tile_id) -> std::string {
          if (editor_->MinishActive() && !editor_->bg_active_)
            return "Minish terrain brush";
          if (tile_id < 0 ||
              tile_id >= static_cast<int>(tile16_usage_counts_.size())) {
            return {};
          }
          std::string detail = absl::StrFormat("Placed %d times (%s)",
                                               tile16_usage_counts_[tile_id],
                                               Tile16ScopeLabel());
          if (const auto* catalog = editor_->tile16_catalog()) {
            if (const auto* entry =
                    catalog->Find(static_cast<uint16_t>(tile_id))) {
              if (!entry->yaze_label.empty()) {
                detail += " | " + entry->yaze_label;
              }
              if (!entry->category.empty()) {
                detail += " [" + entry->category + "]";
              }
            }
          }
          const auto& defs =
              editor_->overworld_.tiles16_for_world(editor_->current_world_);
          if (tile_id < static_cast<int>(defs.size())) {
            const auto types = editor_->overworld_.all_tiles_types();
            bool has_64 = false;
            bool has_65 = false;
            const std::array<gfx::TileInfo, 4> quads = {
                defs[tile_id].tile0_, defs[tile_id].tile1_,
                defs[tile_id].tile2_, defs[tile_id].tile3_};
            for (const auto& info : quads) {
              if (info.id_ < types.size()) {
                if (types[info.id_] == 0x64)
                  has_64 = true;
                if (types[info.id_] == 0x65)
                  has_65 = true;
              }
            }
            if (has_64)
              detail += " | HAZARD:$64 Portal";
            if (has_65)
              detail += " | HAZARD:$65 Minish";
          }
          return detail;
        });
  }

  if (editor_->MinishActive() && !editor_->bg_active_) {
    // Use the same picker, without any shared-definition write actions.
    auto& picker = *editor_->blockset_selector_;
    editor_->blockset_canvas_.ClearContextMenuItems();
    picker.ClearDisplayOrder();
    tile16_order_dirty_ = true;
    ImGui::Text("Minish  $%02X", editor_->Surface()->map_id());
    if (!editor_->Surface()->page()) {
      ImGui::TextDisabled("Choose or create a page.");
      return absl::OkStatus();
    }
    const auto ready = editor_->RefreshMinishAtlas();
    if (!ready.ok()) {
      ImGui::TextWrapped("%s", ready.message().data());
      return absl::OkStatus();
    }
    const auto layout = gui::ResolveAdaptiveSheetLayout(
        ImGui::GetContentRegionAvail().x, 16 * kTile16SelectorColumns,
        16 * (zelda3::kNumTile16Individual / kTile16SelectorColumns),
        tile16_scale_mode_, 0.25f, 4.0f,
        gui::TileSelectorWidget::CurrentScrollbarSize());
    picker.SetDisplayScale(layout.display_scale);
    picker.SetSelectedTile(editor_->current_tile16_);
    const bool filter_pick = picker.DrawFilterBar();
    if (ImGui::BeginChild("##MinishTile16Grid")) {
      const auto size = picker.GetGridContentSize();
      const float scale = editor_->blockset_canvas_.global_scale();
      editor_->blockset_canvas_.SetCanvasSize(
          ImVec2(size.x / scale, size.y / scale));
      auto result = picker.Render(editor_->SurfaceAtlas(), true);
      if (filter_pick || result.tile_clicked || result.selection_changed) {
        if (editor_->ScratchTerrainBlocked()) {
          picker.SetSelectedTile(editor_->current_tile16_);
        } else {
          editor_->ActivateScratchTerrain();
          editor_->ClearSelectionBrush();
          editor_->current_tile16_ = picker.GetSelectedTileID();
        }
      }
    }
    ImGui::EndChild();
    return absl::OkStatus();
  }
  editor_->PrepareTile16UsageForSelector();
  editor_->UpdateBlocksetSelectorState();

  auto open_tile16_editor = [this](int tile_id) {
    editor_->RequestTile16Selection(tile_id);
    if (editor_->dependencies_.window_manager) {
      const size_t session_id =
          editor_->dependencies_.window_manager->GetActiveSessionId();
      editor_->dependencies_.window_manager->OpenWindow(
          session_id, OverworldPanelIds::kTile16Editor);
      editor_->dependencies_.window_manager->MarkWindowRecentlyUsed(
          OverworldPanelIds::kTile16Editor);
    }
  };

  const float selector_available_width = ImGui::GetContentRegionAvail().x;
  const int tile_rows =
      (zelda3::kNumTile16Individual + kTile16SelectorColumns - 1) /
      kTile16SelectorColumns;
  const gui::AdaptiveSheetLayout selector_layout =
      gui::ResolveAdaptiveSheetLayout(
          selector_available_width, 16 * kTile16SelectorColumns, 16 * tile_rows,
          tile16_scale_mode_, 0.25f, 4.0f,
          gui::TileSelectorWidget::CurrentScrollbarSize());
  editor_->blockset_selector_->SetDisplayScale(selector_layout.display_scale);
  const auto pick_terrain = [this](int tile) {
    if (editor_->PlanningArt()) {
      if (editor_->ScratchTerrainBlocked() || tile < 0 ||
          tile >= editor_->EditableTile16Count()) {
        editor_->blockset_selector_->SetSelectedTile(editor_->current_tile16_);
        return;
      }
      editor_->ActivateScratchTerrain();
    }
    editor_->RequestTile16Selection(tile);
  };
  const auto& layout = CurrentOverworldLayout().tile16;
  const float gap = layout.gap < 0 ? ImGui::GetStyle().ItemSpacing.x
                                   : gui::ScaledPx(layout.gap);
  const float edge = ImGui::GetCursorScreenPos().x + selector_available_width;
  const char* actions =
      layout.text ? "Edit###Tile16Actions" : ICON_MD_EDIT "###Tile16Actions";
  for (const auto& control : layout.controls) {
    const char* label = control == "lookup" ? "Find / Filter*"
                        : control == "actions"
                            ? actions
                            : (layout.text ? "View" : ICON_MD_TUNE);
    const float width = ImGui::CalcTextSize(label, nullptr, true).x +
                        2 * ImGui::GetStyle().FramePadding.x;
    if (&control != &layout.controls.front() && !layout.stack &&
        ImGui::GetItemRectMax().x + gap + width <= edge)
      ImGui::SameLine(0, gap);
    if (control == "lookup") {
      if (editor_->blockset_selector_->DrawFilterBar()) {
        const int id = editor_->blockset_selector_->GetSelectedTileID();
        const auto writable = editor_->tile16_editor_.CheckWritable(id);
        if (writable.ok()) {
          pick_terrain(id);
        } else {
          editor_->blockset_selector_->SetSelectedTile(
              editor_->current_tile16_);
          if (editor_->dependencies_.toast_manager) {
            editor_->dependencies_.toast_manager->Show(
                std::string(writable.message()), ToastType::kWarning);
          }
        }
      }
    } else if (control == "view") {
      DrawTile16ViewControls();
    } else {
      if (ImGui::Button(actions)) {
        ImGui::OpenPopup("Tile16Actions");
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tr("Edit, clone or replace this tile. "
                                   "Right-click a tile to copy its ID."));
      }
    }
  }
  if (ImGui::BeginPopup("Tile16Actions")) {
    gui::CanvasMenuItem edit_tile_item;
    edit_tile_item.label = "Edit Tile16";
    edit_tile_item.icon = ICON_MD_GRID_VIEW;
    edit_tile_item.shortcut = "Double-click";
    edit_tile_item.enabled_condition = [this]() {
      return editor_->blockset_selector_ &&
             editor_->blockset_selector_->GetSelectedTileID() >= 0;
    };
    edit_tile_item.callback = [this, open_tile16_editor]() {
      if (!editor_->blockset_selector_) {
        return;
      }
      open_tile16_editor(editor_->blockset_selector_->GetSelectedTileID());
    };
    DrawTileAction(edit_tile_item);
    auto graphics_item = edit_tile_item;
    graphics_item.label = "Edit Graphics...";
    graphics_item.icon = ICON_MD_IMAGE;
    graphics_item.shortcut.clear();
    graphics_item.callback = [this]() {
      if (editor_->blockset_selector_) {
        editor_->status_ = editor_->OpenGraphicsForTile16Quadrant(
            editor_->blockset_selector_->GetSelectedTileID(), 0);
      }
    };
    DrawTileAction(graphics_item);
    auto graphics_live_item = edit_tile_item;
    graphics_live_item.label = "Edit Sheet Live...";
    graphics_live_item.icon = ICON_MD_BRUSH;
    graphics_live_item.shortcut.clear();
    graphics_live_item.tooltip =
        "Edit this tile's graphics sheet beside the Overworld canvas with live "
        "preview.";
    graphics_live_item.callback = [this]() {
      if (editor_->blockset_selector_) {
        editor_->status_ = editor_->OpenGraphicsForTile16Quadrant(
            editor_->blockset_selector_->GetSelectedTileID(), 0,
            /*stay_in_overworld=*/true);
      }
    };
    DrawTileAction(graphics_live_item);
    gui::CanvasMenuItem clone_item = edit_tile_item;
    clone_item.label = tr("Clone to next unused tile");
    clone_item.icon = ICON_MD_CONTENT_COPY;
    clone_item.shortcut = "Ctrl+Shift+D";
    clone_item.tooltip =
        tr("Copies this Tile16 into the first unused slot. One Undo restores "
           "that slot.");
    clone_item.enabled_condition = [this]() {
      const int target_id =
          editor_->blockset_selector_
              ? editor_->blockset_selector_->GetSelectedTileID()
              : editor_->current_tile16_id();
      return FindFirstUnusedTile16(editor_->tile16_usage_snapshot(), target_id)
          .has_value();
    };
    clone_item.callback = [this]() {
      if (editor_->blockset_selector_) {
        editor_->RequestTile16Selection(
            editor_->blockset_selector_->GetSelectedTileID());
      }
      editor_->status_ = editor_->CloneTile16ToFirstUnused();
    };
    DrawTileAction(clone_item);
    gui::CanvasMenuItem swap_item = edit_tile_item;
    swap_item.label = tr("Swap / Replace in Inventory...");
    swap_item.icon = ICON_MD_SWAP_HORIZ;
    swap_item.shortcut = "";
    swap_item.tooltip = tr(
        "Open Tile16 Inventory Manager with this tile pre-filled as Source A.");
    swap_item.callback = [this]() {
      if (editor_->blockset_selector_) {
        editor_->OpenTile16InventoryManager(
            editor_->blockset_selector_->GetSelectedTileID());
      }
    };
    DrawTileAction(swap_item);
    DrawTileAction(editor_->blockset_selector_->CopyTileIdMenuItem());
    AddTile16DefinitionMenuItems();
    ImGui::EndPopup();
  }
  {
    const bool any_oost = editor_->overworld_.HasWorld1Tile16Bank() ||
                          editor_->overworld_.HasWorld2Tile16Bank() ||
                          editor_->overworld_.oost_header().has_value();
    const int world =
        editor_->bg_active_
            ? OverworldCanvasLayout::WorldForMap(editor_->Tile16SourceMap())
            : editor_->current_world_;
    const bool dedicated = editor_->overworld_.HasDedicatedWorldTile16(world);
    // Special World without an active World-2 bank silently shares LW IDs.
    const bool shared_special = world == 2 && !dedicated &&
                                editor_->overworld_.oost_header().has_value();
    if (any_oost || shared_special) {
      const std::string bank_label =
          editor_->overworld_.Tile16BankLabelForWorld(world);
      const ImVec4 color = dedicated ? gui::GetSuccessVec4()
                                     : (shared_special ? gui::GetWarningVec4()
                                                       : gui::GetInfoColor());
      if (editor_->bg_active_) {
        const int id = editor_->Surface()->map_id();
        ImGui::TextColored(color, "BG $%02X   %s", id, bank_label.c_str());
      } else {
        ImGui::TextColored(color, "%s %s", ICON_MD_STORAGE, bank_label.c_str());
      }
      if (shared_special && ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Special World Tile16 edits use the shared Light World bank.\n"
            "OOST World-2 is inactive on this ROM — new Special shapes "
            "consume Light World IDs.");
      }
    }
  }
  RefreshTile16Order(tile16_grid_hovered_);
  // A range exists only in Tile ID order and only around the current brush.
  if (!IsTile16IdOrder() || tile16_range_.anchor != editor_->current_tile16_) {
    tile16_range_ = {};
  }
  DrawTile16RangeStatus();

  bool atlas_ready = false;
  bool using_scope_preview = false;
  gfx::Bitmap* atlas_ptr =
      ResolveTile16SelectorAtlas(&atlas_ready, &using_scope_preview);
  if (using_scope_preview) {
    {
      gui::ScopedTabularFont tabular_font;
      ImGui::TextDisabled(
          tr("Graphics: %02X %s"), tile16_scope_area_,
          zelda3::GetOverworldMapLabel(tile16_scope_area_).c_str());
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Current map##ResetTile16ScopeGfx"))) {
      tile16_scope_ = Tile16UsageScope::kCurrentArea;
      tile16_order_dirty_ = true;
    }
  }
  if (tile16_hide_unused_ || tile16_only_unused_) {
    ImGui::TextDisabled(tile16_only_unused_ ? tr("View: Only unused (%s)")
                                            : tr("View: Hiding unused (%s)"),
                        Tile16ScopeLabel().c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Show all##ClearTile16UnusedView"))) {
      tile16_hide_unused_ = false;
      tile16_only_unused_ = false;
      tile16_order_dirty_ = true;
    }
  }
  if (editor_->current_tile16_ >= 0 &&
      editor_->blockset_selector_->CellOfTile(editor_->current_tile16_) < 0) {
    {
      gui::ScopedTabularFont tabular_font;
      ImGui::TextDisabled(tr("Selected 0x%03X hidden by filter"),
                          editor_->current_tile16_);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Show##ShowHiddenTile16"))) {
      tile16_hide_unused_ = false;
      tile16_only_unused_ = false;
      tile16_scope_ = Tile16UsageScope::kAllMaps;
      editor_->SetTile16UsageFilter(Tile16UsageFilter::kAll);
      tile16_order_dirty_ = true;
      editor_->ScrollBlocksetCanvasToCurrentTile();
    }
  }

  // Padding is read at BeginChild; pop it right away so the grid's tooltip
  // and context menu keep normal popup padding.
  bool grid_visible = false;
  {
    gui::StyleVarGuard padding_guard(ImGuiStyleVar_WindowPadding,
                                     ImVec2(0.0f, 0.0f));
    grid_visible = ImGui::BeginChild("##Tile16Grid", ImVec2(0.0f, 0.0f),
                                     ImGuiChildFlags_None,
                                     ImGuiWindowFlags_AlwaysVerticalScrollbar);
  }
  if (!grid_visible) {
    ImGui::EndChild();
    return absl::OkStatus();
  }

  gfx::Bitmap& atlas =
      atlas_ptr != nullptr ? *atlas_ptr : editor_->tile16_blockset_.atlas;
  // Adaptive tile cells can extend beyond the legacy fixed canvas bounds.
  // Size this selector's hit area to its displayed grid, including filters.
  const ImVec2 grid_size = editor_->blockset_selector_->GetGridContentSize();
  if (grid_size.y <= 0.0f) {
    ImGui::Spacing();
    ImGui::TextDisabled(ICON_MD_SEARCH_OFF " %s",
                        tr("No Tile16 entries match the current filter."));
    if (ImGui::SmallButton(ICON_MD_CLEAR " Clear filter##ClearTile16Grid")) {
      tile16_hide_unused_ = false;
      tile16_only_unused_ = false;
      tile16_scope_ = Tile16UsageScope::kAllMaps;
      editor_->SetTile16UsageFilter(Tile16UsageFilter::kAll);
      tile16_order_dirty_ = true;
    }
    gui::AutoRegisterLastItem("button", "tile16_grid_clear_filter",
                              "Clear Tile16 selector filters");
    ImGui::EndChild();
    return absl::OkStatus();
  }
  const float canvas_scale = editor_->blockset_canvas_.global_scale();
  editor_->blockset_canvas_.SetCanvasSize(
      ImVec2(grid_size.x / canvas_scale, grid_size.y / canvas_scale));
  auto result = editor_->blockset_selector_->Render(atlas, atlas_ready);
  DrawTile16RangeOverlay();

  if (editor_->ScratchTerrainBlocked() &&
      (result.tile_clicked || result.tile_right_clicked)) {
    editor_->blockset_selector_->SetSelectedTile(editor_->current_tile16_);
    ImGui::EndChild();
    return absl::OkStatus();
  }
  bool range_only = false;
  if (result.tile_clicked || result.tile_right_clicked) {
    range_only =
        HandleTile16RangeClick(result.selected_tile, result.tile_right_clicked);
  }
  if ((result.selection_changed || result.tile_clicked) && !range_only) {
    pick_terrain(result.selected_tile);
    // Note: We do NOT auto-scroll here because it breaks user interaction.
    // The canvas should only scroll when explicitly requested (e.g., when
    // selecting a tile from the overworld canvas via
    // ScrollBlocksetCanvasToCurrentTile).
  }

  if (result.tile_double_clicked) {
    open_tile16_editor(result.selected_tile);
  }

  tile16_grid_hovered_ = ImGui::IsWindowHovered();
  const bool any_popup =
      ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
  if (tile16_grid_hovered_ && !ImGui::GetIO().WantTextInput && !any_popup) {
    if (tile16_range_.active() && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      tile16_range_ = {};
    }
    if (ImGui::GetIO().KeyShift && !IsTile16IdOrder()) {
      ImGui::SetTooltip(
          "%s", tr("Range select works in Tile ID order. Sort by Tile ID to "
                   "use it."));
    }
  }
  ImGui::EndChild();
  return absl::OkStatus();
}

bool OverworldCanvasRenderer::IsTile16IdOrder() const {
  return tile16_sort_ == zelda3::Tile16SortMode::kTileId &&
         !tile16_hide_unused_ && !tile16_only_unused_ &&
         editor_->tile16_usage_filter() == Tile16UsageFilter::kAll;
}

bool OverworldCanvasRenderer::HandleTile16RangeClick(int tile_id,
                                                     bool right_click) {
  auto* selector = editor_->blockset_selector_.get();
  if (tile_id < 0) {
    return false;
  }
  if (right_click) {
    // Project terrain has its own document. Pick the brush there without
    // copying unrelated ROM definitions into the range clipboard.
    const bool can_copy = !editor_->IsProjectTerrainMap(editor_->current_map_);
    if (tile16_range_.count() > 1 && tile16_range_.Contains(tile_id)) {
      if (can_copy) {
        editor_->status_.Update(
            editor_->tile16_editor_.CopyTile16RangeToClipboard(
                tile16_range_.first(), tile16_range_.count()));
      }
      selector->SetSelectedTile(tile16_range_.anchor);
      return true;
    }
    tile16_range_ = {};
    if (can_copy) {
      editor_->status_.Update(
          editor_->tile16_editor_.CopyTile16RangeToClipboard(tile_id, 1));
    }
    return false;
  }
  if (!ImGui::GetIO().KeyShift || !IsTile16IdOrder()) {
    tile16_range_ = {};
    return false;
  }
  const int brush = editor_->current_tile16_;
  for (int id = std::min(brush, tile_id); id <= std::max(brush, tile_id);
       ++id) {
    const auto writable = editor_->tile16_editor_.CheckWritable(id);
    if (!writable.ok()) {
      if (editor_->dependencies_.toast_manager) {
        editor_->dependencies_.toast_manager->Show(
            std::string(writable.message()), ToastType::kWarning);
      }
      selector->SetSelectedTile(brush);
      return true;
    }
  }
  if (tile16_range_.anchor != brush) {
    tile16_range_ = {brush, brush};
  }
  tile16_range_.extent = tile_id;
  selector->SetSelectedTile(brush);
  return true;
}

void OverworldCanvasRenderer::DrawTile16RangeStatus() {
  if (tile16_range_.count() < 2) {
    return;
  }
  ImGui::SameLine();
  ImGui::TextDisabled("$%03X-$%03X (%d)", tile16_range_.first(),
                      tile16_range_.last(), tile16_range_.count());
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr("Tile16 range for copying definitions. "
                               "Shift+click extends it; Esc clears it."));
  }
}

void OverworldCanvasRenderer::DrawTile16RangeOverlay() {
  auto* selector = editor_->blockset_selector_.get();
  ImDrawList* draw_list = editor_->blockset_canvas_.draw_list();
  if (tile16_range_.count() < 2 || draw_list == nullptr) {
    return;
  }
  const ImVec2 origin = editor_->blockset_canvas_.zero_point();
  const ImVec2 scroll = editor_->blockset_canvas_.scrolling();
  const float cell = selector->TileCellSize();
  ImVec4 fill = gui::ThemeManager::Get().GetCurrentTheme().selection_primary;
  fill.w = 0.25f;
  const ImU32 fill_color = ImGui::GetColorU32(fill);
  for (int id = tile16_range_.first(); id <= tile16_range_.last(); ++id) {
    const ImVec2 tile = selector->TileOrigin(id);
    if (tile.x < 0.0f) {
      continue;
    }
    const ImVec2 p0(origin.x + scroll.x + tile.x, origin.y + scroll.y + tile.y);
    draw_list->AddRectFilled(p0, ImVec2(p0.x + cell, p0.y + cell), fill_color);
  }
}

void OverworldCanvasRenderer::AddTile16DefinitionMenuItems() {
  const bool project_terrain =
      editor_->IsProjectTerrainMap(editor_->current_map_);
  const bool ranged = tile16_range_.count() > 1;
  auto resolve_first = [this]() -> int {
    if (tile16_range_.count() > 1) {
      return tile16_range_.first();
    }
    return editor_->blockset_selector_
               ? editor_->blockset_selector_->GetSelectedTileID()
               : -1;
  };
  auto resolve_count = [this]() -> int {
    return tile16_range_.count() > 1 ? tile16_range_.count() : 1;
  };
  const int initial_first = resolve_first();
  const int initial_count = resolve_count();
  auto show_toast = [this](const std::string& message, ToastType type) {
    if (editor_->dependencies_.toast_manager) {
      editor_->dependencies_.toast_manager->Show(message, type);
    }
  };

  gui::CanvasMenuItem copy_item;
  copy_item.label =
      ranged ? absl::StrFormat("%s (%d)", tr("Copy Tile16 definitions"),
                               initial_count)
             : std::string(tr("Copy Tile16 definition"));
  copy_item.icon = ICON_MD_CONTENT_COPY;
  copy_item.enabled_condition = [project_terrain, resolve_first]() {
    return !project_terrain && resolve_first() >= 0;
  };
  if (project_terrain) {
    copy_item.tooltip =
        tr("This map uses project terrain. Tile16 definition copy works on ROM "
           "maps.");
  }
  copy_item.callback = [this, resolve_first, resolve_count, show_toast]() {
    const int first = resolve_first();
    const int count = resolve_count();
    if (first >= 0) {
      editor_->RequestTile16Selection(first);
    }
    const auto status =
        editor_->tile16_editor_.CopyTile16RangeToClipboard(first, count);
    if (!status.ok()) {
      show_toast(std::string(status.message()), ToastType::kError);
      return;
    }
    show_toast(absl::StrFormat("Copied %d Tile16 definitions ($%03X-$%03X)",
                               count, first, first + count - 1),
               ToastType::kSuccess);
  };
  DrawTileAction(copy_item);

  const auto& clipboard = editor_->tile16_editor_.range_clipboard();
  const int paste_count = clipboard.count();
  auto compute_blocker = [this, project_terrain, paste_count](int dest) {
    const auto& cb = editor_->tile16_editor_.range_clipboard();
    std::string blocker =
        cb.has_data()
            ? Tile16RangePasteBlocker(paste_count, dest, !IsTile16IdOrder(),
                                      project_terrain)
            : std::string(tr("Copy Tile16 definitions first."));
    if (blocker.empty() && dest >= 0) {
      for (int id = dest; id < dest + paste_count; ++id) {
        const auto writable = editor_->tile16_editor_.CheckWritable(id);
        if (!writable.ok()) {
          blocker = std::string(writable.message());
          break;
        }
      }
    }
    return blocker;
  };
  const std::string initial_blocker = compute_blocker(initial_first);
  gui::CanvasMenuItem paste_item;
  paste_item.label =
      (clipboard.has_data() && ranged && initial_first >= 0)
          ? absl::StrFormat("%s (%d, $%03X-$%03X)",
                            tr("Paste Tile16 definitions"), paste_count,
                            initial_first, initial_first + paste_count - 1)
          : (clipboard.has_data()
                 ? absl::StrFormat("%s (%d)", tr("Paste Tile16 definitions"),
                                   paste_count)
                 : std::string(tr("Paste Tile16 definitions")));
  paste_item.icon = ICON_MD_CONTENT_PASTE;
  paste_item.enabled_condition = [resolve_first, compute_blocker]() {
    const int dest = resolve_first();
    return dest >= 0 && compute_blocker(dest).empty();
  };
  paste_item.tooltip =
      initial_blocker.empty()
          ? std::string(tr("Overwrites these definitions, so every placement "
                           "of them changes. One Undo restores all of them."))
          : initial_blocker;
  paste_item.callback = [this, resolve_first, paste_count, compute_blocker,
                         show_toast]() {
    const int first = resolve_first();
    if (first < 0) {
      return;
    }
    const std::string blocker = compute_blocker(first);
    if (!blocker.empty()) {
      show_toast(blocker, ToastType::kWarning);
      return;
    }
    int placements = 0;
    for (int id = first; id < first + paste_count; ++id) {
      placements += tile16_usage_count(id);
    }
    const auto status = editor_->tile16_editor_.PasteTile16RangeAt(first);
    if (!status.ok()) {
      show_toast(std::string(status.message()), ToastType::kError);
      return;
    }
    tile16_order_dirty_ = true;
    show_toast(
        absl::StrFormat("Pasted %d Tile16 over $%03X-$%03X (placed %d times "
                        "in %s). Undo restores all %d.",
                        paste_count, first, first + paste_count - 1, placements,
                        Tile16ScopeLabel(), paste_count),
        ToastType::kSuccess);
  };
  DrawTileAction(paste_item);
}

std::string Tile16RangePasteBlocker(int count, int dest, bool has_display_order,
                                    bool project_terrain) {
  if (project_terrain) {
    return tr(
        "This map uses project terrain. Tile16 definition paste works "
        "on ROM maps.");
  }
  if (has_display_order && count > 1) {
    return tr(
        "Paste writes consecutive Tile IDs. Sort by Tile ID and show "
        "unused tiles to use it.");
  }
  if (count <= 0 || dest < 0) {
    return tr("Select a destination Tile16.");
  }
  if (dest + count > zelda3::kNumTile16Individual) {
    return absl::StrFormat("%s ($%03X)",
                           tr("The pasted range runs past the last Tile16"),
                           zelda3::kNumTile16Individual - 1);
  }
  return {};
}

std::string OverworldCanvasRenderer::Tile16ScopeLabel() const {
  if (editor_->bg_active_)
    return tile16_scope_ == Tile16UsageScope::kCurrentArea
               ? tr("This subscreen")
               : tr("Subscreen maps");
  switch (tile16_scope_) {
    case Tile16UsageScope::kAllMaps:
      return tr("All maps");
    case Tile16UsageScope::kCurrentWorld:
      switch (editor_->current_world_) {
        case 1:
          return tr("Dark World");
        case 2:
          return tr("Special World");
        default:
          return tr("Light World");
      }
    case Tile16UsageScope::kCurrentArea:
      return tr("This area");
    case Tile16UsageScope::kArea:
      return absl::StrFormat("%02X %s", tile16_scope_area_,
                             zelda3::GetOverworldMapLabel(tile16_scope_area_));
  }
  return {};
}

std::vector<int> OverworldCanvasRenderer::Tile16ScopeMaps() const {
  const auto& maps = editor_->overworld_.overworld_maps();
  const int map_count = static_cast<int>(maps.size());
  const int total_maps =
      (editor_->lyra_canvas_.loaded() && editor_->lyra_canvas_.document())
          ? std::max(map_count, core::LyraTerrainDocument::kFirstMap +
                                    core::LyraTerrainDocument::kMapCount)
          : map_count;
  std::vector<int> map_ids;
  map_ids.reserve(total_maps);
  switch (tile16_scope_) {
    case Tile16UsageScope::kAllMaps:
      for (int id = 0; id < total_maps; ++id) {
        map_ids.push_back(id);
      }
      break;
    case Tile16UsageScope::kCurrentWorld:
      for (int id = 0; id < total_maps; ++id) {
        if (OverworldCanvasLayout::ClampedWorldForMap(id) ==
            editor_->current_world_) {
          map_ids.push_back(id);
        }
      }
      break;
    case Tile16UsageScope::kCurrentArea:
    case Tile16UsageScope::kArea: {
      const int anchor = tile16_scope_ == Tile16UsageScope::kArea
                             ? tile16_scope_area_
                             : editor_->current_map_;
      if (anchor < 0 || anchor >= total_maps) {
        break;
      }
      const int parent = anchor < map_count ? maps[anchor].parent() : anchor;
      for (int id = 0; id < total_maps; ++id) {
        const int id_parent = id < map_count ? maps[id].parent() : id;
        if (id_parent == parent) {
          map_ids.push_back(id);
        }
      }
      break;
    }
  }
  return map_ids;
}

void OverworldCanvasRenderer::RefreshTile16Order(bool grid_hovered) {
  constexpr double kRecountIntervalSeconds = 0.5;
  auto* selector = editor_->blockset_selector_.get();
  if (selector == nullptr) {
    return;
  }
  if (!editor_->overworld_.is_loaded()) {
    ResetTile16Order();
    return;
  }

  const auto* current_map =
      editor_->overworld_.overworld_map(editor_->current_map_);
  const int current_parent =
      current_map != nullptr ? current_map->parent() : editor_->current_map_;
  const Tile16UsageFilter usage_filter = editor_->tile16_usage_filter();
  const uint64_t usage_gen = editor_->tile16_usage_snapshot_generation();
  const bool inputs_changed =
      (tile16_scope_ == Tile16UsageScope::kCurrentWorld &&
       editor_->current_world_ != tile16_counted_world_) ||
      (tile16_scope_ == Tile16UsageScope::kCurrentArea &&
       (current_parent != tile16_counted_parent_ ||
        editor_->current_map_ != tile16_counted_map_)) ||
      usage_filter != tile16_counted_filter_ ||
      usage_gen != tile16_counted_usage_generation_;
  const double now = ImGui::GetTime();
  const bool busy = grid_hovered || ImGui::IsAnyMouseDown();
  const bool stale = now - tile16_last_count_time_ >= kRecountIntervalSeconds;
  if (!tile16_order_dirty_ && (busy || (!inputs_changed && !stale))) {
    return;
  }

  std::vector<int> counts(zelda3::kNumTile16Individual, 0);
  if (editor_->bg_active_) {
    const auto& doc = *editor_->overlays_;
    const auto& grid = doc.grid();
    for (int i = 0; i < grid.count; ++i) {
      const int slot = grid.slots[i];
      if (tile16_scope_ == Tile16UsageScope::kCurrentArea &&
          slot != doc.index())
        continue;
      for (auto tile : doc.PageAt(slot)->tiles)
        if (tile < counts.size())
          ++counts[tile];
    }
  } else
    for (const int map_id : Tile16ScopeMaps()) {
      if (editor_->IsProjectTerrainMap(map_id) &&
          editor_->lyra_canvas_.document() != nullptr) {
        const int index = map_id - core::LyraTerrainDocument::kFirstMap;
        if (index >= 0 && index < core::LyraTerrainDocument::kMapCount) {
          for (uint16_t tile :
               editor_->lyra_canvas_.document()->maps()[index]) {
            if (tile < counts.size()) {
              counts[tile]++;
            }
          }
        }
        continue;
      }
      if (map_id <
          static_cast<int>(editor_->overworld_.overworld_maps().size())) {
        zelda3::AccumulateTile16MapUsage(
            editor_->overworld_.GetMapTiles(
                OverworldCanvasLayout::ClampedWorldForMap(map_id)),
            OverworldCanvasLayout::LocalIndex(map_id), &counts);
      }
    }
  tile16_last_count_time_ = now;
  tile16_counted_world_ = editor_->current_world_;
  tile16_counted_parent_ = current_parent;
  tile16_counted_map_ = editor_->current_map_;
  tile16_counted_filter_ = usage_filter;
  tile16_counted_usage_generation_ = usage_gen;
  const bool order_changed =
      tile16_order_dirty_ || inputs_changed || counts != tile16_usage_counts_;
  tile16_usage_counts_ = std::move(counts);
  tile16_order_dirty_ = false;
  if (!order_changed) {
    return;
  }

  if (tile16_sort_ == zelda3::Tile16SortMode::kTileId && !tile16_hide_unused_ &&
      !tile16_only_unused_) {
    selector->ClearDisplayOrder();
  } else {
    std::vector<int> order = zelda3::BuildTile16DisplayOrder(
        tile16_usage_counts_, tile16_sort_, tile16_hide_unused_);
    if (tile16_only_unused_) {
      order.erase(
          std::remove_if(order.begin(), order.end(),
                         [this](int id) {
                           return id >= 0 &&
                                  id < static_cast<int>(
                                           tile16_usage_counts_.size()) &&
                                  tile16_usage_counts_[id] > 0;
                         }),
          order.end());
    }
    selector->SetDisplayOrder(std::move(order));
  }
  editor_->ApplyTile16UsageFilter();
}

void OverworldCanvasRenderer::ResetTile16Order() {
  if (editor_->blockset_selector_) {
    editor_->blockset_selector_->ClearDisplayOrder();
  }
  tile16_usage_counts_.clear();
  tile16_scope_preview_map_ = -1;
  tile16_scope_preview_serial_ = 0;
  tile16_order_dirty_ = true;
}

gfx::Bitmap* OverworldCanvasRenderer::ResolveTile16SelectorAtlas(
    bool* out_ready, bool* out_using_scope_preview) {
  if (out_using_scope_preview) {
    *out_using_scope_preview = false;
  }
  if (editor_->bg_active_) {
    const bool ready = editor_->minish_status_.ok() &&
                       editor_->overlays_->page() &&
                       editor_->RefreshMinishAtlas().ok();
    if (out_ready)
      *out_ready = ready && editor_->SurfaceAtlas().texture();
    return ready ? &editor_->SurfaceAtlas() : nullptr;
  }
  const int current_map_id = editor_->current_map_;
  const auto* active_map = editor_->overworld_.overworld_map(current_map_id);
  const int current_parent =
      active_map != nullptr ? active_map->parent() : current_map_id;

  // When the user explicitly scopes the Tile16 selector to another area (e.g.,
  // Red Rock Desert $36 while editing Dark World), render the grid with that
  // area's own graphics sheets and palette so per-world/area custom tiles
  // (like OOSG $F9) display accurately instead of blank/wrong tiles.
  if (tile16_scope_ == Tile16UsageScope::kArea &&
      editor_->overworld_.is_loaded()) {
    const int target_map_id = tile16_scope_area_;
    if (editor_->IsProjectTerrainMap(target_map_id)) {
      gfx::Bitmap& lyra_atlas = editor_->lyra_canvas_.MapAtlas(target_map_id);
      if (out_ready) {
        *out_ready = lyra_atlas.is_active();
      }
      if (out_using_scope_preview) {
        *out_using_scope_preview = (target_map_id != current_parent);
      }
      return &lyra_atlas;
    }
    if (target_map_id >= 0 &&
        target_map_id <
            static_cast<int>(editor_->overworld_.overworld_maps().size())) {
      const auto* scoped_map = editor_->overworld_.overworld_map(target_map_id);
      const int scoped_parent =
          scoped_map != nullptr ? scoped_map->parent() : target_map_id;
      if (scoped_parent != current_parent) {
        if (scoped_map != nullptr && !scoped_map->is_built()) {
          (void)editor_->overworld_.EnsureMapBuilt(scoped_parent);
          scoped_map = editor_->overworld_.overworld_map(scoped_parent);
        }
        if (scoped_map != nullptr && scoped_map->is_built() &&
            !scoped_map->current_tile16_blockset().empty()) {
          const uint64_t serial = scoped_map->bitmap_serial();
          if (tile16_scope_preview_map_ != scoped_parent ||
              tile16_scope_preview_serial_ != serial ||
              !tile16_scope_preview_atlas_.is_active()) {
            const auto& blockset_data = scoped_map->current_tile16_blockset();
            if (!tile16_scope_preview_atlas_.is_active()) {
              tile16_scope_preview_atlas_.Create(0x80, 0x2000, 8,
                                                 blockset_data);
            } else {
              tile16_scope_preview_atlas_.set_data(blockset_data);
            }
            tile16_scope_preview_atlas_.SetPalette(
                scoped_map->current_palette());
            if (tile16_scope_preview_atlas_.is_active() &&
                tile16_scope_preview_atlas_.surface()) {
              gfx::Arena::Get().QueueTextureCommand(
                  tile16_scope_preview_atlas_.texture()
                      ? gfx::Arena::TextureCommandType::UPDATE
                      : gfx::Arena::TextureCommandType::CREATE,
                  &tile16_scope_preview_atlas_);
            }
            tile16_scope_preview_map_ = scoped_parent;
            tile16_scope_preview_serial_ = serial;
          }
          if (out_ready) {
            *out_ready = tile16_scope_preview_atlas_.is_active();
          }
          if (out_using_scope_preview) {
            *out_using_scope_preview = true;
          }
          return &tile16_scope_preview_atlas_;
        }
      }
    }
  }

  const bool project_terrain = editor_->IsProjectTerrainMap(current_map_id);
  gfx::Bitmap& atlas = project_terrain
                           ? editor_->lyra_canvas_.MapAtlas(current_map_id)
                           : editor_->tile16_blockset_.atlas;
  if (out_ready) {
    *out_ready =
        atlas.is_active() && (project_terrain || editor_->map_blockset_loaded_);
  }
  return &atlas;
}

void OverworldCanvasRenderer::DrawTile16ViewControls() {
  if (ImGui::Button(CurrentOverworldLayout().tile16.text ? "View###Tile16View"
                                                         : ICON_MD_TUNE
                        "###Tile16View"))
    ImGui::OpenPopup("Tile16UsageScope");
  ImGui::SetItemTooltip("%s", tr("Scale, sort and usage scope"));
  gui::AutoRegisterLastItem("button", "tile16_usage_scope");

  ImGui::SetNextWindowSizeConstraints(gui::ScaledSize(250.0f, 0.0f),
                                      gui::ScaledSize(380.0f, 480.0f));
  if (ImGui::BeginPopup("Tile16UsageScope")) {
    DrawSheetScaleControl("##Tile16Scale", &tile16_scale_mode_);
    const char* sort_labels[] = {tr("Freq High -> Low"), tr("Freq Low -> High"),
                                 tr("Unused (0-ref) First"), tr("Tile ID")};
    int sort = 0;
    switch (tile16_sort_) {
      case zelda3::Tile16SortMode::kUsage:
        sort = 0;
        break;
      case zelda3::Tile16SortMode::kUsageAsc:
        sort = 1;
        break;
      case zelda3::Tile16SortMode::kUnusedFirst:
        sort = 2;
        break;
      case zelda3::Tile16SortMode::kTileId:
      default:
        sort = 3;
        break;
    }
    if (ImGui::Combo(tr("Sort"), &sort, sort_labels,
                     IM_ARRAYSIZE(sort_labels))) {
      switch (sort) {
        case 0:
          tile16_sort_ = zelda3::Tile16SortMode::kUsage;
          break;
        case 1:
          tile16_sort_ = zelda3::Tile16SortMode::kUsageAsc;
          break;
        case 2:
          tile16_sort_ = zelda3::Tile16SortMode::kUnusedFirst;
          break;
        case 3:
        default:
          tile16_sort_ = zelda3::Tile16SortMode::kTileId;
          break;
      }
      tile16_order_dirty_ = true;
    }
    gui::AutoRegisterLastItem("combo", "tile16_sort");
    ImGui::Checkbox(tr("Highlight placements"), &highlight_tile16_uses_);
    gui::AutoRegisterLastItem("checkbox", "tile16_highlight_uses");
    bool previews = show_tile_hover_tooltips_;
    if (ImGui::Checkbox(tr("Tile hover previews"), &previews))
      SetShowTileHoverTooltips(previews);
    gui::AutoRegisterLastItem("checkbox", "tile16_hover_tooltips");
    ImGui::Separator();
    ImGui::TextDisabled("%s", tr("Count placements in"));
    const auto scope_radio = [this](const char* label, Tile16UsageScope scope) {
      if (ImGui::RadioButton(label, tile16_scope_ == scope)) {
        tile16_scope_ = scope;
        tile16_order_dirty_ = true;
      }
    };
    if (ImGui::RadioButton(tr("All maps"),
                           tile16_scope_ == Tile16UsageScope::kAllMaps)) {
      tile16_scope_ = Tile16UsageScope::kAllMaps;
      tile16_hide_unused_ = false;
      tile16_only_unused_ = false;
      tile16_order_dirty_ = true;
    }
    if (!editor_->bg_active_)
      scope_radio(tr("Current world"), Tile16UsageScope::kCurrentWorld);
    scope_radio(tr("Current area"), Tile16UsageScope::kCurrentArea);
    if (ImGui::Checkbox(tr("Hide unused tiles"), &tile16_hide_unused_)) {
      if (tile16_hide_unused_) {
        tile16_only_unused_ = false;
        editor_->tile16_usage_filter_ = Tile16UsageFilter::kAll;
      }
      tile16_order_dirty_ = true;
    }
    if (ImGui::Checkbox(tr("Only unused tiles"), &tile16_only_unused_)) {
      if (tile16_only_unused_) {
        tile16_hide_unused_ = false;
        editor_->tile16_usage_filter_ = Tile16UsageFilter::kAll;
      }
      tile16_order_dirty_ = true;
    }
    gui::AutoRegisterLastItem("checkbox", "tile16_only_unused");
    ImGui::Separator();
    if (!editor_->bg_active_)
      DrawTile16AreaPicker();
    ImGui::EndPopup();
  }
}

void OverworldCanvasRenderer::DrawTile16AreaPicker() {
  ImGui::TextDisabled("%s", tr("Area"));
  const bool has_search = tile16_area_search_[0] != '\0';
  const float clear_w =
      has_search
          ? (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x)
          : 0.0f;
  ImGui::SetNextItemWidth(
      std::max(1.0f, ImGui::GetContentRegionAvail().x - clear_w));
  ImGui::InputTextWithHint("##Tile16AreaSearch",
                           tr("Search map names or IDs..."),
                           tile16_area_search_, sizeof(tile16_area_search_));
  if (has_search) {
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    if (gui::SmallIconButton(ICON_MD_CLEAR "##ClearTile16AreaSearch")) {
      tile16_area_search_[0] = '\0';
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Clear area filter"));
    }
  }
  const std::string needle = absl::AsciiStrToLower(tile16_area_search_);

  if (ImGui::BeginChild("##Tile16AreaList",
                        ImVec2(0.0f, ImGui::GetFrameHeightWithSpacing() * 9.0f),
                        ImGuiChildFlags_Borders)) {
    const auto& maps = editor_->overworld_.overworld_maps();
    int matched = 0;
    for (int id = 0; id < static_cast<int>(maps.size()); ++id) {
      if (maps[id].parent() != id) {
        continue;  // One row per area; large areas list only their parent.
      }
      const char* world_tag = id < 0x40 ? "LW" : (id < 0x80 ? "DW" : "SW");
      const std::string row = absl::StrFormat("%s %02X  %s", world_tag, id,
                                              zelda3::GetOverworldMapLabel(id));
      if (!needle.empty() &&
          absl::AsciiStrToLower(row).find(needle) == std::string::npos) {
        continue;
      }
      ++matched;
      const bool selected =
          tile16_scope_ == Tile16UsageScope::kArea && tile16_scope_area_ == id;
      bool clicked = false;
      {
        gui::ScopedTabularFont tabular_font;
        clicked = ImGui::Selectable(row.c_str(), selected);
      }
      if (clicked) {
        tile16_scope_ = Tile16UsageScope::kArea;
        tile16_scope_area_ = id;
        tile16_hide_unused_ = true;
        tile16_only_unused_ = false;
        tile16_order_dirty_ = true;
        ImGui::CloseCurrentPopup();
      }
    }
    if (matched == 0 && !needle.empty()) {
      ImGui::Spacing();
      ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No areas match \"%s\"",
                          tile16_area_search_);
      if (ImGui::SmallButton(ICON_MD_CLEAR
                             " Clear filter##ClearTile16AreaEmpty")) {
        tile16_area_search_[0] = '\0';
      }
    }
  }
  ImGui::EndChild();
}

}  // namespace yaze::editor
