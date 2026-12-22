// Related header
#include "app/editor/overworld/canvas/overworld_canvas_renderer.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/canvas/overworld_context_target.h"
#include "app/gui/canvas/canvas_utils.h"
#include "app/testing/ui_snapshot_tests.h"
#include "util/i18n/tr.h"

#ifndef IM_PI
#define IM_PI 3.14159265358979323846f
#endif

// C++ standard library headers
#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// Third-party library headers
#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "imgui/imgui.h"

// Project headers
#include "app/editor/overworld/entity/entity.h"
#include "app/editor/overworld/entity/overworld_entity_labels.h"
#include "app/editor/overworld/entity/overworld_entity_renderer.h"
#include "app/editor/overworld/maps/map_properties.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/tile16_editor.h"
#include "app/editor/overworld/ui/navigation/overworld_sidebar.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/overworld/ui/tiles/area_graphics_controls.h"
#include "app/editor/overworld/ui/tiles/overworld_sheet_preview.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/render/tilemap.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/draw_sampling.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "cli/handlers/game/overworld_inspect.h"
#include "core/expanded_overworld_terrain_document.h"
#include "rom/rom.h"
#include "util/log.h"
#include "zelda3/common.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_overlap.h"
#include "zelda3/resource_labels.h"

namespace yaze::editor {
namespace {

int EntityMapId(const zelda3::GameEntity& entity) {
  switch (entity.entity_type_) {
    case zelda3::GameEntity::EntityType::kItem:
      return static_cast<const zelda3::OverworldItem&>(entity).room_map_id_;
    case zelda3::GameEntity::EntityType::kSprite:
      return static_cast<const zelda3::Sprite&>(entity).map_id();
    case zelda3::GameEntity::EntityType::kEntrance:
    case zelda3::GameEntity::EntityType::kExit:
    default:
      return entity.map_id_;
  }
}

ImVec2 ClampUnifiedEntityLocalPos(const zelda3::Overworld& overworld,
                                  const zelda3::GameEntity& entity,
                                  int entity_world, int displayed_map_count,
                                  ImVec2 local_pos, int grid_size) {
  if (entity.entity_type_ == zelda3::GameEntity::EntityType::kSprite) {
    const int owner = static_cast<const zelda3::Sprite&>(entity).map_id();
    const auto* parent = overworld.overworld_map(owner);
    const int min_x = OverworldCanvasLayout::GridX(owner) * kOverworldMapSizePx;
    const int min_y = OverworldCanvasLayout::GridY(owner) * kOverworldMapSizePx;
    int width = kOverworldMapSizePx;
    int height = kOverworldMapSizePx;
    if (parent) {
      const auto size = parent->area_size();
      if (size == zelda3::AreaSizeEnum::LargeArea ||
          size == zelda3::AreaSizeEnum::WideArea) {
        width = 1024;
      }
      if (size == zelda3::AreaSizeEnum::LargeArea ||
          size == zelda3::AreaSizeEnum::TallArea) {
        height = 1024;
      }
    }
    return ImVec2(std::clamp(local_pos.x, static_cast<float>(min_x),
                             static_cast<float>(min_x + width - grid_size)),
                  std::clamp(local_pos.y, static_cast<float>(min_y),
                             static_cast<float>(min_y + height - grid_size)));
  }

  const int max_x = kOverworldWorldBlockPx - grid_size;
  int max_rows = 8;
  if (entity_world == 2) {
    if (entity.entity_type_ == zelda3::GameEntity::EntityType::kItem) {
      max_rows = 4;
    } else {
      max_rows = std::clamp(
          (displayed_map_count - OverworldCanvasLayout::WorldStartMap(2) + 7) /
              8,
          1, 8);
    }
  }
  const int max_y = max_rows * kOverworldMapSizePx - grid_size;
  return ImVec2(std::clamp(local_pos.x, 0.0f, static_cast<float>(max_x)),
                std::clamp(local_pos.y, 0.0f, static_cast<float>(max_y)));
}

}  // namespace

void DrawSheetScaleControl(const char* id, gui::AdaptiveSheetScaleMode* mode) {
  if (mode == nullptr) {
    return;
  }
  constexpr const char* kLabels[] = {"Fit", "1x", "2x", "4x"};
  int selected = static_cast<int>(*mode);
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s", tr("Scale"));
  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::ScaledSize(80.0f, 0.0f).x);
  if (ImGui::Combo(id, &selected, kLabels, IM_ARRAYSIZE(kLabels))) {
    *mode = static_cast<gui::AdaptiveSheetScaleMode>(selected);
  }
}

gui::TileSelectorWidget::Config AreaGraphicsSelectorConfig() {
  // The area sheet is 0x80 pixels wide: Tile8 ID n sits at column n % 16,
  // row n / 16 (see zelda3/overworld/graphics_preview.h).
  constexpr int kTile8Size = 8;
  constexpr int kColumns = 0x80 / kTile8Size;
  gui::TileSelectorWidget::Config config;
  config.tile_size = kTile8Size;
  config.display_scale = 1.0f;
  config.tiles_per_row = kColumns;
  config.total_tiles =
      kColumns * static_cast<int>(kOverworldMapSize) / kTile8Size;
  config.draw_offset = ImVec2(kTile16SelectorDrawOffsetX, 0.0f);
  config.show_hover_tooltip = false;
  return config;
}

std::string Tile8CollisionLabel(int tile8_id, absl::Span<const uint8_t> types) {
  // Same wording as the Tile16 workbench quadrant readout.
  if (tile8_id < 0 || tile8_id >= zelda3::kNumTileTypes) {
    return "unknown (Tile8 ID outside collision table)";
  }
  if (types.size() < static_cast<size_t>(zelda3::kNumTileTypes)) {
    return "unavailable for this map/layout";
  }
  return zelda3::TileTypeNames[types[tile8_id]];
}

namespace {}  // namespace

OverworldCanvasRenderer::OverworldCanvasRenderer(OverworldEditor* editor)
    : editor_(editor) {
  if (editor_) {
    editor_->ow_map_canvas_.SetShowBuiltinContextMenu(false);
    editor_->ow_map_canvas_.SetContextMenuOpenCallback(
        [this](const ImVec2& position) {
          return PrepareContextMenu(position);
        });
    editor_->split_left_canvas_.SetShowBuiltinContextMenu(false);
    editor_->split_left_canvas_.SetContextMenuOpenCallback(
        [this](const ImVec2& position) {
          return PrepareContextMenuForPane(position, 0);
        });
    editor_->split_right_canvas_.SetShowBuiltinContextMenu(false);
    editor_->split_right_canvas_.SetContextMenuOpenCallback(
        [this](const ImVec2& position) {
          return PrepareContextMenuForPane(position, 1);
        });
  }
}

// =============================================================================
// Main Canvas Drawing
// =============================================================================

void OverworldCanvasRenderer::DrawOverworldCanvas(bool show_tools) {
  if (!editor_) {
    return;
  }
  if (editor_->subscreen_workspace_) {
    editor_->DrawSubscreenWorkspace();
    return;
  }
  const bool lyra_preview = editor_->overworld_.is_lyra_preview();
  const bool lyra_writable = editor_->lyra_a0_terrain_writable();
  if (lyra_preview) {
    const auto layout = editor_->rom_->InspectLyraLayout();
    ImGui::Text("Lyra ROM rev%d: %d stored / %d active / %s", layout.revision,
                layout.capacity, layout.active_count,
                lyra_writable ? "A0 terrain Save As" : "read-only");
    ImGui::SameLine();
    ImGui::TextDisabled("Sprite lists and area overlays unavailable");
    int map_id = editor_->current_map_;
    ImGui::SetNextItemWidth(
        std::min(gui::ScaledPx(210.0f),
                 std::max(gui::ScaledPx(110.0f),
                          ImGui::GetContentRegionAvail().x * 0.40f)));
    if (ImGui::SliderInt("Inspect map", &map_id, 0x80, 0xBF, "0x%02X")) {
      editor_->JumpToMap(map_id);
    }
    ImGui::SameLine();
    ImGui::TextDisabled(
        layout.offline_only
            ? "Offline map data; gameplay requires an Oracle build"
            : "Runtime-declared map data; inspection only");
    if (lyra_writable) {
      ImGui::RadioButton("Walkable floor", &editor_->lyra_terrain_brush_,
                         0x2103);
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          "OverworldLyra/radio:WalkableFloor", "radio", ImGui::GetItemID());
      ImGui::SameLine();
      ImGui::RadioButton("Blocking border", &editor_->lyra_terrain_brush_,
                         0x20B2);
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          "OverworldLyra/radio:BlockingBorder", "radio", ImGui::GetItemID());
      ImGui::SameLine();
      ImGui::TextDisabled(
          "Click A0 terrain. Center entry/return cells stay walkable.");
    }
  }

  if (!show_tools && editor_->MinishActive()) {
    editor_->DrawMinishCanvas();
    return;
  }
  // Keep appearance edits beside the canvas, using the same undo/refresh path
  // as the full Map Properties panel.
  if (show_tools && !lyra_preview && editor_->rom_ != nullptr &&
      editor_->rom_->is_loaded() && editor_->overworld_.is_loaded() &&
      editor_->toolbar_) {
    SyncAnnotationTarget();
    editor_->toolbar_->shortcuts = editor_->dependencies_.shortcut_manager;
    editor_->toolbar_->Draw(
        editor_->current_world_, editor_->current_map_,
        editor_->current_map_lock_, editor_->current_mode,
        editor_->entity_edit_mode_, editor_->dependencies_.window_manager,
        editor_->rom_, &editor_->overworld_, editor_->dependencies_.project,
        editor_->game_state_, [this]() {
          if (editor_->sidebar_) {
            editor_->sidebar_->DrawQuickProperties(
                editor_->current_map_, editor_->current_map_lock_,
                editor_->dependencies_.project, /*compact=*/true);
          }
        });
    editor_->NormalizeCurrentSelectionState();
    if (editor_->MinishActive()) {
      editor_->DrawMinishCanvas();
      return;
    }
    DrawAnnotationControls();
    if (editor_->sidebar_ && editor_->sidebar_->tile16_source_pick_mode()) {
      ImGui::TextUnformatted(tr("Picking tile sources · painting off"));
      ImGui::SameLine();
      if (ImGui::SmallButton(tr("Stop picking")))
        editor_->sidebar_->SetTile16SourcePickMode(false);
    }
  }
  const OverworldCanvasLayout layout = editor_->GetCanvasLayout();
  const bool unified_layout = layout.IsUnified();
  const bool split_shows_special =
      layout.IsSplitView() &&
      editor_->split_view_.FindPaneForWorld(2).has_value();
  if (!lyra_preview &&
      (editor_->current_world_ == 2 || unified_layout || split_shows_special) &&
      !editor_->lyra_canvas_status_.ok()) {
    ImGui::TextWrapped("%s", editor_->lyra_canvas_status_.ToString().c_str());
  }

  if (!lyra_preview && layout.IsSplitView()) {
    player_overlap_.Deactivate();
    DrawSplitOverworldCanvas();
    editor_->DrawItemInsertPopup();
    editor_->DrawCatalogDropWindow();
    return;
  }

  if (!CanTogglePlayerOverlap()) {
    player_overlap_.Deactivate();
  }

  // ==========================================================================
  // PHASE 3: Modern BeginCanvas/EndCanvas Pattern
  // ==========================================================================
  // Menu actions are captured by PrepareContextMenu only when it opens.
  // Keep rendering an open menu even after entity hover changes. Paint modes
  // keep right-click for sampling; Shift+right-click opens the menu there
  // (PrepareContextMenu vetoes a plain right-click).
  if (!lyra_preview && !player_overlap_.active)
    editor_->SyncArtPlan();
  const bool show_context_menu = !lyra_preview && !editor_->PlanningArt();

  // Configure canvas frame options
  gui::CanvasFrameOptions frame_opts;
  frame_opts.canvas_size = layout.CanvasSize();
  // In Unified mode we draw aligned per-block grids so the 32px gutter and
  // empty south-east quadrant remain ungridded.
  frame_opts.draw_grid = !unified_layout && !player_overlap_.active;
  frame_opts.draw_context_menu = show_context_menu && !player_overlap_.active;
  frame_opts.draw_overlay = !player_overlap_.active;
  frame_opts.render_popups = !lyra_preview;
  frame_opts.use_child_window = false;  // CRITICAL: Canvas has own pan logic

  // Wrap in child window for scrollbars. The navigation manager owns all
  // scrolling (wheel, drag pan, zoom anchoring), so ImGui's own wheel scroll
  // is disabled on this child.
  DrawEventOverlayModeStrip();
  DrawPlayerOverlapModeStrip();
  gui::BeginNoPadding();
  if (editor_->canvas_nav_) {
    editor_->canvas_nav_->BeginCanvasViewport();
  }
  ImGui::BeginChild(ImGui::GetID(reinterpret_cast<void*>(intptr_t{7})),
                    ImGui::GetContentRegionAvail(), ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_AlwaysVerticalScrollbar |
                        ImGuiWindowFlags_AlwaysHorizontalScrollbar |
                        ImGuiWindowFlags_NoScrollWithMouse);

  // Keep canvas scroll at 0 - ImGui's child window handles all scrolling
  // The scrollbars scroll the child window which moves the entire canvas
  editor_->ow_map_canvas_.set_scrolling(ImVec2(0, 0));

  // Begin canvas frame - this handles DrawBackground + DrawContextMenu
  auto canvas_rt = gui::BeginCanvas(editor_->ow_map_canvas_, frame_opts);
  gui::EndNoPadding();

  if (editor_->canvas_nav_) {
    editor_->canvas_nav_->EndCanvasViewport(canvas_rt.hovered);
  }

  if (editor_->overworld_.is_loaded()) {
    // Draw the active world (Single) or the visible unified worlds.
    DrawOverworldMaps();
    if (player_overlap_.active && !lyra_preview) {
      DrawPlayerOverlap(canvas_rt, layout);
      gui::EndCanvas(editor_->ow_map_canvas_, canvas_rt, frame_opts);
      ImGui::EndChild();
      return;
    }
    if (lyra_preview) {
      editor_->status_ = editor_->CheckForCurrentMap();
      if (lyra_writable && canvas_rt.hovered &&
          ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const auto target = ResolveOverworldContextTarget(
            layout, editor_->current_world_, editor_->game_state_,
            ImGui::GetMousePos(), canvas_rt.canvas_p0, canvas_rt.scrolling,
            canvas_rt.scale, zelda3::kExpandedMapCount);
        if (target && target->map_id == 0xA0) {
          const int local_x =
              static_cast<int>(std::floor(target->world_position.x)) % 512 / 32;
          const int local_y =
              static_cast<int>(std::floor(target->world_position.y)) % 512 / 32;
          editor_->status_ = editor_->PaintLyraA0Terrain(
              target->map_id, local_x, local_y,
              static_cast<uint16_t>(editor_->lyra_terrain_brush_));
        }
      }
      if (unified_layout) {
        DrawUnifiedBlockChrome(canvas_rt, layout);
      }
      gui::EndCanvas(editor_->ow_map_canvas_, canvas_rt, frame_opts);
      ImGui::EndChild();
      return;
    }

    if (editor_->PlanningArt()) {
      editor_->DrawArtPlanCanvas(canvas_rt, layout, editor_->current_world_);
      if (unified_layout)
        DrawUnifiedBlockChrome(canvas_rt, layout);
      gui::EndCanvas(editor_->ow_map_canvas_, canvas_rt, frame_opts);
      ImGui::EndChild();
      editor_->DrawCatalogDropWindow();
      return;
    }

    // The lower four Special World rows are project terrain. Navigation uses
    // the same canvas, while these cells bypass the legacy ROM editing model.
    editor_->status_ = editor_->CheckForCurrentMap();
    gui::TileDragPayload tile_drop;
    if (gui::AcceptTileDrop(&tile_drop)) {
      editor_->RequestTile16Selection(tile_drop.tile_id);
      editor_->current_mode = EditingMode::DRAW_TILE;
      editor_->ow_map_canvas_.SetUsageMode(gui::CanvasUsage::kTilePainting);
    }
    // Catalog art: records the physical drop target and builds a read-only
    // review. Nothing is written until Place in the review window.
    editor_->AcceptCatalogArtDrop(canvas_rt, layout);
    const bool placing_project_entity =
        editor_->lyra_canvas_.entity_placement_active();
    if (placing_project_entity)
      annotation_tool_.Stop();
    // While the Annotate tool is on it owns the pointer: no tile painting,
    // entity edits or map selection. The editing mode is left as it was.
    const bool annotating = annotation_tool_.active();
    const bool draw_special_project_terrain =
        editor_->lyra_canvas_.loaded() &&
        ((unified_layout && layout.IsWorldVisible(2)) ||
         (!unified_layout && editor_->current_world_ == 2));
    if (draw_special_project_terrain) {
      const auto assets = editor_->lyra_canvas_.PrepareMapAssets(
          editor_->overworld_, editor_->game_state_);
      if (!assets.ok())
        editor_->status_ = assets;
      editor_->lyra_canvas_.DrawSpecialWorld(canvas_rt,
                                             layout.LyraTailOrigin());
      if (editor_->IsProjectTerrainMap(editor_->current_map_)) {
        const ImVec2 outline_origin = layout.MapOrigin(editor_->current_map_);
        editor_->ow_map_canvas_.DrawOutline(static_cast<int>(outline_origin.x),
                                            static_cast<int>(outline_origin.y),
                                            kOverworldMapSize,
                                            kOverworldMapSize);
      }
    }
    if (!draw_special_project_terrain) {
      editor_->lyra_canvas_.FinishStroke(editor_->undo_manager_);
    }
    DrawTile16PlacementHighlights();
    // Source pick mode (sidebar) owns left-click: it pins the inspector and
    // must never paint, so the tile tools are treated as inactive.
    const bool source_pick_mode =
        editor_->sidebar_ && editor_->sidebar_->tile16_source_pick_mode();
    const bool tile_tool = !placing_project_entity && !annotating &&
                           !source_pick_mode &&
                           (editor_->current_mode == EditingMode::DRAW_TILE ||
                            editor_->current_mode == EditingMode::FILL_TILE);
    if (!tile_tool && editor_->tile_painting_)
      editor_->tile_painting_->SuspendCanvasGestures();
    // Live proposal ghost: drawn under entities, only while the inbox is open.
    editor_->DrawLiveProposalGhost();
    editor_->DrawMapReview();
    editor_->DrawCatalogDropFootprint(canvas_rt, layout,
                                      editor_->current_world_);

    if (editor_->lyra_canvas_.loaded() && editor_->show_entities_) {
      editor_->lyra_canvas_.DrawEntities(canvas_rt, editor_->current_world_,
                                         editor_->game_state_, layout,
                                         editor_->entity_visibility());
      if (!annotating && !source_pick_mode) {
        editor_->lyra_canvas_.HandleEntityInput(
            canvas_rt, editor_->current_world_, editor_->overworld_,
            editor_->undo_manager_, layout, editor_->entity_visibility());
      }
    }
    // Draw all entities using the new CanvasRuntime-based methods
    if (editor_->entity_renderer_ && editor_->show_entities_) {
      editor_->entity_renderer_->set_entity_visibility(
          editor_->entity_visibility());
      const zelda3::GameEntity* selected_entity = editor_->dragged_entity_;
      if (!selected_entity && editor_->selected_item_identity().has_value()) {
        selected_entity = editor_->GetSelectedItem();
      }
      if (!selected_entity) {
        selected_entity = editor_->current_entity();
      }
      if (selected_entity && !editor_->IsEntityVisible(selected_entity)) {
        selected_entity = nullptr;
      }
      editor_->entity_renderer_->SetSelectedEntity(selected_entity);
      editor_->entity_renderer_->DrawAllEntities(
          canvas_rt, layout, editor_->current_world_, editor_->game_state_);
      FilterHoveredEntityByMode();
      DrawEntityHoverTooltip();
    } else if (editor_->entity_renderer_) {
      // Hidden entities can't be hovered, dragged or right-clicked.
      editor_->entity_renderer_->SetSelectedEntity(nullptr);
      editor_->entity_renderer_->ResetHoveredEntity();
      editor_->entity_renderer_->ClearDoorOverlayDrag();
    }

    // Draw toggleable overworld collision, record413, seam & entrance overlay.
    if (editor_->collision_overlay_ && editor_->collision_overlay_->visible()) {
      editor_->collision_overlay_->Draw(
          canvas_rt, layout, editor_->current_world_, editor_->current_map_,
          editor_->overworld_, editor_->rom_);
    }
    if (editor_->diagnostics_overlay_ &&
        editor_->diagnostics_overlay_->visible()) {
      editor_->diagnostics_overlay_->Draw(
          canvas_rt, layout, editor_->current_world_, editor_->current_map_,
          editor_->overworld_, editor_->rom_);
    }

    // Draw toggleable overworld flight-path overlay and handle direct drags.
    bool flight_path_consumed_input = false;
    if (editor_->flight_path_overlay_ &&
        editor_->flight_path_overlay_->visible()) {
      editor_->flight_path_overlay_->SyncWithProject(
          editor_->dependencies_.project);
      const bool allow_flight_drag = !source_pick_mode &&
                                     !placing_project_entity &&
                                     !editor_->is_dragging_entity_;
      flight_path_consumed_input =
          editor_->flight_path_overlay_->DrawAndInteract(
              canvas_rt, layout, editor_->current_world_, editor_->overworld_,
              allow_flight_drag);
    }

    // Area subscreen layers and event overlays are composited per map in
    // DrawOverworldMaps().

    // Always refresh hover preview: when the canvas is not hovered this clears
    // hovered_map_ so the status bar falls back to the selected map.
    if (canvas_rt.hovered && !annotating && !source_pick_mode) {
      editor_->HandleMapInteraction();
    }

    // Annotation marks draw above the maps and entities.
    DrawAnnotationLayer(canvas_rt, layout);

    if (tile_tool && !flight_path_consumed_input) {
      editor_->CheckForOverworldEdits();
    }

    if (placing_project_entity) {
      if (editor_->is_dragging_entity_) {
        AbortStuckEntityDrag();
      }
      gui::EndCanvas(editor_->ow_map_canvas_, canvas_rt, frame_opts);
      ImGui::EndChild();
      return;
    }
    // --- BEGIN ENTITY DRAG/DROP LOGIC ---
    if (editor_->is_dragging_entity_ &&
        (annotating || editor_->current_mode != EditingMode::MOUSE)) {
      AbortStuckEntityDrag();
    }
    if (!source_pick_mode && !annotating && !flight_path_consumed_input) {
      (void)HandleEntityDragInteraction(
          canvas_rt, layout, editor_->current_world_, unified_layout);
    }
    if (editor_->is_dragging_entity_ &&
        (!ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
         editor_->current_mode != EditingMode::MOUSE || annotating ||
         flight_path_consumed_input)) {
      AbortStuckEntityDrag();
    }
    // --- END ENTITY DRAG/DROP LOGIC ---
  }

  if (unified_layout) {
    DrawUnifiedBlockChrome(canvas_rt, layout);
  }

  // End canvas frame - draws grid/overlay based on frame_opts
  gui::EndCanvas(editor_->ow_map_canvas_, canvas_rt, frame_opts);
  ImGui::EndChild();
  editor_->DrawItemInsertPopup();
  editor_->DrawCatalogDropWindow();
}

bool OverworldCanvasRenderer::CanTogglePlayerOverlap() const {
  if (!editor_ || !editor_->overworld_.is_loaded() ||
      editor_->overworld_.is_lyra_preview()) {
    return false;
  }
  if (editor_->GetCanvasLayout().IsSplitView()) {
    return false;
  }
  return !annotation_tool_.active() && !editor_->is_dragging_entity_ &&
         !editor_->lyra_canvas_.entity_placement_active() &&
         !editor_->event_overlay_edit_mode_;
}

void OverworldCanvasRenderer::SetPlayerOverlapEnabled(bool enabled) {
  if (!enabled || !CanTogglePlayerOverlap()) {
    player_overlap_.Deactivate();
    return;
  }
  if (!player_overlap_.active) {
    player_overlap_.active = true;
    player_overlap_.ResetProbe();
  }
}

void OverworldCanvasRenderer::DrawPlayerOverlapModeStrip() {
  if (!player_overlap_.active) {
    return;
  }
  gui::IdScope strip_scope("OverworldOverlap");
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(gui::GetInfoColor(), "%s", tr("Player Overlap"));
  ImGui::SameLine();
  ImGui::Checkbox(tr("Minish"), &player_overlap_.minish);
  ImGui::SameLine();
  ImGui::Checkbox(tr("Tint covered pixels"), &player_overlap_.tint_covered);
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Done##PlayerOverlapDone"))) {
    SetPlayerOverlapEnabled(false);
    return;
  }
  ImGui::TextDisabled(
      "Hover to move. Click to pin. Shift-click to set or clear a "
      "reference tile. Terrain only.");
}

void OverworldCanvasRenderer::DrawPlayerOverlap(
    const gui::CanvasRuntime& canvas, const OverworldCanvasLayout& layout) {
  namespace probe = zelda3::overlap;
  auto& ow = editor_->overworld_;
  if (canvas.hovered) {
    const auto target = ResolveOverworldContextTarget(
        layout, editor_->current_world_, editor_->game_state_,
        ImGui::GetMousePos(), canvas.canvas_p0, canvas.scrolling, canvas.scale,
        ow.materialized_map_count());
    const bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const bool mark = clicked && ImGui::GetIO().KeyShift;
    if (clicked && target) {
      if (mark) {
        const auto* map = ow.overworld_map(target->map_id);
        if (!map)
          return;
        const auto origin =
            OverworldCanvasLayout::SingleMapOrigin(map->parent());
        const int tx =
            static_cast<int>(target->world_position.x - origin.x) / 16;
        const int ty =
            static_cast<int>(target->world_position.y - origin.y) / 16;
        const bool same = player_overlap_.anchor_parent == map->parent() &&
                          player_overlap_.anchor_tile_x == tx &&
                          player_overlap_.anchor_tile_y == ty;
        player_overlap_.anchor_parent = same ? -1 : map->parent();
        player_overlap_.anchor_tile_x = tx;
        player_overlap_.anchor_tile_y = ty;
      } else {
        player_overlap_.pinned = !player_overlap_.pinned;
      }
    }
    if (!player_overlap_.pinned || (clicked && !mark)) {
      player_overlap_.map_id = target ? target->map_id : -1;
      if (target) {
        const auto* map = ow.overworld_map(player_overlap_.map_id);
        if (!map)
          return;
        const auto parent_origin =
            OverworldCanvasLayout::SingleMapOrigin(map->parent());
        player_overlap_.x =
            static_cast<int>(target->world_position.x - parent_origin.x);
        player_overlap_.y =
            static_cast<int>(target->world_position.y - parent_origin.y);
      }
    }
  }
  if (player_overlap_.map_id < 0 ||
      (!layout.IsUnified() &&
       player_overlap_.map_id / 64 != editor_->current_world_))
    return;
  auto* draw = canvas.draw_list;
  if (!draw)
    return;
  const ImVec2 corner = ImGui::GetWindowPos();
  auto label = [&](const std::string& text, float feet_y) {
    const auto size = ImGui::CalcTextSize(text.c_str());
    const float y = feet_y < corner.y + size.y + 60
                        ? corner.y + ImGui::GetWindowHeight() - size.y - 34
                        : corner.y + 12;
    draw->AddRectFilled({corner.x + 9, y - 5},
                        {corner.x + 25 + size.x, y + size.y + 5},
                        ImGui::GetColorU32(ImGuiCol_PopupBg), 4);
    draw->AddText({corner.x + 17, y}, ImGui::GetColorU32(ImGuiCol_Text),
                  text.c_str());
  };
  if (editor_->IsProjectTerrainMap(player_overlap_.map_id)) {
    label("Project terrain requires a materialized map.", corner.y);
    return;
  }
  auto report = probe::Inspect(
      ow, player_overlap_.map_id, player_overlap_.x, player_overlap_.y,
      player_overlap_.minish ? probe::Form::kMinish : probe::Form::kLink);
  if (!report.ok()) {
    label(report.status().ToString(), corner.y);
    return;
  }
  const auto origin = layout.MapOrigin(report->parent);
  const float z = canvas.scale;
  const ImVec2 base(canvas.canvas_p0.x + canvas.scrolling.x + origin.x * z,
                    canvas.canvas_p0.y + canvas.scrolling.y + origin.y * z);
  std::string anchor_label;
  // Diagnostic pixels must match the CLI comparison for every editor theme.
  auto probe_color = [](const std::array<uint8_t, 3>& rgb) -> ImU32 {
    return ImColor(rgb[0], rgb[1], rgb[2]);
  };
  if (player_overlap_.anchor_parent == report->parent) {
    const auto marker = probe::MeasureAnchor(
        *report, player_overlap_.x, player_overlap_.y,
        player_overlap_.anchor_tile_x, player_overlap_.anchor_tile_y);
    if (marker.ok()) {
      const ImVec2 start(base.x + marker->tile_x * 16 * z,
                         base.y + marker->tile_y * 16 * z);
      draw->AddRect(start, {start.x + 16 * z, start.y + 16 * z},
                    probe_color(probe::kAnchorColor));
      anchor_label = absl::StrFormat(
          "\nReference (%d,%d)   From feet (%+d,%+d) tiles   %d px to center",
          marker->tile_x, marker->tile_y, marker->dx, marker->dy,
          marker->pixels);
    }
  }
  for (const auto& px : report->pixels) {
    if (!player_overlap_.tint_covered && px.ink == probe::Ink::kCovered)
      continue;
    const auto color = probe::Color(px.ink);
    const ImVec2 at(base.x + px.x * z, base.y + px.y * z);
    const bool foot =
        px.ink != probe::Ink::kBody && px.ink != probe::Ink::kCovered;
    const float pad = foot ? 1.5f : 0.f;
    if (foot)
      draw->AddRectFilled({at.x - pad - 1, at.y - pad - 1},
                          {at.x + z + pad + 1, at.y + z + pad + 1},
                          IM_COL32_BLACK);
    draw->AddRectFilled({at.x - pad, at.y - pad},
                        {at.x + z + pad, at.y + z + pad}, probe_color(color));
  }
  std::string text = absl::StrFormat(
      "%s  $%02X (%d, %d)   BG %s   %s\n"
      "Covered %d px   Off edge %d px   Feet %d blocked, %d unknown",
      player_overlap_.minish ? "Minish" : "Link", report->screen,
      player_overlap_.x, player_overlap_.y,
      report->backdrop < 0 ? "?" : absl::StrFormat("$%04X", report->backdrop),
      player_overlap_.pinned ? "Pinned" : "Following", report->covered,
      report->clipped, report->blocked, report->unknown);
  const auto& coverage = report->coverage;
  text += absl::StrFormat(
      "\nTerrain (open / blocked / unknown)   Body %d / %d / %d   Covered %d / "
      "%d / %d"
      "\nCovered BG matches %d   On open ground %d   Unknown color %d",
      coverage.body_open, coverage.body_blocked, coverage.body_unknown,
      coverage.covered_open, coverage.covered_blocked, coverage.covered_unknown,
      coverage.backdrop_matches, coverage.open_backdrop_matches,
      coverage.unresolved_colors);
  const auto source = std::max_element(
      report->sources.begin(), report->sources.end(),
      [](const auto& a, const auto& b) { return a.covered < b.covered; });
  if (source != report->sources.end()) {
    text += absl::StrFormat("\n%s  Tile16 $%03X   Tile8 $%03X   Palette %d",
                            source->covered ? "Most cover" : "Head",
                            source->tile16, source->tile8, source->palette);
    if (source->sheet >= 0)
      text += absl::StrFormat("   Sheet $%02X", source->sheet);
    else
      text += absl::StrFormat("   %s", source->graphics_source);
    text += absl::StrFormat("\nTile16 on $%02X   %d placements%s",
                            source->screen, source->page_uses,
                            source->page_override ? "   Page override" : "");
  }
  text += "\nFoot types";
  for (const auto& s : report->sources)
    if (s.probes)
      text += s.terrain < 0 ? "  ?" : absl::StrFormat("  $%02X", s.terrain);
  text += "    Green open   Red blocked   White unknown";
  label(text + anchor_label, base.y + player_overlap_.y * z);
}

void OverworldCanvasRenderer::AbortStuckEntityDrag() {
  if (!editor_) {
    CancelEntityDrag();
    return;
  }
  if (editor_->dragged_entity_) {
    if (editor_->drag_item_snapshot_) {
      const auto& before = *editor_->drag_item_snapshot_;
      auto& rows = *editor_->overworld_.mutable_all_items();
      if (before.selected_row && rows.size() == before.items.size() &&
          *before.selected_row < rows.size() &&
          &rows[*before.selected_row] == editor_->dragged_entity_) {
        auto& item = rows[*before.selected_row];
        item = before.items[*before.selected_row];
        editor_->SetCurrentEntity(&item);
      }
    } else if (entity_drag_entrance_ &&
               editor_->dragged_entity_->entity_type_ ==
                   zelda3::GameEntity::EntityType::kEntrance) {
      *static_cast<zelda3::OverworldEntrance*>(editor_->dragged_entity_) =
          *entity_drag_entrance_;
    } else if (entity_drag_exit_ && editor_->dragged_entity_->entity_type_ ==
                                        zelda3::GameEntity::EntityType::kExit) {
      *static_cast<zelda3::OverworldExit*>(editor_->dragged_entity_) =
          *entity_drag_exit_;
    } else if (entity_drag_origin_) {
      editor_->dragged_entity_->set_x(static_cast<int>(entity_drag_origin_->x));
      editor_->dragged_entity_->set_y(static_cast<int>(entity_drag_origin_->y));
    }
  }
  editor_->drag_item_snapshot_.reset();
  editor_->is_dragging_entity_ = false;
  editor_->dragged_entity_ = nullptr;
  editor_->dragged_entity_free_movement_ = false;
  CancelEntityDrag();
}

void OverworldCanvasRenderer::InvalidateOverlayLayers() {
  for (auto& [map_index, layer] : overlay_layers_) {
    (void)map_index;
    gfx::Arena::Get().RetireBitmap(layer.bitmap);
  }
  overlay_layers_.clear();
}

void OverworldCanvasRenderer::InvalidateEventOverlayLayers() {
  for (auto& [map_index, layer] : event_overlay_layers_) {
    (void)map_index;
    gfx::Arena::Get().RetireBitmap(layer.bitmap);
  }
  event_overlay_layers_.clear();
}

void OverworldCanvasRenderer::DrawEventOverlayModeStrip() {
  if (!editor_ || !editor_->event_overlay_edit_mode_) {
    return;
  }
  const int owner_id =
      editor_->ResolveEventOverlayOwnerMap(editor_->current_map_);
  const auto* owner_map =
      (owner_id >= 0 && owner_id < zelda3::kNumOverworldMaps)
          ? editor_->overworld_.overworld_map(owner_id)
          : nullptr;
  const size_t tile_count = owner_map ? owner_map->event_overlay().size() : 0;

  gui::IdScope strip_scope("EventOverlayModeStrip");
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(gui::GetInfoColor(), "Event Overlay · Map $%02X · %zu %s",
                     owner_id, tile_count, tile_count == 1 ? "tile" : "tiles");
  ImGui::SameLine();
  if (gui::ToggleButton(tr("Draw##EvOvDraw"),
                        !editor_->event_overlay_erase_tool_)) {
    editor_->set_event_overlay_erase_tool(false);
  }
  ImGui::SameLine();
  if (gui::ToggleButton(tr("Erase##EvOvErase"),
                        editor_->event_overlay_erase_tool_)) {
    editor_->set_event_overlay_erase_tool(true);
  }
  ImGui::SameLine();
  {
    gui::DisabledScope empty_guard(tile_count == 0);
    if (ImGui::SmallButton(tr("Clear##EvOvClear"))) {
      editor_->ClearEventOverlayForMap(owner_id);
    }
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Done##EvOvDone"))) {
    editor_->SetEventOverlayEditMode(false);
  }
}

bool OverworldCanvasRenderer::HandleEntityDragInteraction(
    const gui::CanvasRuntime& canvas_rt, const OverworldCanvasLayout& layout,
    int active_world, bool unified_layout) {
  if (editor_->current_mode != EditingMode::MOUSE || !editor_->show_entities_) {
    if (editor_->is_dragging_entity_) {
      AbortStuckEntityDrag();
    }
    return false;
  }
  if (editor_->is_dragging_entity_ && editor_->dragged_entity_ &&
      !editor_->IsEntityVisible(editor_->dragged_entity_)) {
    AbortStuckEntityDrag();
    return false;
  }
  if (editor_->TryPlaceArmedItem()) {
    // The click placed the item chosen from Insert Item.
    return false;
  }
  if (!editor_->entity_renderer_) {
    return false;
  }
  auto hovered_entity = editor_->entity_renderer_->hovered_entity();
  if (hovered_entity && !editor_->IsEntityVisible(hovered_entity)) {
    hovered_entity = nullptr;
  }

  if (hovered_entity && !editor_->is_dragging_entity_ &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    // Plain select is a read: always update selection, even if a sprite
    // cannot be dragged.
    editor_->SetCurrentEntity(hovered_entity);
    if (hovered_entity->entity_type_ == zelda3::GameEntity::EntityType::kItem) {
      editor_->SelectItemByIdentity(
          *static_cast<zelda3::OverworldItem*>(hovered_entity));
    } else if (auto* workbench = editor_->GetWorkbench()) {
      workbench->SetActiveEntity(hovered_entity);
    }
    if (hovered_entity->entity_type_ ==
        zelda3::GameEntity::EntityType::kSprite) {
      auto* sprite = static_cast<zelda3::Sprite*>(hovered_entity);
      if (!editor_->ValidateSpriteEdit(sprite, *sprite).ok())
        hovered_entity = nullptr;
    }
  }

  // 1. Initiate drag
  if (!editor_->is_dragging_entity_ && hovered_entity &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    editor_->dragged_entity_ = hovered_entity;
    entity_drag_origin_ = ImVec2(hovered_entity->x_, hovered_entity->y_);
    entity_drag_position_ = entity_drag_origin_;
    entity_drag_world_ =
        OverworldCanvasLayout::ClampedWorldForMap(EntityMapId(*hovered_entity));
    entity_drag_moved_ = false;
    editor_->is_dragging_entity_ = true;
    editor_->drag_item_snapshot_.reset();
    entity_drag_entrance_.reset();
    entity_drag_exit_.reset();
    if (hovered_entity->entity_type_ == zelda3::GameEntity::EntityType::kItem) {
      // Items have snapshot undo; capture before the drag moves it.
      editor_->drag_item_snapshot_ = editor_->CaptureItemUndoSnapshot();
    } else if (hovered_entity->entity_type_ ==
               zelda3::GameEntity::EntityType::kEntrance) {
      entity_drag_entrance_ =
          *static_cast<zelda3::OverworldEntrance*>(hovered_entity);
    } else if (hovered_entity->entity_type_ ==
               zelda3::GameEntity::EntityType::kExit) {
      entity_drag_exit_ = *static_cast<zelda3::OverworldExit*>(hovered_entity);
    }
    if (editor_->dragged_entity_->entity_type_ ==
        zelda3::GameEntity::EntityType::kExit) {
      editor_->dragged_entity_free_movement_ = true;
    }
  }

  // 2. Update drag
  if (editor_->is_dragging_entity_ && editor_->dragged_entity_ &&
      ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
    entity_drag_moved_ = true;
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImVec2 mouse_delta = ImGui::GetIO().MouseDelta;
    float scale = canvas_rt.scale;
    if (scale > 0.0f) {
      if (editor_->dragged_entity_->entity_type_ ==
              zelda3::GameEntity::EntityType::kSprite &&
          entity_drag_position_) {
        entity_drag_position_->x += mouse_delta.x / scale;
        entity_drag_position_->y += mouse_delta.y / scale;
        ImVec2 candidate = *entity_drag_position_;
        if (unified_layout) {
          candidate = ClampUnifiedEntityLocalPos(
              editor_->overworld_, *editor_->dragged_entity_,
              entity_drag_world_, editor_->DisplayedMapCount(), candidate, 16);
        }
        auto* sprite = static_cast<zelda3::Sprite*>(editor_->dragged_entity_);
        auto draft = *sprite;
        draft.set_x(static_cast<int>(candidate.x / 16) * 16);
        draft.set_y(static_cast<int>(candidate.y / 16) * 16);
        if ((draft.x() != sprite->x() || draft.y() != sprite->y()) &&
            editor_->ValidateSpriteEdit(sprite, draft).ok())
          *sprite = std::move(draft);
      } else {
        editor_->dragged_entity_->x_ += mouse_delta.x / scale;
        editor_->dragged_entity_->y_ += mouse_delta.y / scale;
        if (unified_layout) {
          const int grid_size = editor_->dragged_entity_free_movement_ ? 8 : 16;
          const ImVec2 clamped = ClampUnifiedEntityLocalPos(
              editor_->overworld_, *editor_->dragged_entity_,
              entity_drag_world_, editor_->DisplayedMapCount(),
              ImVec2(static_cast<float>(editor_->dragged_entity_->x_),
                     static_cast<float>(editor_->dragged_entity_->y_)),
              grid_size);
          editor_->dragged_entity_->x_ = static_cast<int>(clamped.x);
          editor_->dragged_entity_->y_ = static_cast<int>(clamped.y);
        }
      }
    }
  }

  // 3. End drag
  if (editor_->is_dragging_entity_ &&
      ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    if (editor_->dragged_entity_ && entity_drag_moved_) {
      float end_scale = canvas_rt.scale > 0.0f ? canvas_rt.scale : 1.0f;
      if (editor_->dragged_entity_->entity_type_ ==
              zelda3::GameEntity::EntityType::kSprite &&
          entity_drag_origin_) {
        auto* sprite = static_cast<zelda3::Sprite*>(editor_->dragged_entity_);
        auto draft = *sprite;
        if (unified_layout) {
          const ImVec2 block_origin = layout.BlockOrigin(entity_drag_world_);
          const ImGuiIO& io = ImGui::GetIO();
          const ImVec2 raw_local(
              (io.MousePos.x - canvas_rt.canvas_p0.x - canvas_rt.scrolling.x) /
                      end_scale -
                  block_origin.x,
              (io.MousePos.y - canvas_rt.canvas_p0.y - canvas_rt.scrolling.y) /
                      end_scale -
                  block_origin.y);
          const ImVec2 clamped = ClampUnifiedEntityLocalPos(
              editor_->overworld_, *sprite, entity_drag_world_,
              editor_->DisplayedMapCount(), raw_local, 16);
          draft.set_x(static_cast<int>(clamped.x) / 16 * 16);
          draft.set_y(static_cast<int>(clamped.y) / 16 * 16);
        } else {
          MoveEntityOnGrid(&draft, canvas_rt.canvas_p0, canvas_rt.scrolling,
                           false, end_scale);
        }
        // Restore the preview origin, then commit one checked Undo action.
        sprite->set_x(static_cast<int>(entity_drag_origin_->x));
        sprite->set_y(static_cast<int>(entity_drag_origin_->y));
        editor_->status_.Update(editor_->ApplySpriteEdit(sprite, draft));
      } else {
        if (unified_layout) {
          const ImVec2 block_origin = layout.BlockOrigin(entity_drag_world_);
          const ImGuiIO& io = ImGui::GetIO();
          const int grid_size = editor_->dragged_entity_free_movement_ ? 8 : 16;
          const ImVec2 raw_local(
              (io.MousePos.x - canvas_rt.canvas_p0.x - canvas_rt.scrolling.x) /
                      end_scale -
                  block_origin.x,
              (io.MousePos.y - canvas_rt.canvas_p0.y - canvas_rt.scrolling.y) /
                      end_scale -
                  block_origin.y);
          const ImVec2 clamped = ClampUnifiedEntityLocalPos(
              editor_->overworld_, *editor_->dragged_entity_,
              entity_drag_world_, editor_->DisplayedMapCount(), raw_local,
              grid_size);
          editor_->dragged_entity_->set_x(static_cast<int>(clamped.x) /
                                          grid_size * grid_size);
          editor_->dragged_entity_->set_y(static_cast<int>(clamped.y) /
                                          grid_size * grid_size);
        } else {
          MoveEntityOnGrid(editor_->dragged_entity_, canvas_rt.canvas_p0,
                           canvas_rt.scrolling,
                           editor_->dragged_entity_free_movement_, end_scale);
        }
        const int world_for_entity =
            unified_layout ? entity_drag_world_ : active_world;
        // Pass overworld context for proper area size and parent resolution
        int target_map = OverworldCanvasLayout::MapIdFromLocal(
            world_for_entity, editor_->dragged_entity_->x_ / 512,
            editor_->dragged_entity_->y_ / 512);
        if (target_map >= 0 && target_map < editor_->DisplayedMapCount()) {
          if (const auto* map = editor_->overworld_.overworld_map(target_map);
              map != nullptr && map->parent() != 0xFF &&
              editor_->overworld_.overworld_map(map->parent()) != nullptr) {
            target_map = map->parent();
          }
          editor_->dragged_entity_->UpdateMapProperties(target_map,
                                                        &editor_->overworld_);
        } else {
          editor_->dragged_entity_->UpdateMapProperties(
              EntityMapId(*editor_->dragged_entity_), &editor_->overworld_);
        }
        bool endpoint_drag = false;
        if (entity_drag_entrance_ &&
            editor_->dragged_entity_->entity_type_ ==
                zelda3::GameEntity::EntityType::kEntrance) {
          auto* entrance =
              static_cast<zelda3::OverworldEntrance*>(editor_->dragged_entity_);
          const auto after = *entrance;
          *entrance = *entity_drag_entrance_;
          editor_->status_.Update(editor_->ApplyEntranceEdit(entrance, after));
          endpoint_drag = true;
        } else if (entity_drag_exit_ &&
                   editor_->dragged_entity_->entity_type_ ==
                       zelda3::GameEntity::EntityType::kExit) {
          auto* exit =
              static_cast<zelda3::OverworldExit*>(editor_->dragged_entity_);
          const auto after = *exit;
          *exit = *entity_drag_exit_;
          editor_->status_.Update(editor_->ApplyExitEdit(exit, after));
          endpoint_drag = true;
        } else if (editor_->drag_item_snapshot_) {
          // UpdateMapProperties changed the item's identity. Capture the
          // moved row, including its new parent and game coordinates.
          editor_->SetCurrentEntity(editor_->dragged_entity_);
          // No-op if the item ended where it started.
          editor_->PushItemUndoAction(std::move(*editor_->drag_item_snapshot_),
                                      "Move overworld item");
        }
        // Entrance and exit release goes through Apply*Edit, which records
        // one Undo step and marks the ROM dirty only when the row changes.
        if (!endpoint_drag && editor_->rom_)
          editor_->rom_->set_dirty(true);
      }
    }
    editor_->drag_item_snapshot_.reset();
    editor_->is_dragging_entity_ = false;
    editor_->dragged_entity_ = nullptr;
    editor_->dragged_entity_free_movement_ = false;
    CancelEntityDrag();
  }
  return editor_->is_dragging_entity_;
}

void OverworldCanvasRenderer::DrawSplitOverworldCanvas() {
  if (!editor_) {
    return;
  }
  editor_->SyncSplitCanvasSettings();
  editor_->SyncArtPlan();
  DrawEventOverlayModeStrip();

  const auto& split_view = editor_->split_view();
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  constexpr float kSplitterWidth = 6.0f;
  constexpr float kMinPaneWidth = 180.0f;
  const float avail_w = std::max(1.0f, avail.x);
  const float avail_h = std::max(120.0f, avail.y);
  const float usable_w = std::max(2.0f, avail_w - kSplitterWidth);
  float left_w = std::floor(usable_w * split_view.split_ratio());
  if (usable_w >= kMinPaneWidth * 2.0f) {
    left_w = std::clamp(left_w, kMinPaneWidth, usable_w - kMinPaneWidth);
  } else {
    left_w = std::floor(usable_w * 0.5f);
  }
  const float right_w = std::max(1.0f, usable_w - left_w);

  zelda3::GameEntity* left_hovered = nullptr;
  bool left_has_hover = false;
  zelda3::GameEntity* right_hovered = nullptr;
  bool right_has_hover = false;

  DrawSplitPane(0, ImVec2(left_w, avail_h), &left_has_hover, &left_hovered);
  const auto left_hits = editor_->entity_renderer_
                             ? editor_->entity_renderer_->hover_hits()
                             : std::vector<zelda3::GameEntity*>{};

  ImGui::SameLine(0.0f, 0.0f);
  const ImVec2 splitter_pos = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##OwSplitSplitter", ImVec2(kSplitterWidth, avail_h));
  gui::WidgetIdRegistry::Instance().RegisterWidget(
      "OverworldSplitView/splitter:Main", "splitter", ImGui::GetItemID());
  const bool splitter_hovered = ImGui::IsItemHovered();
  const bool splitter_active = ImGui::IsItemActive();
  if (splitter_hovered || splitter_active) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
  }
  if (splitter_active && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
    const float delta = ImGui::GetIO().MouseDelta.x;
    if (delta != 0.0f && usable_w > 0.0f) {
      editor_->mutable_split_view().SetSplitRatio((left_w + delta) / usable_w);
    }
  }
  if (splitter_hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    editor_->mutable_split_view().SetSplitRatio(kDefaultSplitViewRatio);
  }
  if (splitter_hovered) {
    ImGui::SetTooltip("Drag to resize panes (double-click to reset 50/50)");
  }
  {
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const ImU32 bar_col =
        ImGui::GetColorU32(splitter_active    ? ImGuiCol_SeparatorActive
                           : splitter_hovered ? ImGuiCol_SeparatorHovered
                                              : ImGuiCol_Separator);
    const float mid_x = std::floor(splitter_pos.x + kSplitterWidth * 0.5f);
    draw_list->AddLine(ImVec2(mid_x, splitter_pos.y + 4.0f),
                       ImVec2(mid_x, splitter_pos.y + avail_h - 4.0f), bar_col,
                       splitter_hovered || splitter_active ? 3.0f : 1.5f);
  }

  ImGui::SameLine(0.0f, 0.0f);
  DrawSplitPane(1, ImVec2(right_w, avail_h), &right_has_hover, &right_hovered);

  // Restore shared editor selection and overlay targets to the active pane.
  const auto active_pane = editor_->split_view_.active_pane();
  const size_t active_idx = active_pane == OverworldSplitPane::kLeft ? 0u : 1u;
  const auto& active_state = editor_->split_view_.pane(active_pane);
  editor_->current_world_ = active_state.world;
  editor_->current_map_ = active_state.map_id;
  editor_->current_parent_ = editor_->split_pane_parents_[active_idx];
  if (editor_->overworld_.is_loaded() &&
      !editor_->IsProjectTerrainMap(editor_->current_map_)) {
    editor_->overworld_.set_current_world(editor_->current_world_);
    editor_->overworld_.set_current_map(editor_->current_map_);
  }
  if (editor_->tile_painting_) {
    editor_->tile_painting_->SetTargetContext(
        &editor_->split_pane_canvas(active_pane),
        &editor_->mutable_split_view().mutable_pane(active_pane).world,
        &editor_->mutable_split_view().mutable_pane(active_pane).map_id,
        /*transfer_selection=*/false);
  }
  if (editor_->entity_renderer_) {
    editor_->entity_renderer_->SetCanvas(
        &editor_->split_pane_canvas(active_pane));
    if (editor_->split_right_canvas_.IsMouseHovering() && right_has_hover) {
      editor_->entity_renderer_->SetHoveredEntity(right_hovered);
    } else if (editor_->split_left_canvas_.IsMouseHovering() &&
               left_has_hover) {
      editor_->entity_renderer_->RestoreHits(left_hits);
      editor_->entity_renderer_->SetHoveredEntity(left_hovered);
    } else {
      editor_->entity_renderer_->ResetHoveredEntity();
    }
  }
  if (editor_->split_left_canvas_.IsMouseHovering()) {
    editor_->hovered_map_ =
        editor_->split_pane_hovered_map(OverworldSplitPane::kLeft);
  } else if (editor_->split_right_canvas_.IsMouseHovering()) {
    editor_->hovered_map_ =
        editor_->split_pane_hovered_map(OverworldSplitPane::kRight);
  } else {
    editor_->hovered_map_ = -1;
  }
  if (editor_->is_dragging_entity_ &&
      (editor_->current_mode != EditingMode::MOUSE ||
       annotation_tool_.active() ||
       !ImGui::IsMouseDown(ImGuiMouseButton_Left))) {
    AbortStuckEntityDrag();
  }
  if (!editor_->is_dragging_entity_) {
    split_entity_drag_pane_.reset();
  }
  if (editor_->tile_painting_ && !editor_->tile_painting_->HasActiveGesture() &&
      !ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
      !ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
    split_tile_gesture_pane_.reset();
  }
}

void OverworldCanvasRenderer::DrawSplitPane(
    int pane_index, const ImVec2& pane_size, bool* out_hovered_entity_valid,
    zelda3::GameEntity** out_hovered_entity) {
  if (out_hovered_entity_valid) {
    *out_hovered_entity_valid = false;
  }
  if (out_hovered_entity) {
    *out_hovered_entity = nullptr;
  }
  if (!editor_) {
    return;
  }

  const auto pane =
      pane_index == 0 ? OverworldSplitPane::kLeft : OverworldSplitPane::kRight;
  const size_t idx = static_cast<size_t>(pane_index);
  auto& pane_canvas = editor_->split_pane_canvas(pane);
  auto* pane_nav = editor_->split_pane_nav(pane);
  auto& pane_state = editor_->mutable_split_view().mutable_pane(pane);
  const bool is_active = editor_->split_view_.active_pane() == pane;
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 active_col = theme.agent.status_active;

  gui::IdScope pane_id(pane_index);
  gui::StyleVarGuard border_var(ImGuiStyleVar_ChildBorderSize,
                                is_active ? 2.0f : 1.0f);
  gui::StyleColorGuard border_col(
      ImGuiCol_Border,
      is_active ? active_col : ImGui::GetStyleColorVec4(ImGuiCol_Border));
  const char* child_id =
      pane == OverworldSplitPane::kLeft ? "##OwSplitLeft" : "##OwSplitRight";

  if (ImGui::BeginChild(
          child_id, pane_size, ImGuiChildFlags_Borders,
          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
    // Minimal 1-line pane title strip (active dot + world selector + map + zoom).
    {
      gui::StyleVarGuard strip_vars({
          {ImGuiStyleVar_FramePadding, ImVec2(4.0f, 2.0f)},
          {ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 4.0f)},
      });

      ImGui::AlignTextToFramePadding();
      if (is_active) {
        ImGui::TextColored(active_col, "%s", ICON_MD_RADIO_BUTTON_CHECKED);
      } else {
        ImGui::TextDisabled("%s", ICON_MD_RADIO_BUTTON_UNCHECKED);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", is_active ? "Active split pane"
                                          : "Click to focus this split pane");
      }
      if (ImGui::IsItemHovered() &&
          ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        editor_->ActivateSplitPane(pane);
      }

      static constexpr const char* kWorldDisplayNames[3] = {
          "Light World",
          "Dark World",
          "Special World",
      };
      static constexpr const char* kWorldMenuFull[3] = {
          "Light World ($00-$3F)",
          "Dark World ($40-$7F)",
          "Special World ($80+)",
      };
      const int displayed_count = editor_->DisplayedMapCount();
      const int cur_world =
          std::clamp(pane_state.world, 0, kOverworldWorldCount - 1);
      ImGui::SameLine();
      ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x,
                                       ImGui::GetFontSize() * 7.0f));
      if (ImGui::BeginCombo("##PaneWorld", kWorldDisplayNames[cur_world])) {
        for (int w = 0; w < kOverworldWorldCount; ++w) {
          const bool available =
              OverworldCanvasLayout::WorldStartMap(w) < displayed_count;
          gui::DisabledScope disabled(!available);
          if (ImGui::Selectable(kWorldMenuFull[w], pane_state.world == w)) {
            editor_->ActivateSplitPane(pane);
            editor_->SwitchSplitPaneWorld(pane, w, /*center=*/true);
          }
        }
        ImGui::EndCombo();
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", kWorldMenuFull[cur_world]);
      }

      ImGui::SameLine();
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("$%02X", pane_state.map_id);

      const int zoom_pct =
          static_cast<int>(std::round(pane_canvas.global_scale() * 100.0f));
      const std::string zoom_label = absl::StrFormat("%d%%", zoom_pct);
      const float zoom_btn_w = ImGui::CalcTextSize(zoom_label.c_str()).x +
                               ImGui::GetStyle().FramePadding.x * 2.0f;
      const float right_pos_x = ImGui::GetCursorPosX() +
                                ImGui::GetContentRegionAvail().x - zoom_btn_w;
      const float last_end_x = ImGui::GetItemRectMax().x -
                               ImGui::GetWindowPos().x + ImGui::GetScrollX();
      if (right_pos_x > last_end_x + 4.0f) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(right_pos_x);
      } else {
        ImGui::SameLine();
      }
      {
        const float pane_scale = pane_canvas.global_scale();
        const bool at_100 =
            std::fabs(pane_scale - kOverworldDefaultZoom) < 1e-3f;
        {
          gui::ScopedTabularFont tabular_font;
          ImVec4 btn_bg = ImGui::GetStyleColorVec4(
              at_100 ? ImGuiCol_Button : ImGuiCol_ButtonActive);
          btn_bg.w = at_100 ? 0.0f : 0.45f;
          gui::StyleColorGuard zoom_btn(ImGuiCol_Button, btn_bg);
          if (ImGui::Button(
                  absl::StrFormat("%s##PaneZoom", zoom_label).c_str())) {
            editor_->ActivateSplitPane(pane);
            editor_->SetSplitPaneZoomScale(pane, kOverworldDefaultZoom);
          }
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              at_100
                  ? "Pane zoom: 100%% (1:1 true map size).\n"
                    "Right-click: choose zoom preset.\n"
                    "Cmd/Ctrl+wheel or +/-: smooth zoom steps."
                  : "Left-click or press 0 / Cmd+0: Reset to 100%% (1:1 true "
                    "size).\n"
                    "Right-click: choose zoom preset.\n"
                    "Cmd/Ctrl+wheel or +/-: smooth zoom steps.");
        }
        if (ImGui::BeginPopupContextItem("##PaneZoomPresets")) {
          if (ImGui::MenuItem(ICON_MD_CENTER_FOCUS_WEAK
                              " Reset to 100% (1:1 true size)",
                              "0", at_100)) {
            editor_->ActivateSplitPane(pane);
            editor_->SetSplitPaneZoomScale(pane, kOverworldDefaultZoom);
          }
          ImGui::SeparatorText("Zoom Presets");
          {
            gui::ScopedTabularFont tabular_font;
            for (float stop : kOverworldZoomStops) {
              const int stop_pct = static_cast<int>(std::lround(stop * 100.0f));
              const std::string item_label =
                  stop_pct == 100 ? absl::StrFormat("%d%% (1:1)", stop_pct)
                                  : absl::StrFormat("%d%%", stop_pct);
              const bool selected = std::fabs(pane_scale - stop) < 1e-3f;
              if (ImGui::MenuItem(item_label.c_str(), nullptr, selected)) {
                editor_->ActivateSplitPane(pane);
                editor_->SetSplitPaneZoomScale(pane, stop);
              }
            }
          }
          ImGui::Separator();
          if (ImGui::MenuItem(ICON_MD_FIT_SCREEN " Zoom to fit world")) {
            editor_->ActivateSplitPane(pane);
            editor_->ZoomFitSplitPane(pane);
          }
          ImGui::EndPopup();
        }
      }
    }

    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_None) &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      editor_->ActivateSplitPane(pane);
    }

    // Configure pane frame options using single-world 4096x4096 coordinates.
    const OverworldCanvasLayout single_layout(
        OverworldCanvasLayoutMode::kSingleWorld,
        editor_->unified_world_visibility_);
    const OverworldCanvasLayout split_layout(
        OverworldCanvasLayoutMode::kSplitView,
        editor_->unified_world_visibility_);

    gui::CanvasFrameOptions frame_opts;
    frame_opts.canvas_size = single_layout.CanvasSize();
    frame_opts.draw_grid = true;
    frame_opts.draw_context_menu = !editor_->PlanningArt();
    frame_opts.draw_overlay = true;
    frame_opts.render_popups = true;
    frame_opts.use_child_window = false;

    const float zoom_before = pane_canvas.global_scale();
    gui::BeginNoPadding();
    if (pane_nav) {
      pane_nav->BeginCanvasViewport();
    }
    ImGui::BeginChild(ImGui::GetID(reinterpret_cast<void*>(
                          static_cast<intptr_t>(101 + pane_index))),
                      ImGui::GetContentRegionAvail(), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_AlwaysVerticalScrollbar |
                          ImGuiWindowFlags_AlwaysHorizontalScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
    pane_canvas.set_scrolling(ImVec2(0, 0));
    auto canvas_rt = gui::BeginCanvas(pane_canvas, frame_opts);
    gui::EndNoPadding();
    if (pane_nav) {
      pane_nav->EndCanvasViewport(canvas_rt.hovered);
    }

    if (canvas_rt.hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
                              ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
                              ImGui::IsMouseClicked(ImGuiMouseButton_Middle))) {
      if (editor_->split_view_.active_pane() != pane) {
        editor_->ActivateSplitPane(pane);
      }
    }

    // Temporarily scope OverworldEditor world/map fields for pane renderers.
    const int saved_world = editor_->current_world_;
    const int saved_map = editor_->current_map_;
    const int saved_parent = editor_->current_parent_;
    const int saved_hovered = editor_->hovered_map_;
    editor_->current_world_ = pane_state.world;
    editor_->current_map_ = pane_state.map_id;
    editor_->current_parent_ = editor_->split_pane_parents_[idx];
    editor_->hovered_map_ = editor_->split_pane_hovered_maps_[idx];

    if (editor_->overworld_.is_loaded()) {
      DrawOverworldMapsForCanvas(pane_canvas, single_layout, pane_state.world);
      if (pane_nav) {
        editor_->status_ = pane_nav->CheckForCurrentMap();
      }
      if (std::abs(pane_canvas.global_scale() - zoom_before) > 1e-4f) {
        editor_->SyncSplitZoomFromPane(pane);
      }

      if (editor_->PlanningArt()) {
        editor_->DrawArtPlanCanvas(canvas_rt, single_layout, pane_state.world);
        editor_->current_world_ = saved_world;
        editor_->current_map_ = saved_map;
        editor_->current_parent_ = saved_parent;
        editor_->hovered_map_ = saved_hovered;
        gui::EndCanvas(pane_canvas, canvas_rt, frame_opts);
        ImGui::EndChild();
        ImGui::EndChild();
        return;
      }
      gui::TileDragPayload tile_drop;
      if (canvas_rt.hovered && gui::AcceptTileDrop(&tile_drop)) {
        editor_->ActivateSplitPane(pane);
        editor_->RequestTile16Selection(tile_drop.tile_id);
        editor_->SetEditingMode(EditingMode::DRAW_TILE);
      }
      if (canvas_rt.hovered) {
        editor_->AcceptCatalogArtDrop(canvas_rt, single_layout);
      }

      const bool placing_project_entity =
          editor_->lyra_canvas_.entity_placement_active();
      if (placing_project_entity) {
        annotation_tool_.Stop();
      }
      const bool annotating = annotation_tool_.active();
      const bool source_pick_mode =
          editor_->sidebar_ && editor_->sidebar_->tile16_source_pick_mode();
      if (editor_->is_dragging_entity_ &&
          (placing_project_entity || annotating ||
           editor_->current_mode != EditingMode::MOUSE)) {
        AbortStuckEntityDrag();
      }
      if (pane_state.world == 2 && editor_->lyra_canvas_.loaded()) {
        const auto assets = editor_->lyra_canvas_.PrepareMapAssets(
            editor_->overworld_, editor_->game_state_);
        if (!assets.ok())
          editor_->status_ = assets;
        editor_->lyra_canvas_.DrawSpecialWorld(canvas_rt,
                                               single_layout.LyraTailOrigin());
        if (editor_->show_entities_) {
          editor_->lyra_canvas_.DrawEntities(
              canvas_rt, pane_state.world, editor_->game_state_, single_layout,
              editor_->entity_visibility());
          if (canvas_rt.hovered && !annotating && !source_pick_mode) {
            editor_->lyra_canvas_.HandleEntityInput(
                canvas_rt, pane_state.world, editor_->overworld_,
                editor_->undo_manager_, single_layout,
                editor_->entity_visibility());
          }
        }
        if (editor_->IsProjectTerrainMap(pane_state.map_id)) {
          const ImVec2 outline_origin =
              single_layout.MapOrigin(pane_state.map_id);
          pane_canvas.DrawOutline(static_cast<int>(outline_origin.x),
                                  static_cast<int>(outline_origin.y),
                                  kOverworldMapSize, kOverworldMapSize);
        }
      } else if (pane_state.world != 2 && editor_->lyra_canvas_.loaded() &&
                 editor_->show_entities_) {
        editor_->lyra_canvas_.DrawEntities(canvas_rt, pane_state.world,
                                           editor_->game_state_, single_layout,
                                           editor_->entity_visibility());
        if (canvas_rt.hovered && !annotating && !source_pick_mode) {
          editor_->lyra_canvas_.HandleEntityInput(
              canvas_rt, pane_state.world, editor_->overworld_,
              editor_->undo_manager_, single_layout,
              editor_->entity_visibility());
        }
      }

      DrawTile16PlacementHighlightsForCanvas(pane_canvas, single_layout,
                                             pane_state.world);

      const bool tile_tool = !placing_project_entity && !annotating &&
                             !source_pick_mode &&
                             (editor_->current_mode == EditingMode::DRAW_TILE ||
                              editor_->current_mode == EditingMode::FILL_TILE);
      const bool owns_tile_pane =
          split_tile_gesture_pane_.has_value()
              ? (*split_tile_gesture_pane_ == pane_index)
              : canvas_rt.hovered;
      if (editor_->tile_painting_ &&
          (owns_tile_pane || (!split_tile_gesture_pane_.has_value() &&
                              !editor_->split_left_canvas_.IsMouseHovering() &&
                              !editor_->split_right_canvas_.IsMouseHovering() &&
                              editor_->split_view_.active_pane() == pane))) {
        editor_->tile_painting_->SetTargetContext(
            &pane_canvas, &pane_state.world, &pane_state.map_id,
            /*transfer_selection=*/false);
      }
      if (!tile_tool && editor_->tile_painting_ && pane_index == 0 &&
          !split_tile_gesture_pane_.has_value()) {
        editor_->tile_painting_->SuspendCanvasGestures();
      }
      if (!tile_tool || !owns_tile_pane) {
        pane_canvas.mutable_points()->clear();
      }
      if (is_active) {
        editor_->DrawLiveProposalGhost();
        editor_->DrawMapReview();
      }
      editor_->DrawCatalogDropFootprint(canvas_rt, single_layout,
                                        pane_state.world);

      if (editor_->entity_renderer_ && editor_->show_entities_) {
        editor_->entity_renderer_->SetCanvas(&pane_canvas);
        editor_->entity_renderer_->set_entity_visibility(
            editor_->entity_visibility());
        const zelda3::GameEntity* selected_entity = editor_->dragged_entity_;
        if (!selected_entity && editor_->selected_item_identity().has_value()) {
          selected_entity = editor_->GetSelectedItem();
        }
        if (!selected_entity) {
          selected_entity = editor_->current_entity();
        }
        if (selected_entity && !editor_->IsEntityVisible(selected_entity)) {
          selected_entity = nullptr;
        }
        editor_->entity_renderer_->SetSelectedEntity(selected_entity);
        editor_->entity_renderer_->DrawAllEntities(
            canvas_rt, split_layout, pane_state.world, editor_->game_state_);
        if (canvas_rt.hovered) {
          FilterHoveredEntityByMode();
          DrawEntityHoverTooltipForCanvas(pane_canvas);
          if (out_hovered_entity_valid) {
            *out_hovered_entity_valid = true;
          }
          if (out_hovered_entity) {
            *out_hovered_entity = editor_->entity_renderer_->hovered_entity();
          }
        }
      } else if (editor_->entity_renderer_) {
        editor_->entity_renderer_->SetSelectedEntity(nullptr);
        editor_->entity_renderer_->ResetHoveredEntity();
        editor_->entity_renderer_->ClearDoorOverlayDrag();
      }

      if (editor_->collision_overlay_ &&
          editor_->collision_overlay_->visible()) {
        editor_->collision_overlay_->Draw(canvas_rt, split_layout,
                                          pane_state.world, pane_state.map_id,
                                          editor_->overworld_, editor_->rom_);
      }
      if (editor_->diagnostics_overlay_ &&
          editor_->diagnostics_overlay_->visible()) {
        editor_->diagnostics_overlay_->Draw(canvas_rt, single_layout,
                                            pane_state.world, pane_state.map_id,
                                            editor_->overworld_, editor_->rom_);
      }

      bool flight_path_consumed_input = false;
      if (editor_->flight_path_overlay_ &&
          editor_->flight_path_overlay_->visible()) {
        editor_->flight_path_overlay_->SyncWithProject(
            editor_->dependencies_.project);
        const bool allow_flight_drag =
            (canvas_rt.hovered ||
             editor_->flight_path_overlay_->IsCapturingPointer()) &&
            !source_pick_mode && !placing_project_entity && !annotating &&
            !editor_->is_dragging_entity_;
        flight_path_consumed_input =
            editor_->flight_path_overlay_->DrawAndInteract(
                canvas_rt, split_layout, pane_state.world, editor_->overworld_,
                allow_flight_drag);
      }

      if (canvas_rt.hovered && !annotating && !source_pick_mode && pane_nav) {
        pane_nav->HandleMapInteraction();
      }

      {
        const OverworldSplitPane other_pane = pane == OverworldSplitPane::kLeft
                                                  ? OverworldSplitPane::kRight
                                                  : OverworldSplitPane::kLeft;
        const bool other_pane_hovered =
            editor_->split_pane_canvas(other_pane).IsMouseHovering();
        const bool annotation_input_allowed =
            canvas_rt.hovered || (is_active && !other_pane_hovered);
        (void)DrawAnnotationLayer(canvas_rt, single_layout,
                                  annotation_input_allowed);
      }

      if (tile_tool && !flight_path_consumed_input && owns_tile_pane &&
          editor_->tile_painting_) {
        editor_->tile_painting_->SetTargetContext(
            &pane_canvas, &pane_state.world, &pane_state.map_id,
            /*transfer_selection=*/false);
        editor_->CheckForOverworldEdits();
        if (editor_->tile_painting_->HasActiveGesture()) {
          split_tile_gesture_pane_ = pane_index;
        } else if (split_tile_gesture_pane_ == pane_index &&
                   !ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
                   !ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
          split_tile_gesture_pane_.reset();
        }
      } else if (split_tile_gesture_pane_ == pane_index &&
                 (!tile_tool || !editor_->tile_painting_ ||
                  (!editor_->tile_painting_->HasActiveGesture() &&
                   !ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
                   !ImGui::IsMouseDown(ImGuiMouseButton_Right)))) {
        split_tile_gesture_pane_.reset();
      }

      if (!source_pick_mode && !placing_project_entity && !annotating &&
          !flight_path_consumed_input &&
          ((canvas_rt.hovered && !split_entity_drag_pane_.has_value()) ||
           split_entity_drag_pane_ == pane_index)) {
        const bool was_dragging = editor_->is_dragging_entity_;
        const bool still_dragging = HandleEntityDragInteraction(
            canvas_rt, split_layout, pane_state.world, false);
        if (!was_dragging && still_dragging) {
          split_entity_drag_pane_ = pane_index;
        }
      }
      if (editor_->is_dragging_entity_ &&
          (!ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
           editor_->current_mode != EditingMode::MOUSE || annotating ||
           placing_project_entity) &&
          (!split_entity_drag_pane_.has_value() ||
           *split_entity_drag_pane_ == pane_index ||
           flight_path_consumed_input)) {
        AbortStuckEntityDrag();
      }
    }

    if (editor_->split_view_.active_pane() != pane) {
      editor_->current_world_ = saved_world;
      editor_->current_map_ = saved_map;
      editor_->current_parent_ = saved_parent;
      editor_->hovered_map_ = saved_hovered;
    }

    gui::EndCanvas(pane_canvas, canvas_rt, frame_opts);
    ImGui::EndChild();
  }
  ImGui::EndChild();
}

void OverworldCanvasRenderer::DrawUnifiedBlockChrome(
    const gui::CanvasRuntime& canvas_rt, const OverworldCanvasLayout& layout) {
  if (!canvas_rt.draw_list || canvas_rt.scale <= 0.0f) {
    return;
  }
  const float scale = canvas_rt.scale;
  const ImVec2 origin(canvas_rt.canvas_p0.x + canvas_rt.scrolling.x,
                      canvas_rt.canvas_p0.y + canvas_rt.scrolling.y);
  const float block_extent = static_cast<float>(kOverworldWorldBlockPx) * scale;
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 border_col = ImGui::GetColorU32(ImGuiCol_Border);
  ImVec4 badge_bg_v4 = gui::ConvertColorToImVec4(theme.surface);
  badge_bg_v4.w = 0.80f;
  const ImU32 badge_bg = ImGui::GetColorU32(badge_bg_v4);
  const ImU32 text_col = ImGui::GetColorU32(ImGuiCol_Text);
  const bool draw_grid = editor_->grid_visible();
  static constexpr const char* kBlockLabels[kOverworldWorldCount] = {
      "Light World",
      "Dark World",
      "Special World",
  };
  static constexpr const char* kBlockShortLabels[kOverworldWorldCount] = {
      "LW",
      "DW",
      "SW",
  };

  for (int world = 0; world < kOverworldWorldCount; ++world) {
    if (!layout.IsWorldVisible(world)) {
      continue;
    }
    const ImVec2 block_origin = layout.BlockOrigin(world);
    const ImVec2 p0(origin.x + block_origin.x * scale,
                    origin.y + block_origin.y * scale);
    const ImVec2 p1(p0.x + block_extent, p0.y + block_extent);
    if (draw_grid) {
      canvas_rt.draw_list->PushClipRect(p0, p1, true);
      const float tile_screen_step = 64.0f * scale;
      const float map_screen_step =
          static_cast<float>(kOverworldMapSizePx) * scale;
      if (tile_screen_step >= 12.0f) {
        gui::CanvasUtils::DrawCanvasGridLines(canvas_rt.draw_list, p0, p1,
                                              ImVec2(0.0f, 0.0f), 64.0f, scale);
      } else if (map_screen_step >= 16.0f) {
        gui::CanvasUtils::DrawCanvasGridLines(
            canvas_rt.draw_list, p0, p1, ImVec2(0.0f, 0.0f),
            static_cast<float>(kOverworldMapSizePx), scale);
      }
      canvas_rt.draw_list->PopClipRect();
    }
    canvas_rt.draw_list->AddRect(p0, p1, border_col, 0.0f, 1.5f);

    const char* label = kBlockLabels[world];
    ImVec2 text_sz = ImGui::CalcTextSize(label);
    if (block_extent < text_sz.x + 24.0f) {
      label = kBlockShortLabels[world];
      text_sz = ImGui::CalcTextSize(label);
    }
    const ImVec2 pad(6.0f, 3.0f);
    const ImVec2 badge_min(p0.x + 6.0f, p0.y + 6.0f);
    const ImVec2 badge_max(badge_min.x + text_sz.x + pad.x * 2.0f,
                           badge_min.y + text_sz.y + pad.y * 2.0f);
    canvas_rt.draw_list->PushClipRect(p0, p1, true);
    canvas_rt.draw_list->AddRectFilled(badge_min, badge_max, badge_bg, 3.0f);
    canvas_rt.draw_list->AddRect(badge_min, badge_max, border_col, 3.0f);
    canvas_rt.draw_list->AddText(
        ImVec2(badge_min.x + pad.x, badge_min.y + pad.y), text_col, label);
    canvas_rt.draw_list->PopClipRect();
  }
}

// =============================================================================
// Internal Canvas Drawing Helpers
// =============================================================================

// Draws one map the way the game layers it: the area backdrop color (palette
// color 0, which the map bitmap keeps transparent), the map, then the area's
// subscreen overlay layer. The layer is built in the map's own palette;
// background overlays (sky, pyramid, lava) only cover backdrop pixels and are
// drawn opaque, front overlays (fog, canopy, rain, curtains) at half alpha.
namespace {

// Carries sub-pixel float map offsets from DrawOverworldMapsForCanvas into
// DrawMapWithAreaLayersOnCanvas / DrawEventOverlayLayerForMap without altering
// header signatures, keeping map textures aligned with tile grid overlays at
// fractional zoom scales.
thread_local const ImVec2* g_exact_map_offset = nullptr;

class ScopedExactMapOffset {
 public:
  explicit ScopedExactMapOffset(const ImVec2& offset)
      : value_(offset), prev_(g_exact_map_offset) {
    g_exact_map_offset = &value_;
  }
  ~ScopedExactMapOffset() { g_exact_map_offset = prev_; }

  ScopedExactMapOffset(const ScopedExactMapOffset&) = delete;
  ScopedExactMapOffset& operator=(const ScopedExactMapOffset&) = delete;

 private:
  ImVec2 value_;
  const ImVec2* prev_;
};

ImVec2 ResolveExactMapOffset(int map_x, int map_y) {
  return g_exact_map_offset != nullptr
             ? *g_exact_map_offset
             : ImVec2(static_cast<float>(map_x), static_cast<float>(map_y));
}

}  // namespace

void OverworldCanvasRenderer::DrawMapWithAreaLayers(int map_index, int map_x,
                                                    int map_y, float scale) {
  DrawMapWithAreaLayersOnCanvas(editor_->ow_map_canvas_, map_index, map_x,
                                map_y, scale);
}

void OverworldCanvasRenderer::DrawMapWithAreaLayersOnCanvas(
    gui::Canvas& canvas, int map_index, int map_x, int map_y, float scale) {
  auto& bitmap = editor_->maps_bmp_[map_index];
  const ImVec2 offset = ResolveExactMapOffset(map_x, map_y);
  const float size = kOverworldMapSize * scale;
  const ImVec2 origin(canvas.zero_point().x + canvas.scrolling().x + offset.x,
                      canvas.zero_point().y + canvas.scrolling().y + offset.y);
  ImDrawList* draw_list =
      canvas.draw_list() ? canvas.draw_list() : ImGui::GetWindowDrawList();

  // 1. Area backdrop color.
  if (draw_list && !bitmap.palette().empty()) {
    const ImVec4 rgb = bitmap.palette()[0].rgb();
    draw_list->AddRectFilled(
        origin, ImVec2(origin.x + size, origin.y + size),
        ImGui::ColorConvertFloat4ToU32(
            gui::Color{rgb.x / 255.0f, rgb.y / 255.0f, rgb.z / 255.0f, 1.0f}));
  }

  // 2. Base terrain + Background Subscreen Layer (masked to backdrop pixels).
  canvas.DrawBitmap(bitmap, offset, scale);
  // Palette picker timing: the previewed area has now been drawn.
  if (editor_->area_palette_preview_.active() &&
      &canvas == &editor_->ow_map_canvas_ &&
      map_index == editor_->area_palette_preview_.map()) {
    yaze::test::UiPreviewTiming::Drawn(&editor_->area_palette_preview_,
                                       editor_->area_palette_preview_.shown());
  }
  // Match the probe's uncomposited bitmap without changing saved layer toggles.
  if (player_overlap_.active && &canvas == &editor_->ow_map_canvas_)
    return;

  OverlayLayer* layer = nullptr;
  const bool show_bg = editor_->bg_subscreen_layer_enabled_for(map_index);
  const bool show_fg = editor_->fg_subscreen_layer_enabled_for(map_index);
  if (show_bg || show_fg) {
    layer = EnsureOverlayLayer(map_index);
  }
  if (show_bg && layer && layer->background && layer->bitmap.is_active() &&
      layer->bitmap.texture()) {
    canvas.DrawBitmap(layer->bitmap, offset, scale, 255);
  }

  // 3. Per-map Tile16 Event Overlay + ZScream-style perimeter border.
  if (editor_->show_event_overlay_preview_ ||
      editor_->event_overlay_edit_mode_) {
    DrawEventOverlayLayerForMap(canvas, map_index, map_x, map_y, scale);
  }

  // 4. Foreground Subscreen Layer (semi-transparent over terrain and events).
  if (show_fg && layer && !layer->background && layer->bitmap.is_active() &&
      layer->bitmap.texture()) {
    canvas.DrawBitmap(layer->bitmap, offset, scale,
                      layer->bitmap.depth() == 32 ? 255 : 128);
  }
}

void OverworldCanvasRenderer::DrawEventOverlayLayerForMap(gui::Canvas& canvas,
                                                          int map_index,
                                                          int map_x, int map_y,
                                                          float scale) {
  if (!editor_ || map_index < 0 || map_index >= zelda3::kNumOverworldMaps) {
    return;
  }
  const auto* map = editor_->overworld_.overworld_map(map_index);
  if (!map) {
    return;
  }
  const int owner_id = editor_->ResolveEventOverlayOwnerMap(map_index);
  const auto* owner = editor_->overworld_.overworld_map(owner_id);
  const int dx = (OverworldCanvasLayout::GridX(map_index) -
                  OverworldCanvasLayout::GridX(owner_id)) *
                 32;
  const int dy = (OverworldCanvasLayout::GridY(map_index) -
                  OverworldCanvasLayout::GridY(owner_id)) *
                 32;

  auto collect_quad = [](const zelda3::MapEventOverlay& ov, int qdx, int qdy) {
    std::vector<zelda3::EventOverlayTile> matched;
    for (const auto& t : ov.tiles) {
      if (t.x >= qdx && t.x < qdx + 32 && t.y >= qdy && t.y < qdy + 32) {
        matched.push_back(t);
      }
    }
    return matched;
  };

  const zelda3::MapEventOverlay* source = nullptr;
  std::vector<zelda3::EventOverlayTile> quad_tiles;
  if (owner && !owner->event_overlay().empty()) {
    quad_tiles = collect_quad(owner->event_overlay(), dx, dy);
    if (!quad_tiles.empty()) {
      source = &owner->event_overlay();
    }
  }
  if (!source && owner_id != map_index && !map->event_overlay().empty()) {
    quad_tiles = collect_quad(map->event_overlay(), dx, dy);
    if (!quad_tiles.empty()) {
      source = &map->event_overlay();
    }
  }
  if (!source || quad_tiles.empty()) {
    return;
  }

  if (!map->is_built() || map->current_tile16_blockset().empty()) {
    (void)editor_->overworld_.EnsureMapBuilt(map_index);
    map = editor_->overworld_.overworld_map(map_index);
    if (!map) {
      return;
    }
  }
  const auto& blockset = map->current_tile16_blockset();
  if (!blockset.empty()) {
    auto& entry = event_overlay_layers_[map_index];
    const bool stale = !entry.bitmap.is_active() ||
                       entry.bitmap_serial != map->bitmap_serial() ||
                       entry.tiles != quad_tiles;
    if (stale) {
      constexpr int kMapPx = kOverworldMapSize;
      constexpr int kBlocksetTileBytes = 16 * 16;
      std::vector<uint8_t> pixels(static_cast<size_t>(kMapPx) * kMapPx, 0);
      const size_t max_tiles = blockset.size() / kBlocksetTileBytes;
      for (const auto& tile : quad_tiles) {
        if (tile.tile_id < max_tiles) {
          const int lx = tile.x - dx;
          const int ly = tile.y - dy;
          gfx::CopyTile8bpp16(lx * 16, ly * 16, tile.tile_id, pixels, blockset);
        }
      }
      if (!entry.bitmap.is_active()) {
        entry.bitmap.Create(kMapPx, kMapPx, 8, pixels);
      } else {
        entry.bitmap.set_data(pixels);
      }
      entry.bitmap.SetPalette(map->current_palette());
      entry.bitmap_serial = map->bitmap_serial();
      entry.tiles = quad_tiles;
      gfx::Arena::Get().QueueTextureCommand(
          entry.bitmap.texture() ? gfx::Arena::TextureCommandType::UPDATE
                                 : gfx::Arena::TextureCommandType::CREATE,
          &entry.bitmap);
      if (editor_->renderer_) {
        gfx::Arena::Get().ProcessTextureQueue(editor_->renderer_);
      }
    }

    const ImVec2 map_offset = ResolveExactMapOffset(map_x, map_y);
    auto* draw_list = canvas.draw_list();
    const float tile_px = 16.0f * scale;
    const ImVec2 origin(
        canvas.zero_point().x + canvas.scrolling().x + map_offset.x,
        canvas.zero_point().y + canvas.scrolling().y + map_offset.y);
    if (draw_list && !map->current_palette().empty()) {
      const ImVec4 bg = map->current_palette()[0].rgb();
      const ImU32 backdrop_col = ImGui::ColorConvertFloat4ToU32(
          gui::Color{bg.x / 255.0f, bg.y / 255.0f, bg.z / 255.0f, 1.0f});
      for (const auto& tile : quad_tiles) {
        const float lx = static_cast<float>(tile.x - dx);
        const float ly = static_cast<float>(tile.y - dy);
        const ImVec2 p0(origin.x + lx * tile_px, origin.y + ly * tile_px);
        draw_list->AddRectFilled(p0, ImVec2(p0.x + tile_px, p0.y + tile_px),
                                 backdrop_col);
      }
    }
    if (entry.bitmap.is_active() && entry.bitmap.texture()) {
      canvas.DrawBitmap(entry.bitmap, map_offset, scale);
    }
  }

  auto* draw_list = canvas.draw_list();
  if (!draw_list) {
    return;
  }
  const ImVec2 map_offset = ResolveExactMapOffset(map_x, map_y);
  const float tile_px = 16.0f * scale;
  const ImVec2 origin(
      canvas.zero_point().x + canvas.scrolling().x + map_offset.x,
      canvas.zero_point().y + canvas.scrolling().y + map_offset.y);
  // Crisp perimeter border & edit grid derived from active editor theme tokens.
  const auto& overlay_theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 border_col = ImGui::ColorConvertFloat4ToU32(
      overlay_theme.editor_cursor.WithAlpha(0.94f));
  const ImU32 edit_grid_col = ImGui::ColorConvertFloat4ToU32(
      overlay_theme.editor_grid.WithAlpha(0.32f));
  for (const auto& tile : quad_tiles) {
    const float lx = static_cast<float>(tile.x - dx);
    const float ly = static_cast<float>(tile.y - dy);
    const ImVec2 p0(origin.x + lx * tile_px, origin.y + ly * tile_px);
    const ImVec2 p1(p0.x + tile_px, p0.y + tile_px);
    if (editor_->event_overlay_edit_mode_) {
      draw_list->AddRect(p0, p1, edit_grid_col, 0.0f, 1.0f);
    }
    if (!source->FindTile(tile.x - 1, tile.y)) {
      draw_list->AddLine(p0, ImVec2(p0.x, p1.y), border_col, 2.0f);
    }
    if (!source->FindTile(tile.x + 1, tile.y)) {
      draw_list->AddLine(ImVec2(p1.x, p0.y), p1, border_col, 2.0f);
    }
    if (!source->FindTile(tile.x, tile.y - 1)) {
      draw_list->AddLine(p0, ImVec2(p1.x, p0.y), border_col, 2.0f);
    }
    if (!source->FindTile(tile.x, tile.y + 1)) {
      draw_list->AddLine(ImVec2(p0.x, p1.y), p1, border_col, 2.0f);
    }
  }
}

// Returns the cached overlay layer for a map. The layer is built once per
// map (building the map if the build cache evicted it) and rebuilt when the
// map's pixels or subscreen placement change while it is built.
OverworldCanvasRenderer::OverlayLayer*
OverworldCanvasRenderer::EnsureOverlayLayer(int map_index) {
  const auto* map = editor_->overworld_.overworld_map(map_index);
  if (!map) {
    return nullptr;
  }
  const uint16_t overlay_id = map->render_subscreen_overlay();
  const auto binding = editor_->overworld_.SubscreenBinding(map_index);
  const bool want_background = binding.background;
  const auto* supplier =
      editor_->overworld_.overworld_map(binding.graphics_source);
  const auto* header = editor_->overworld_.oosv_header_ptr();
  const int screen = zelda3::SubscreenOverlayScreen(overlay_id, header);
  const bool has_overlay =
      (header && header->HasRelocatedOverlay(overlay_id)) ||
      (screen >= 0 && screen != map_index &&
       screen < editor_->overworld_.materialized_map_count());
  auto it = overlay_layers_.find(map_index);
  const bool missing =
      it == overlay_layers_.end() || it->second.has_overlay != has_overlay ||
      (has_overlay &&
       (it->second.overlay_id != overlay_id ||
        it->second.background != want_background ||
        it->second.graphics_source != binding.graphics_source ||
        it->second.additive != binding.additive ||
        (supplier && it->second.source_serial != supplier->bitmap_serial())));
  const bool stale = !missing && map->is_built() &&
                     it->second.bitmap_serial != map->bitmap_serial();
  if (missing || stale) {
    auto& entry = overlay_layers_[map_index];
    entry.has_overlay = has_overlay;
    entry.overlay_id = overlay_id;
    entry.bitmap_serial = map->bitmap_serial();
    if (has_overlay) {
      auto layer = editor_->overworld_.BuildSubscreenOverlayLayer(map_index);
      if (!layer.ok() || layer->overlay_screen < 0) {
        entry.has_overlay = false;
        return nullptr;
      }
      map = editor_->overworld_.overworld_map(map_index);
      entry.bitmap_serial = map->bitmap_serial();
      entry.overlay_id = layer->overlay_id;
      entry.background = layer->background;
      const auto* source =
          layer->graphics_source < 0
              ? map
              : editor_->overworld_.overworld_map(layer->graphics_source);
      if (!source)
        return nullptr;
      entry.source_serial = source->bitmap_serial();
      entry.graphics_source = layer->graphics_source;
      entry.additive = layer->additive;
      const int depth = layer->additive ? 32 : 8;
      auto pixels = layer->additive ? layer->AdditivePixels(*map, *source)
                                    : std::move(layer->pixels);
      if (entry.bitmap.is_active() && entry.bitmap.depth() != depth)
        gfx::Arena::Get().RetireBitmap(entry.bitmap);
      if (!entry.bitmap.is_active() || entry.bitmap.depth() != depth)
        entry.bitmap.Create(kOverworldMapSize, kOverworldMapSize, depth,
                            pixels);
      else
        entry.bitmap.set_data(pixels);
      if (depth == 8)
        entry.bitmap.SetPalette(source->current_palette());
      gfx::Arena::Get().QueueTextureCommand(
          entry.bitmap.texture() ? gfx::Arena::TextureCommandType::UPDATE
                                 : gfx::Arena::TextureCommandType::CREATE,
          &entry.bitmap);
    }
    it = overlay_layers_.find(map_index);
  }
  if (!it->second.has_overlay) {
    return nullptr;
  }
  return &it->second;
}

void OverworldCanvasRenderer::DrawOverworldMaps() {
  DrawOverworldMapsForCanvas(editor_->ow_map_canvas_,
                             editor_->GetCanvasLayout(),
                             editor_->current_world_);
}

void OverworldCanvasRenderer::DrawOverworldMapsForCanvas(
    gui::Canvas& canvas, const OverworldCanvasLayout& layout,
    int active_world) {
  // Get the current zoom scale for positioning and sizing
  float scale = canvas.global_scale();
  if (scale <= 0.0f)
    scale = 1.0f;

  // Build only maps that intersect the visible canvas, and at most a few per
  // frame: building all maps in the first frame stalls the UI.
  // Unified mode shares this single budget (kMaxMapBuildsPerFrame = 4) across
  // all three worlds.
  constexpr int kMaxMapBuildsPerFrame = 4;
  int builds_this_frame = 0;
  const bool unified_layout = layout.IsUnified();
  const ImVec2 clip_min = ImGui::GetWindowDrawList()->GetClipRectMin();
  const ImVec2 clip_max = ImGui::GetWindowDrawList()->GetClipRectMax();
  const ImVec2 canvas_origin(canvas.zero_point().x + canvas.scrolling().x,
                             canvas.zero_point().y + canvas.scrolling().y);
  const float map_extent = kOverworldMapSize * scale;
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 empty_fill = ImGui::GetColorU32(theme.editor_background);
  const ImU32 empty_border = ImGui::GetColorU32(ImGuiCol_Border);

  const int first_world = unified_layout ? 0 : active_world;
  const int end_world = unified_layout ? kOverworldWorldCount : first_world + 1;
  ImDrawList* map_draw_list =
      canvas.draw_list() ? canvas.draw_list() : ImGui::GetWindowDrawList();
  gui::ScopedNearestSampling nearest_sampling(map_draw_list);

  for (int world = first_world; world < end_world; ++world) {
    if (unified_layout && !layout.IsWorldVisible(world)) {
      continue;
    }
    for (int i = 0; i < kOverworldMapsPerWorld; i++) {
      const int world_index =
          OverworldCanvasLayout::MapIdFromLocalIndex(world, i);
      const ImVec2 map_origin_px = layout.MapOrigin(world_index);
      const float map_x = map_origin_px.x * scale;
      const float map_y = map_origin_px.y * scale;

      const float left = canvas_origin.x + map_x;
      const float top = canvas_origin.y + map_y;
      if (left >= clip_max.x || top >= clip_max.y ||
          left + map_extent <= clip_min.x || top + map_extent <= clip_min.y) {
        continue;  // Not visible
      }

      if (world_index < 0 ||
          world_index >= editor_->overworld_.inspected_map_count()) {
        // ROMs without tail maps ($A0-$BF): draw empty lower special rows as
        // clean empty cells in Unified when no Lyra sidecar supplies them.
        if (unified_layout && world == 2 && i >= 0x20 &&
            !editor_->lyra_canvas_.loaded()) {
          ImDrawList* draw_list = ImGui::GetWindowDrawList();
          const ImVec2 cell_max(left + map_extent, top + map_extent);
          draw_list->AddRectFilled(ImVec2(left, top), cell_max, empty_fill);
          draw_list->AddRect(ImVec2(left, top), cell_max, empty_border);
        }
        continue;
      }

      // Ensure visible maps are materialized on demand before drawing. A map
      // whose bitmap exists only waits for its queued texture (cheap).
      auto& map_bitmap = editor_->maps_bmp_[world_index];
      if (!map_bitmap.is_active() || map_bitmap.modified()) {
        if (builds_this_frame < kMaxMapBuildsPerFrame) {
          if (map_bitmap.is_active() && map_bitmap.modified()) {
            editor_->RefreshOverworldMapOnDemand(world_index);
          } else {
            editor_->EnsureMapTexture(world_index);
          }
          ++builds_this_frame;
        }
      } else if (!map_bitmap.texture()) {
        editor_->EnsureMapTexture(world_index);
      }

      // Only draw if the map has a valid texture AND is active (has bitmap data)
      bool can_draw = editor_->maps_bmp_[world_index].texture() &&
                      editor_->maps_bmp_[world_index].is_active();

      if (can_draw) {
        ScopedExactMapOffset exact_offset(ImVec2(map_x, map_y));
        DrawMapWithAreaLayersOnCanvas(
            canvas, world_index, static_cast<int>(std::lround(map_x)),
            static_cast<int>(std::lround(map_y)), scale);
      } else {
        // Draw a placeholder for maps that haven't loaded yet
        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        const ImVec2 placeholder_pos(left, top);
        const ImVec2 placeholder_size(map_extent, map_extent);

        // Modern loading indicator with theme colors
        draw_list->AddRectFilled(placeholder_pos,
                                 ImVec2(placeholder_pos.x + placeholder_size.x,
                                        placeholder_pos.y + placeholder_size.y),
                                 empty_fill);

        // Animated loading spinner - scale spinner radius with zoom
        const ImVec2 spinner_pos(placeholder_pos.x + placeholder_size.x / 2,
                                 placeholder_pos.y + placeholder_size.y / 2);

        const float spinner_radius = std::clamp(8.0f * scale, 4.0f, 16.0f);
        const float spinner_thickness = std::clamp(2.5f * scale, 1.5f, 3.0f);
        const float rotation = static_cast<float>(ImGui::GetTime()) * 3.0f;
        const float start_angle = rotation;
        const float end_angle = rotation + IM_PI * 1.5f;

        draw_list->PathArcTo(spinner_pos, spinner_radius, start_angle,
                             end_angle, 12);
        draw_list->PathStroke(ImGui::GetColorU32(theme.agent.status_active),
                              spinner_thickness);
      }
    }
  }
}

void OverworldCanvasRenderer::DrawSubscreenTileHighlights() {
  DrawTile16PlacementHighlightsForCanvas(editor_->minish_canvas_,
                                         OverworldCanvasLayout(), 0);
}

void OverworldCanvasRenderer::DrawTile16PlacementHighlights() {
  DrawTile16PlacementHighlightsForCanvas(editor_->ow_map_canvas_,
                                         editor_->GetCanvasLayout(),
                                         editor_->current_world_);
}

void OverworldCanvasRenderer::DrawTile16PlacementHighlightsForCanvas(
    const gui::Canvas& canvas, const OverworldCanvasLayout& layout,
    int active_world) {
  if (!highlight_tile16_uses_) {
    return;
  }
  float scale = canvas.global_scale();
  if (scale <= 0.0f)
    scale = 1.0f;
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const ImVec2 clip_min = draw_list->GetClipRectMin();
  const ImVec2 clip_max = draw_list->GetClipRectMax();
  const ImVec2 canvas_origin(canvas.zero_point().x + canvas.scrolling().x,
                             canvas.zero_point().y + canvas.scrolling().y);
  const bool unified_layout = layout.IsUnified();
  const float map_extent = kOverworldMapSize * scale;
  const float cell = 16.0f * scale;
  const auto* lyra = editor_->lyra_canvas_.loaded()
                         ? editor_->lyra_canvas_.document()
                         : nullptr;
  const int tile_id = editor_->current_tile16_;
  const int first_world = unified_layout ? 0 : active_world;
  const int end_world = unified_layout ? kOverworldWorldCount : first_world + 1;

  for (int world = first_world; world < end_world; ++world) {
    if (unified_layout && !layout.IsWorldVisible(world)) {
      continue;
    }
    for (int i = 0; i < kOverworldMapsPerWorld; ++i) {
      const int map_index =
          OverworldCanvasLayout::MapIdFromLocalIndex(world, i);
      if (map_index >= editor_->overworld_.inspected_map_count()) {
        continue;
      }
      const ImVec2 map_origin_px = layout.MapOrigin(map_index);
      const float left = canvas_origin.x + map_origin_px.x * scale;
      const float top = canvas_origin.y + map_origin_px.y * scale;
      if (left >= clip_max.x || top >= clip_max.y ||
          left + map_extent <= clip_min.x || top + map_extent <= clip_min.y) {
        continue;
      }
      const int lyra_index = map_index - core::LyraTerrainDocument::kFirstMap;
      const auto* overlay =
          editor_->bg_active_ ? editor_->overlays_.get() : nullptr;
      const auto* page = overlay ? overlay->PageAt(overlay->grid().Slot(
                                       OverworldCanvasLayout::GridX(map_index),
                                       OverworldCanvasLayout::GridY(map_index)))
                                 : nullptr;
      if (overlay && !page)
        continue;
      const auto runs =
          page ? zelda3::FindTile16MapPlacements(page->tiles, tile_id)
          : lyra && lyra_index >= 0 &&
                  lyra_index < core::LyraTerrainDocument::kMapCount
              ? zelda3::FindTile16MapPlacements(lyra->maps()[lyra_index],
                                                tile_id)
              : zelda3::FindTile16MapPlacements(
                    editor_->overworld_.GetMapTiles(world), i, tile_id);
      const ImU32 fill_color = TileUsageHighlightFill();
      const ImU32 edge_color = TileUsageHighlightEdge();
      for (const auto& run : runs) {
        const ImVec2 run_min(left + run.x * cell, top + run.y * cell);
        const ImVec2 run_max(run_min.x + run.length * cell, run_min.y + cell);
        draw_list->AddRectFilled(run_min, run_max, fill_color);
        draw_list->AddRect(run_min, run_max, edge_color);
      }
    }
  }
}

// =============================================================================
// Panel Drawing Methods
// =============================================================================

void OverworldCanvasRenderer::DrawTile8Selector() {
  if (!editor_->all_gfx_loaded_) {
    ImGui::TextDisabled(tr("Graphics sheets not loaded yet."));
    return;
  }

  const float available_width = ImGui::GetContentRegionAvail().x;
  DrawSheetScaleControl("##Tile8Scale", &tile8_scale_mode_);
  const gui::AdaptiveSheetLayout sheet_layout = gui::ResolveAdaptiveSheetLayout(
      available_width, gfx::kTilesheetWidth, gfx::kTilesheetHeight,
      tile8_scale_mode_, 0.5f, 4.0f, ImGui::GetStyle().ScrollbarSize);
  ImGui::SameLine();
  ImGui::TextDisabled("%.2fx", sheet_layout.display_scale);
  ImGui::SameLine();
  ImGui::Checkbox(tr("Active Slots"), &tile8_mapped_only_);
  ImGui::SameLine();
  if (gui::ToggleButton(ICON_MD_INFO_OUTLINE "##Tile8HoverTooltips",
                        show_tile_hover_tooltips_)) {
    SetShowTileHoverTooltips(!show_tile_hover_tooltips_);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s",
                      show_tile_hover_tooltips_
                          ? tr("Tile hover tooltips: ON (click to disable)")
                          : tr("Tile hover tooltips: OFF (hold Alt to peek)"));
  }

  const float scale = sheet_layout.display_scale;
  const float sheet_w = sheet_layout.displayed_width;
  const float sheet_h = sheet_layout.displayed_height;

  std::array<int, zelda3::kNumGfxSheets> slot_for_sheet{};
  slot_for_sheet.fill(-1);
  if (editor_->overworld_.is_loaded()) {
    if (const auto* map =
            editor_->overworld_.overworld_map(editor_->current_map_)) {
      for (int slot = 0; slot < 8; ++slot) {
        const uint16_t sheet_id = map->static_graphics(slot);
        if (sheet_id < zelda3::kNumGfxSheets && slot_for_sheet[sheet_id] < 0) {
          slot_for_sheet[sheet_id] = slot;
        }
      }
    }
  }

  auto* sheets = gfx::Arena::Get().mutable_gfx_sheets();
  const size_t limit = std::min<size_t>(sheets->size(), zelda3::kNumGfxSheets);
  size_t highest_active = 0;
  for (size_t i = 0; i < limit; ++i) {
    if ((*sheets)[i].is_active()) {
      highest_active = i;
    }
  }
  const size_t full_row_count = std::min<size_t>(
      limit, std::max<size_t>(zelda3::kGfxSheetCount, highest_active + 1));

  std::vector<int> visible_sheets;
  if (tile8_mapped_only_ && editor_->overworld_.is_loaded()) {
    if (const auto* map =
            editor_->overworld_.overworld_map(editor_->current_map_)) {
      for (int slot = 0; slot < 8; ++slot) {
        const uint16_t sheet_id = map->static_graphics(slot);
        if (sheet_id < limit &&
            std::find(visible_sheets.begin(), visible_sheets.end(),
                      static_cast<int>(sheet_id)) == visible_sheets.end()) {
          visible_sheets.push_back(static_cast<int>(sheet_id));
        }
      }
    }
  }
  if (visible_sheets.empty() && !tile8_mapped_only_) {
    visible_sheets.reserve(full_row_count);
    for (size_t i = 0; i < full_row_count; ++i) {
      visible_sheets.push_back(static_cast<int>(i));
    }
  }

  gui::CanvasFrameOptions frame_opts;
  frame_opts.canvas_size = ImVec2(
      sheet_w + 4.0f,
      std::max(sheet_h, static_cast<float>(visible_sheets.size()) * sheet_h) +
          4.0f);
  frame_opts.draw_grid = true;
  frame_opts.grid_step = 8.0f * scale;
  frame_opts.draw_context_menu = false;
  frame_opts.draw_overlay = true;
  frame_opts.render_popups = false;
  frame_opts.use_child_window = false;

  gui::BeginPadding(3);
  ImGui::BeginGroup();
  gui::BeginChildWithScrollbar("##Tile8SelectorScrollRegion", ImVec2(0, 0),
                               /*horizontal_scroll=*/true);

  auto canvas_rt = gui::BeginCanvas(editor_->graphics_bin_canvas_, frame_opts);
  gui::EndPadding();

  const ImVec2 origin(canvas_rt.canvas_p0.x + 2.0f,
                      canvas_rt.canvas_p0.y + 2.0f);
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 mapped_border_col = ImGui::GetColorU32(theme.agent.status_active);
  const ImU32 unclaimed_fill_col = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.surface.WithAlpha(0.45f)));
  const ImU32 unclaimed_text_col = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.text_secondary.WithAlpha(0.8f)));

  for (size_t row = 0; row < visible_sheets.size(); ++row) {
    const int sheet_id = visible_sheets[row];
    const ImVec2 p0(origin.x, origin.y + static_cast<float>(row) * sheet_h);
    const ImVec2 p1(p0.x + sheet_w, p0.y + sheet_h);
    if (!ImGui::IsRectVisible(p0, p1)) {
      continue;
    }

    auto& sheet = (*sheets)[sheet_id];
    if (sheet.is_active()) {
      if (!sheet.texture()) {
        gfx::Arena::Get().QueueTextureCommand(
            gfx::Arena::TextureCommandType::CREATE, &sheet);
      }
      if (auto* tex = sheet.texture()) {
        gui::ScopedNearestSampling nearest_sampling(canvas_rt.draw_list);
        canvas_rt.draw_list->AddImage((ImTextureID)(intptr_t)tex, p0, p1);
      } else {
        canvas_rt.draw_list->AddRectFilled(p0, p1, unclaimed_fill_col);
      }
    } else {
      canvas_rt.draw_list->AddRectFilled(p0, p1, unclaimed_fill_col);
      const std::string label =
          absl::StrFormat("%s $%02X", tr("Unclaimed"), sheet_id);
      canvas_rt.draw_list->AddText(ImVec2(p0.x + 6.0f, p0.y + 4.0f),
                                   unclaimed_text_col, label.c_str());
    }

    if (slot_for_sheet[sheet_id] >= 0) {
      canvas_rt.draw_list->AddRect(p0, p1, mapped_border_col, 0.0f, 1.5f);
    }
  }

  if (canvas_rt.hovered && !visible_sheets.empty()) {
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const float rel_x = mouse.x - origin.x;
    const float rel_y = mouse.y - origin.y;
    const int hovered_row = static_cast<int>(std::floor(rel_y / sheet_h));
    if (rel_x >= 0.0f && rel_x < sheet_w && rel_y >= 0.0f && hovered_row >= 0 &&
        hovered_row < static_cast<int>(visible_sheets.size())) {
      const int hovered_sheet = visible_sheets[hovered_row];
      if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        editor_->status_.Update(
            editor_->OpenSheetInGraphicsEditor(hovered_sheet));
      }

      const float tile_px = 8.0f * scale;
      const int local_x = std::clamp(static_cast<int>(rel_x / tile_px), 0, 15);
      const int local_y = std::clamp(
          static_cast<int>((rel_y - hovered_row * sheet_h) / tile_px), 0, 3);
      const ImVec2 tile_p0(
          origin.x + local_x * tile_px,
          origin.y + hovered_row * sheet_h + local_y * tile_px);
      const ImVec2 tile_p1(tile_p0.x + tile_px, tile_p0.y + tile_px);
      canvas_rt.draw_list->AddRect(
          tile_p0, tile_p1, ImGui::GetColorU32(theme.agent.accent), 0.0f, 2.0f);

      const int mapped_slot = slot_for_sheet[hovered_sheet];
      const int local_tile = local_y * 16 + local_x;
      const bool show_tip = gui::TileSelectorWidget::ShouldShowHoverTooltip(
          show_tile_hover_tooltips_, ImGui::GetIO().KeyAlt);
      if (mapped_slot >= 0) {
        const int tile8_id = mapped_slot * 64 + local_tile;
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
            ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
          editor_->status_.Update(
              editor_->tile16_editor_.SelectTile8(tile8_id));
        }
        if (show_tip) {
          ImGui::BeginTooltip();
          ImGui::Text(tr("Sheet $%02X | Local %02X | Slot %d -> Tile8 0x%03X"),
                      hovered_sheet, local_tile, mapped_slot, tile8_id);
          ImGui::TextDisabled(
              tr("Right-click to pick. Double-click to open in Graphics."));
          ImGui::EndTooltip();
        }
      } else if (show_tip) {
        ImGui::BeginTooltip();
        ImGui::Text(tr("Sheet $%02X | Local %02X"), hovered_sheet, local_tile);
        ImGui::TextDisabled(
            tr("Not in current map slots (double-click to open in Graphics)"));
        ImGui::EndTooltip();
      }
    }
  } else if (visible_sheets.empty()) {
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 8.0f, origin.y + 8.0f));
    ImGui::TextDisabled(tr("No active sheets in current map."));
  }

  gui::EndCanvas(editor_->graphics_bin_canvas_, canvas_rt, frame_opts);
  ImGui::EndChild();
  ImGui::EndGroup();
}

absl::Status OverworldCanvasRenderer::DrawAreaGraphics() {
  const int graphics_map = editor_->IsProjectTerrainMap(editor_->current_map_)
                               ? 0x3A
                               : editor_->current_map_;
  const bool project_graphics =
      editor_->IsProjectTerrainMap(editor_->current_map_);
  if (project_graphics) {
    RETURN_IF_ERROR(editor_->lyra_canvas_.PrepareMapAssets(
        editor_->overworld_, editor_->game_state_));
  }
  if (!project_graphics && editor_->overworld_.is_loaded()) {
    // Always ensure current map graphics are loaded and up to date with any
    // sheet or palette edits.
    auto status = editor_->overworld_.EnsureMapBuilt(graphics_map);
    if (!status.ok()) {
      return status;
    }
    auto* map = editor_->overworld_.mutable_overworld_map(graphics_map);
    if (!map) {
      return absl::FailedPreconditionError("Current overworld map not loaded");
    }
    if (map->SourceSheetsChanged()) {
      map->LoadAreaGraphics();
      RETURN_IF_ERROR(map->BuildTileset());
    }
    const auto palette_rows =
        OverworldPagePaletteRows(editor_->overworld_, graphics_map);
    uint64_t sheet_rev_hash =
        ComputeOverworldMapSheetRevisionsHash(*map, editor_->game_data_);
    for (int row : palette_rows)
      sheet_rev_hash = sheet_rev_hash * 31 + row;
    const uint64_t current_hash = HashOverworldTile8AreaGraphics(
        map->current_graphics(), map->current_palette(), sheet_rev_hash);
    const auto cached_it = area_graphics_hashes_.find(graphics_map);
    const bool needs_rebuild =
        !editor_->current_graphics_set_.contains(graphics_map) ||
        cached_it == area_graphics_hashes_.end() ||
        cached_it->second != current_hash;
    if (needs_rebuild) {
      editor_->palette_ = map->current_palette();
      const auto remapped = BuildRemappedTile8AreaGraphics(
          map->current_graphics(), &palette_rows);
      const int height = std::max(1, static_cast<int>(remapped.size() / 0x80));
      auto& bmp_slot = editor_->current_graphics_set_[graphics_map];
      const bool needs_create =
          !bmp_slot || !bmp_slot->is_active() || bmp_slot->width() != 0x80 ||
          bmp_slot->height() != height || bmp_slot->depth() != 0x08;
      if (needs_create) {
        bmp_slot = std::make_unique<gfx::Bitmap>();
        bmp_slot->Create(0x80, height, 0x08, remapped);
      } else {
        bmp_slot->set_data(remapped);
      }
      bmp_slot->SetPalette(editor_->palette_);
      bmp_slot->set_modified(true);
      gfx::Arena::Get().QueueTextureCommand(
          bmp_slot->texture() ? gfx::Arena::TextureCommandType::UPDATE
                              : gfx::Arena::TextureCommandType::CREATE,
          bmp_slot.get());
      if (editor_->renderer_) {
        gfx::Arena::Get().ProcessTextureQueue(editor_->renderer_);
      }
      area_graphics_hashes_[graphics_map] = current_hash;
    }
  }

  auto draw_tile8_tab = [this, project_graphics, graphics_map]() {
    gfx::Bitmap* sheet = nullptr;
    if (project_graphics) {
      sheet = editor_->lyra_canvas_.MapGraphics(editor_->current_map_);
    } else if (editor_->current_graphics_set_.contains(graphics_map)) {
      sheet = editor_->current_graphics_set_[graphics_map].get();
    }
    if (sheet == nullptr) {
      ImGui::TextDisabled("%s", tr("Area graphics are not loaded"));
      return;
    }
    DrawAreaGraphicsSheet(*sheet, 0.0f);
  };

  if (!project_graphics) {
    DrawAreaGraphicsControls(editor_, draw_tile8_tab);
  } else {
    draw_tile8_tab();
  }
  return absl::OkStatus();
}

void OverworldCanvasRenderer::SetShowTileHoverTooltips(bool show) {
  show_tile_hover_tooltips_ = show;
  if (editor_ != nullptr) {
    if (editor_->blockset_selector_) {
      editor_->blockset_selector_->SetShowHoverTooltip(show);
    }
    editor_->tile16_editor_.SetShowHoverTooltips(show);
  }
  if (area_graphics_selector_) {
    area_graphics_selector_->SetShowHoverTooltip(show);
  }
}

void OverworldCanvasRenderer::DrawAreaGraphicsSheet(gfx::Bitmap& sheet,
                                                    float grid_height) {
  if (!area_graphics_selector_) {
    auto config = AreaGraphicsSelectorConfig();
    config.show_hover_tooltip = show_tile_hover_tooltips_;
    config.highlight_color =
        gui::ThemeManager::Get().GetCurrentTheme().selection_primary;
    area_graphics_selector_ = std::make_unique<gui::TileSelectorWidget>(
        "OwAreaGraphicsSelector", config);
    area_graphics_selector_->AttachCanvas(&editor_->current_gfx_canvas_);
    // The canvas scale/grid items do not apply to a fixed tile grid.
    editor_->current_gfx_canvas_.SetShowBuiltinContextMenu(false);
    area_graphics_selector_->SetHoverDetailProvider([this](int tile8_id) {
      return absl::StrFormat("Type: %s",
                             Tile8CollisionLabel(tile8_id, area_tile8_types_));
    });
  }
  auto* selector = area_graphics_selector_.get();
  selector->SetShowHoverTooltip(show_tile_hover_tooltips_);
  const auto config = AreaGraphicsSelectorConfig();
  if (sheet.width() == config.tiles_per_row * config.tile_size &&
      sheet.height() > 0) {
    selector->SetTileCount(config.tiles_per_row *
                           (sheet.height() / config.tile_size));
  }

  // Project terrain and unsupported layouts have no collision table; zeros
  // there would read as real "Normal" types.
  area_tile8_types_.clear();
  if (!editor_->IsProjectTerrainMap(editor_->current_map_)) {
    if (auto types =
            editor_->overworld_.GetTile8CollisionTypes(editor_->current_map_);
        types.ok()) {
      area_tile8_types_.assign(types->begin(), types->end());
    }
  }

  const int selected = selector->GetSelectedTileID();
  const auto tile8_source = editor_->DescribeTile8Source(selected);

  editor_->current_gfx_canvas_.ClearContextMenuItems();
  {
    gui::CanvasMenuItem edit_gfx_item;
    edit_gfx_item.label =
        tile8_source.available
            ? absl::StrFormat("Edit Sheet $%02X in Graphics...",
                              tile8_source.sheet_id)
            : std::string(tr("Edit Graphics..."));
    edit_gfx_item.icon = ICON_MD_IMAGE;
    edit_gfx_item.enabled_condition = [tile8_source]() {
      return tile8_source.available;
    };
    edit_gfx_item.callback = [this, selector]() {
      editor_->status_.Update(
          editor_->OpenTile8InGraphicsEditor(selector->GetSelectedTileID()));
    };
    editor_->current_gfx_canvas_.AddContextMenuItem(std::move(edit_gfx_item));
  }
  {
    gui::CanvasMenuItem edit_live_item;
    edit_live_item.label =
        tile8_source.available
            ? absl::StrFormat("Edit Sheet $%02X Live...", tile8_source.sheet_id)
            : std::string(tr("Edit Sheet Live..."));
    edit_live_item.icon = ICON_MD_BRUSH;
    edit_live_item.tooltip =
        "Edit this sheet beside the Overworld canvas with live preview.";
    edit_live_item.enabled_condition = [tile8_source]() {
      return tile8_source.available;
    };
    edit_live_item.callback = [this, selector]() {
      editor_->status_.Update(editor_->OpenTile8InGraphicsEditor(
          selector->GetSelectedTileID(), /*stay_in_overworld=*/true));
    };
    editor_->current_gfx_canvas_.AddContextMenuItem(std::move(edit_live_item));
  }
  {
    gui::CanvasMenuItem edit_palette_item;
    edit_palette_item.label = tr("Edit Area Palette...");
    edit_palette_item.icon = ICON_MD_PALETTE;
    edit_palette_item.tooltip =
        "Edit this area's palette beside the Overworld canvas with live "
        "preview.";
    edit_palette_item.callback = [this]() {
      editor_->status_.Update(editor_->OpenCurrentAreaPalette());
    };
    editor_->current_gfx_canvas_.AddContextMenuItem(
        std::move(edit_palette_item));
  }
  {
    gui::CanvasMenuItem use_brush_item;
    use_brush_item.label = tr("Use as Tile16 Brush");
    use_brush_item.icon = ICON_MD_BRUSH;
    use_brush_item.callback = [this, selector]() {
      editor_->status_.Update(
          editor_->tile16_editor_.SelectTile8(selector->GetSelectedTileID()));
    };
    editor_->current_gfx_canvas_.AddContextMenuItem(std::move(use_brush_item));
  }
  editor_->current_gfx_canvas_.AddContextMenuItem(
      selector->CopyTileIdMenuItem());

  // Fit leaves room for the vertical scrollbar and both draw offsets, and the
  // selector snaps the scale to whole-pixel cells, so the grid never needs a
  // horizontal scrollbar at Fit. Fixed zooms scroll both ways.
  const gui::AdaptiveSheetLayout layout = gui::ResolveAdaptiveSheetLayout(
      ImGui::GetContentRegionAvail().x, config.tiles_per_row * config.tile_size,
      (selector->GetMaxTileId() + 1) / config.tiles_per_row * config.tile_size,
      area_graphics_scale_mode_, 0.25f, 4.0f,
      gui::TileSelectorWidget::CurrentScrollbarSize() +
          2.0f * config.draw_offset.x);
  selector->SetDisplayScale(layout.display_scale);

  const auto& style = ImGui::GetStyle();
  const float row_max_x =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float icon_btn_size = ImGui::GetFrameHeight();
  const auto wrap_same_line = [&](float next_w, float spacing) {
    if (ImGui::GetItemRectMax().x + spacing + next_w <= row_max_x) {
      ImGui::SameLine(0.0f, spacing);
    }
  };

  // Row 1: Scale control + wrapping Brush / Edit Sheet buttons.
  DrawSheetScaleControl("##AreaGraphicsScale", &area_graphics_scale_mode_);
  wrap_same_line(icon_btn_size, style.ItemSpacing.x);
  if (gui::CenteredIconButton(ICON_MD_BRUSH "##AreaGfxUseBrush",
                              icon_btn_size)) {
    editor_->status_.Update(editor_->tile16_editor_.SelectTile8(selected));
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr("Use as Tile16 Brush"));
  }
  wrap_same_line(icon_btn_size, style.ItemSpacing.x);
  {
    gui::DisabledScope edit_disabled(!tile8_source.available);
    if (gui::CenteredIconButton(ICON_MD_EDIT "##AreaGfxEditSheet",
                                icon_btn_size)) {
      editor_->status_.Update(editor_->OpenTile8InGraphicsEditor(selected));
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (tile8_source.available) {
        ImGui::SetTooltip(
            tr("Edit Sheet $%02X in Graphics Editor with this map's live "
               "palette and preview"),
            tile8_source.sheet_id);
      } else {
        ImGui::SetTooltip("%s", tr("No graphics sheet for this Tile8"));
      }
    }
  }

  // Row 2: Concise Tile8 status + wrapping S0-S7 slot chips.
  ImGui::AlignTextToFramePadding();
  ImGui::Text("Tile8 $%03X · %s", selected,
              Tile8CollisionLabel(selected, area_tile8_types_).c_str());

  if (!editor_->IsProjectTerrainMap(editor_->current_map_)) {
    if (const auto* map =
            editor_->overworld_.overworld_map(editor_->current_map_)) {
      const int active_slot = std::clamp(selected / 64, 0, 7);
      for (int s = 0; s < 8; ++s) {
        gui::IdScope slot_jump_id(s);
        const uint16_t slot_sheet = map->static_graphics(s);
        const std::string btn_label =
            absl::StrFormat("S%d:$%02X", s, slot_sheet);
        const float btn_w = ImGui::CalcTextSize(btn_label.c_str()).x +
                            style.FramePadding.x * 2.0f;
        if (s > 0) {
          wrap_same_line(btn_w, 2.0f);
        }
        std::optional<gui::StyleColorGuard> active_guard;
        if (s == active_slot) {
          active_guard.emplace(ImGuiCol_Button, gui::GetAccentColor());
        }
        if (ImGui::SmallButton(btn_label.c_str())) {
          selector->SetSelectedTile(s * 64);
          selector->ScrollToTile(s * 64);
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              tr("Jump to Slot %d (Sheet $%02X, Tile8 $%03X-$%03X)"), s,
              slot_sheet, s * 64, s * 64 + 63);
        }
      }
    }
  }

  // Padding is read at BeginChild; pop it right away so the grid's tooltip
  // and context menu keep normal popup padding.
  bool grid_visible = false;
  {
    gui::StyleVarGuard padding_guard(ImGuiStyleVar_WindowPadding,
                                     ImVec2(0.0f, 0.0f));
    grid_visible = ImGui::BeginChild(
        "##AreaGraphicsGrid", ImVec2(0.0f, grid_height), ImGuiChildFlags_None,
        ImGuiWindowFlags_AlwaysVerticalScrollbar |
            ImGuiWindowFlags_HorizontalScrollbar);
  }
  if (grid_visible) {
    const ImVec2 grid_size = selector->GetGridContentSize();
    const float canvas_scale = editor_->current_gfx_canvas_.global_scale();
    editor_->current_gfx_canvas_.SetCanvasSize(
        ImVec2(grid_size.x / canvas_scale, grid_size.y / canvas_scale));
    const auto result = selector->Render(sheet, sheet.is_active());
    if (result.tile_double_clicked && tile8_source.available) {
      editor_->status_.Update(
          editor_->OpenTile8InGraphicsEditor(result.selected_tile));
    }
  }
  ImGui::EndChild();
}

void OverworldCanvasRenderer::DrawV3Settings() {
  // Lightweight v3 controls for map size and feature visibility.
  ImGui::TextWrapped(tr("ZSCustomOverworld v3 settings"));
  ImGui::Separator();

  if (!editor_->rom_ || !editor_->rom_->is_loaded()) {
    gui::CenterText("No ROM loaded");
    return;
  }

  const uint8_t asm_version =
      (*editor_->rom_)[zelda3::OverworldCustomASMHasBeenApplied];
  ImGui::Text(tr("ASM Version: 0x%02X"), asm_version);

  if (asm_version == 0x00 || asm_version == 0xFF || asm_version < 0x03) {
    ImGui::Spacing();
    {
      gui::StyleColorGuard warning_guard(ImGuiCol_Text, gui::GetWarningColor());
      ImGui::TextWrapped("%s", tr("v3 controls require ZSCustomOverworld v3+"));
    }
    {
      gui::StyleColorGuard disabled_guard(
          ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
      ImGui::TextWrapped("%s",
                         tr("Apply the v3 patch to enable map-size editing."));
    }
    return;
  }

  auto* map = editor_->overworld_.overworld_map(editor_->current_map_);
  if (!map) {
    ImGui::TextDisabled(tr("Current map is unavailable."));
    return;
  }

  ImGui::Spacing();
  ImGui::Text(tr("Current map: 0x%02X"), editor_->current_map_);
  ImGui::Text(tr("Parent map:  0x%02X"), map->parent());

  if (area_size_map_index_ != editor_->current_map_ ||
      last_map_area_size_ != static_cast<int>(map->area_size())) {
    area_size_map_index_ = editor_->current_map_;
    last_map_area_size_ = static_cast<int>(map->area_size());
    selected_area_size_ = last_map_area_size_;
  }
  ImGui::SetNextItemWidth(
      std::min(gui::ScaledPx(220.0f),
               std::max(gui::ScaledPx(110.0f),
                        ImGui::GetContentRegionAvail().x * 0.65f)));
  ImGui::Combo(tr("Area Size"), &selected_area_size_, kAreaSizeNames,
               IM_ARRAYSIZE(kAreaSizeNames));

  if (ImGui::Button(ICON_MD_SAVE " Apply Area Size")) {
    auto status = editor_->overworld_.ConfigureMultiAreaMap(
        map->parent(), static_cast<zelda3::AreaSizeEnum>(selected_area_size_));
    if (status.ok()) {
      last_map_area_size_ = selected_area_size_;
      editor_->RefreshOverworldMap();
      editor_->RefreshSiblingMapGraphics(editor_->current_map_, true);
    }
  }

  ImGui::Spacing();
  {
    gui::StyleColorGuard disabled_guard(
        ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped(
        "%s", tr("Area-size changes update sibling map relationships for this "
                 "parent map."));
  }
}

void OverworldCanvasRenderer::FilterHoveredEntityByMode() {
  auto& renderer = *editor_->entity_renderer_;
  if (!editor_->show_entities_) {
    renderer.ResetHoveredEntity();
    return;
  }
  renderer.FilterHitsByVisibility();
  auto* entity = renderer.hovered_entity();
  if (!entity) {
    return;
  }
  using Type = zelda3::GameEntity::EntityType;
  switch (editor_->entity_edit_mode_) {
    case EntityEditMode::ENTRANCES:
      renderer.FilterHits(Type::kEntrance);
      break;
    case EntityEditMode::EXITS:
      renderer.FilterHits(Type::kExit);
      break;
    case EntityEditMode::ITEMS:
      renderer.FilterHits(Type::kItem);
      break;
    case EntityEditMode::SPRITES:
      renderer.FilterHits(Type::kSprite);
      break;
    default:
      break;
  }
}

void OverworldCanvasRenderer::DrawEntityHoverTooltip() {
  DrawEntityHoverTooltipForCanvas(editor_->ow_map_canvas_);
}

void OverworldCanvasRenderer::DrawEntityHoverTooltipForCanvas(
    const gui::Canvas& canvas) {
  if (!editor_->entity_renderer_ || !canvas.IsMouseHovering()) {
    return;
  }
  const auto* entity = editor_->entity_renderer_->hovered_entity();
  if (!entity || !editor_->IsEntityVisible(entity)) {
    return;
  }
  if (ImGui::BeginTooltip()) {
    switch (entity->entity_type_) {
      case zelda3::GameEntity::EntityType::kEntrance: {
        const auto* entrance =
            static_cast<const zelda3::OverworldEntrance*>(entity);
        ImGui::Text("%s", entrance->is_hole_ ? ICON_MD_CYCLONE " Hole"
                                             : ICON_MD_DOOR_FRONT " Entrance");
        ImGui::Text(
            "%s", OverworldEntranceDisplayName(entrance->entrance_id_).c_str());
        ImGui::Text("Entrance ID: 0x%02X | Map: 0x%02X", entrance->entrance_id_,
                    entrance->map_id_);
        ImGui::TextDisabled("Pos: (%d, %d) · Game: (%d, %d)", entrance->x_,
                            entrance->y_, entrance->game_x_, entrance->game_y_);
        break;
      }
      case zelda3::GameEntity::EntityType::kExit: {
        const auto* exit = static_cast<const zelda3::OverworldExit*>(entity);
        ImGui::Text("%s", ICON_MD_DOOR_BACK " Exit");
        if (const auto name = OverworldExitDisplayName(exit->room_id_)) {
          ImGui::Text("%s", name->c_str());
        }
        ImGui::Text("Room ID: 0x%02X | Map: 0x%02X", exit->room_id_,
                    exit->map_id_);
        ImGui::TextDisabled("Pos: (%d, %d)", exit->x_, exit->y_);
        break;
      }
      case zelda3::GameEntity::EntityType::kItem: {
        const auto* item = static_cast<const zelda3::OverworldItem*>(entity);
        std::string item_name = (item->id_ < zelda3::kSecretItemNames.size())
                                    ? zelda3::kSecretItemNames[item->id_]
                                    : absl::StrFormat("0x%02X", item->id_);
        ImGui::Text("%s %s", ICON_MD_GRASS, item_name.c_str());
        ImGui::Text("Item ID: 0x%02X | Map: 0x%02X", item->id_,
                    item->room_map_id_);
        ImGui::TextDisabled("Pos: (%d, %d) · Game: (%d, %d)", item->x_,
                            item->y_, item->game_x_, item->game_y_);
        break;
      }
      case zelda3::GameEntity::EntityType::kSprite: {
        const auto* sprite = static_cast<const zelda3::Sprite*>(entity);
        ImGui::Text("%s %s", ICON_MD_PEST_CONTROL_RODENT,
                    sprite->name().c_str());
        ImGui::Text("Sprite ID: 0x%02X | Map: 0x%02X", sprite->id(),
                    sprite->map_id());
        // Match the native writer. Dragging changes world pixels while
        // nx/ny still describe the originally loaded placement.
        const int map = sprite->map_id();
        const int x = sprite->x() - (map % 8) * 512;
        const int y = sprite->y() - ((map % 64) / 8) * 512;
        if (map >= 0 && map < 192 && x >= 0 && x < 1024 && y >= 0 && y < 1024 &&
            x % 16 == 0 && y % 16 == 0) {
          ImGui::TextDisabled("Map cell (%d, %d)  ·  World pixels (%d, %d)",
                              x / 16, y / 16, sprite->x(), sprite->y());
        } else {
          ImGui::TextDisabled("World pixels (%d, %d)", sprite->x(),
                              sprite->y());
        }
        break;
      }
      default:
        break;
    }
    ImGui::EndTooltip();
  }
}

void OverworldCanvasRenderer::DrawMapProperties() {
  if (editor_->MinishActive()) {
    editor_->DrawMinishProperties();
    return;
  }
  if (editor_->IsProjectTerrainMap(editor_->current_map_)) {
    if (ImGui::BeginChild("OverworldSidebar", ImVec2(0, 0),
                          ImGuiChildFlags_None))
      editor_->lyra_canvas_.DrawProperties(
          editor_->current_map_, editor_->game_state_, editor_->overworld_,
          editor_->undo_manager_);
    ImGui::EndChild();
    if (editor_->lyra_canvas_.entity_placement_active())
      editor_->show_entities_ = true;
    return;
  }
  // The Background Color and Subscreen Layers buttons open the same floating
  // editors the canvas context menu uses (drawn in OverworldEditor::Update).
  if (editor_->sidebar_) {
    // Update live hover only while the canvas owns the cursor. Leaving the
    // canvas must not clear the last valid selection (sidebar Pin needs it).
    const auto& hover_canvas = editor_->HoverOrActiveCanvas();
    if (editor_->tile_painting_ && editor_->overworld_.is_loaded() &&
        hover_canvas.IsMouseHovering()) {
      const float scale = hover_canvas.global_scale() > 0.0f
                              ? hover_canvas.global_scale()
                              : 1.0f;
      const ImVec2 mouse = hover_canvas.hover_mouse_pos();
      const ImVec2 canvas_pt(mouse.x / scale, mouse.y / scale);
      OverworldCanvasLayout hover_layout = editor_->GetCanvasLayout();
      if (hover_layout.IsSplitView()) {
        hover_layout =
            OverworldCanvasLayout(OverworldCanvasLayoutMode::kSingleWorld,
                                  editor_->unified_world_visibility_);
      }
      const auto wp = hover_layout.WorldLocalFromCanvas(
          canvas_pt, editor_->HoverOrActiveWorld());
      absl::StatusOr<cli::overworld::AreaTileLocation> location =
          absl::OutOfRangeError("Outside overworld canvas");
      if (wp) {
        const int tx =
            static_cast<int>(std::floor(wp->local_position.x / kTile16Size));
        const int ty =
            static_cast<int>(std::floor(wp->local_position.y / kTile16Size));
        const int map_id =
            OverworldCanvasLayout::MapIdFromLocal(wp->world, tx / 32, ty / 32);
        location = cli::overworld::LocateScreenTile(editor_->overworld_, map_id,
                                                    tx % 32, ty % 32);
      }
      if (location.ok()) {
        if (editor_->sidebar_->tile16_source_pick_mode() &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
          editor_->sidebar_->PickTile16ReferenceAt(
              location->map_id, location->area_x, location->area_y);
        } else {
          editor_->sidebar_->SetTile16ReferenceHover(
              location->map_id, location->area_x, location->area_y);
        }
      } else {
        editor_->sidebar_->ClearTile16ReferenceHover();
      }
    } else {
      editor_->sidebar_->ClearTile16ReferenceHover();
    }
    editor_->sidebar_->Draw(editor_->current_world_, editor_->current_map_,
                            editor_->current_map_lock_, editor_->game_state_,
                            editor_->show_custom_bg_color_editor_,
                            editor_->show_overlay_editor_,
                            editor_->dependencies_.project);
  }
}

void OverworldCanvasRenderer::DrawOverworldProperties() {
  if (!properties_initialized_) {
    for (int i = 0; i < 0x40; i++) {
      std::string area_graphics_str = absl::StrFormat(
          "%02hX", editor_->overworld_.overworld_map(i)->area_graphics());
      editor_->properties_canvas_
          .mutable_labels(OverworldEditor::OverworldProperty::LW_AREA_GFX)
          ->push_back(area_graphics_str);

      area_graphics_str = absl::StrFormat(
          "%02hX",
          editor_->overworld_.overworld_map(i + 0x40)->area_graphics());
      editor_->properties_canvas_
          .mutable_labels(OverworldEditor::OverworldProperty::DW_AREA_GFX)
          ->push_back(area_graphics_str);

      std::string area_palette_str = absl::StrFormat(
          "%02hX", editor_->overworld_.overworld_map(i)->area_palette());
      editor_->properties_canvas_
          .mutable_labels(OverworldEditor::OverworldProperty::LW_AREA_PAL)
          ->push_back(area_palette_str);

      area_palette_str = absl::StrFormat(
          "%02hX", editor_->overworld_.overworld_map(i + 0x40)->area_palette());
      editor_->properties_canvas_
          .mutable_labels(OverworldEditor::OverworldProperty::DW_AREA_PAL)
          ->push_back(area_palette_str);

      std::string sprite_gfx_str = absl::StrFormat(
          "%02hX", editor_->overworld_.overworld_map(i)->sprite_graphics(1));
      editor_->properties_canvas_
          .mutable_labels(OverworldEditor::OverworldProperty::LW_SPR_GFX_PART1)
          ->push_back(sprite_gfx_str);

      sprite_gfx_str = absl::StrFormat(
          "%02hX", editor_->overworld_.overworld_map(i)->sprite_graphics(2));
      editor_->properties_canvas_
          .mutable_labels(OverworldEditor::OverworldProperty::LW_SPR_GFX_PART2)
          ->push_back(sprite_gfx_str);

      sprite_gfx_str = absl::StrFormat(
          "%02hX",
          editor_->overworld_.overworld_map(i + 0x40)->sprite_graphics(1));
      editor_->properties_canvas_
          .mutable_labels(OverworldEditor::OverworldProperty::DW_SPR_GFX_PART1)
          ->push_back(sprite_gfx_str);

      sprite_gfx_str = absl::StrFormat(
          "%02hX",
          editor_->overworld_.overworld_map(i + 0x40)->sprite_graphics(2));
      editor_->properties_canvas_
          .mutable_labels(OverworldEditor::OverworldProperty::DW_SPR_GFX_PART2)
          ->push_back(sprite_gfx_str);

      std::string sprite_palette_str = absl::StrFormat(
          "%02hX", editor_->overworld_.overworld_map(i)->sprite_palette(1));
      editor_->properties_canvas_
          .mutable_labels(OverworldEditor::OverworldProperty::LW_SPR_PAL_PART1)
          ->push_back(sprite_palette_str);

      sprite_palette_str = absl::StrFormat(
          "%02hX", editor_->overworld_.overworld_map(i)->sprite_palette(2));
      editor_->properties_canvas_
          .mutable_labels(OverworldEditor::OverworldProperty::LW_SPR_PAL_PART2)
          ->push_back(sprite_palette_str);

      sprite_palette_str = absl::StrFormat(
          "%02hX",
          editor_->overworld_.overworld_map(i + 0x40)->sprite_palette(1));
      editor_->properties_canvas_
          .mutable_labels(OverworldEditor::OverworldProperty::DW_SPR_PAL_PART1)
          ->push_back(sprite_palette_str);

      sprite_palette_str = absl::StrFormat(
          "%02hX",
          editor_->overworld_.overworld_map(i + 0x40)->sprite_palette(2));
      editor_->properties_canvas_
          .mutable_labels(OverworldEditor::OverworldProperty::DW_SPR_PAL_PART2)
          ->push_back(sprite_palette_str);
    }
    properties_initialized_ = true;
  }

  ImGui::Text(tr("Area Gfx LW/DW"));
  editor_->properties_canvas_.UpdateInfoGrid(
      ImVec2(256, 256), 32, OverworldEditor::OverworldProperty::LW_AREA_GFX);
  ImGui::SameLine();
  editor_->properties_canvas_.UpdateInfoGrid(
      ImVec2(256, 256), 32, OverworldEditor::OverworldProperty::DW_AREA_GFX);
  ImGui::Separator();

  ImGui::Text(tr("Sprite Gfx LW/DW"));
  editor_->properties_canvas_.UpdateInfoGrid(
      ImVec2(256, 256), 32,
      OverworldEditor::OverworldProperty::LW_SPR_GFX_PART1);
  ImGui::SameLine();
  editor_->properties_canvas_.UpdateInfoGrid(
      ImVec2(256, 256), 32,
      OverworldEditor::OverworldProperty::DW_SPR_GFX_PART1);
  ImGui::SameLine();
  editor_->properties_canvas_.UpdateInfoGrid(
      ImVec2(256, 256), 32,
      OverworldEditor::OverworldProperty::LW_SPR_GFX_PART2);
  ImGui::SameLine();
  editor_->properties_canvas_.UpdateInfoGrid(
      ImVec2(256, 256), 32,
      OverworldEditor::OverworldProperty::DW_SPR_GFX_PART2);
  ImGui::Separator();

  ImGui::Text(tr("Area Pal LW/DW"));
  editor_->properties_canvas_.UpdateInfoGrid(
      ImVec2(256, 256), 32, OverworldEditor::OverworldProperty::LW_AREA_PAL);
  ImGui::SameLine();
  editor_->properties_canvas_.UpdateInfoGrid(
      ImVec2(256, 256), 32, OverworldEditor::OverworldProperty::DW_AREA_PAL);

  ImGui::Checkbox(tr("Show Gfx Group Editor"), &show_gfx_group_editor_);
  if (show_gfx_group_editor_) {
    gui::BeginWindowWithDisplaySettings("Gfx Group Editor",
                                        &show_gfx_group_editor_);
    editor_->status_ = editor_->gfx_group_editor_.Update();
    gui::EndWindowWithDisplaySettings();
  }
}

}  // namespace yaze::editor
