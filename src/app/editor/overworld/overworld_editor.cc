// Related header
#include "app/editor/overworld/overworld_editor.h"
#include <fstream>
#include <iterator>
#include <unordered_set>
#include "absl/strings/ascii.h"
#include "absl/strings/str_split.h"
#include "app/editor/editor_manager.h"
#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/resolved_graphics_context_view.h"
#include "app/editor/overworld/focused_palette_target.h"
#include "app/editor/overworld/formation_binding.h"
#include "app/editor/overworld/overworld_graphics_context.h"
#include "app/editor/overworld/overworld_map_status.h"
#include "app/editor/overworld/pencil_link.h"
#include "app/editor/overworld/scratch_workspace.h"
#include "app/editor/overworld/shape_presets.h"
#include "app/editor/overworld/ui/tiles/overworld_sheet_preview.h"
#include "app/editor/overworld/ui/tiles/scratch_space.h"
#include "app/editor/overworld/ui/tiles/shape_presets_view.h"
#include "app/editor/palette/palette_editor.h"
#include "nlohmann/json.hpp"
#include "rom/transaction.h"
#include "util/i18n/tr.h"
#include "util/platform_paths.h"
#include "util/rom_hash.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld_tile16_bank.h"

#ifndef IM_PI
#define IM_PI 3.14159265358979323846f
#endif

// C system headers
#include <cmath>
#include <cstddef>
#include <cstdint>

// C++ standard library headers
#include <algorithm>
#include <deque>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <ostream>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Third-party library headers
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "imgui/imgui.h"

// Project headers
#include "app/editor/core/undo_manager.h"
#include "app/editor/overworld/canvas/canvas_navigation_manager.h"
#include "app/editor/overworld/entity/entity.h"
#include "app/editor/overworld/entity/entity_operations.h"
#include "app/editor/overworld/entity/overworld_entity_renderer.h"
#include "app/editor/overworld/maps/map_properties.h"
#include "app/editor/overworld/maps/map_texture_coordinator.h"
#include "app/editor/overworld/maps/overworld_map_metadata.h"
#include "app/editor/overworld/overworld_undo_actions.h"
#include "app/editor/overworld/ui/debug/debug_window_card.h"
#include "app/editor/overworld/ui/navigation/overworld_sidebar.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
// Note: All overworld panels now self-register via REGISTER_PANEL macro:
// AreaGraphicsPanel, DebugWindowPanel, GfxGroupsPanel, MapPropertiesPanel,
// OverworldCanvasPanel, ScratchSpacePanel, Tile16EditorPanel, Tile16SelectorPanel,
// Tile8SelectorPanel, UsageStatisticsPanel, V3SettingsPanel, OverworldItemListPanel
#include "app/editor/menu/menu_shortcut_labels.h"
#include "app/editor/menu/status_bar.h"
#include "app/editor/overworld/tile16_editor.h"
#include "app/editor/overworld/ui/debug/usage_statistics_card.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/session/hack_manifest_save_validation.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/debug/performance/performance_profiler.h"
#include "app/gfx/render/tilemap.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/app/editor_layout.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/canvas/canvas_automation_api.h"
#include "app/gui/canvas/canvas_usage_tracker.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/popup_id.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/imgui_memory_editor.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "cli/handlers/game/overworld_tile16_refs.h"
#include "core/asar_wrapper.h"
#include "core/expanded_overworld_terrain_document.h"
#include "core/features.h"
#include "core/overworld_graphics_preview.h"
#include "core/project.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "util/file_util.h"
#include "util/hex.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/common.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/overworld/overworld_layout.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/overworld/tile16_metadata.h"
#include "zelda3/overworld/tile16_reuse_analyzer.h"
#include "zelda3/overworld/tile16_usage_index.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::zelda3 {
absl::StatusOr<std::vector<int>> ReadAllocationPatternBookReferences(
    const std::filesystem::path& path);
}
namespace yaze::editor {

namespace {

class LyraTerrainPaintAction final : public UndoAction {
 public:
  LyraTerrainPaintAction(uint16_t before, uint16_t after,
                         std::function<absl::Status(uint16_t)> apply)
      : before_(before), after_(after), apply_(std::move(apply)) {}
  absl::Status Undo() override { return apply_(before_); }
  absl::Status Redo() override { return apply_(after_); }
  std::string Description() const override { return "Paint Lyra A0 terrain"; }
  size_t MemoryUsage() const override { return sizeof(*this); }

 private:
  uint16_t before_;
  uint16_t after_;
  std::function<absl::Status(uint16_t)> apply_;
};

bool ItemIdentityMatchesForUndo(const zelda3::OverworldItem& lhs,
                                const zelda3::OverworldItem& rhs) {
  return lhs.id_ == rhs.id_ && lhs.room_map_id_ == rhs.room_map_id_ &&
         lhs.x_ == rhs.x_ && lhs.y_ == rhs.y_ && lhs.bg2_ == rhs.bg2_;
}

bool ItemSnapshotsEqual(const OverworldItemsSnapshot& lhs,
                        const OverworldItemsSnapshot& rhs) {
  if (lhs.items.size() != rhs.items.size()) {
    return false;
  }

  for (size_t i = 0; i < lhs.items.size(); ++i) {
    if (!ItemIdentityMatchesForUndo(lhs.items[i], rhs.items[i])) {
      return false;
    }
  }

  if (lhs.selected_item_identity.has_value() !=
      rhs.selected_item_identity.has_value()) {
    return false;
  }
  if (!lhs.selected_item_identity.has_value()) {
    return true;
  }

  return ItemIdentityMatchesForUndo(*lhs.selected_item_identity,
                                    *rhs.selected_item_identity);
}

}  // namespace

OverworldEditor::~OverworldEditor() {
  ResetMinish();
  ClearOverworldScratchUiState(this);
  ClearBrushBrowserUiState(this);
  RetireShapePresetThumbnails();
  if (palette_listener_id_ >= 0) {
    gfx::Arena::Get().UnregisterPaletteListener(palette_listener_id_);
    palette_listener_id_ = -1;
  }

  ow_map_canvas_.ClearContextMenuItems();
  split_left_canvas_.ClearContextMenuItems();
  split_right_canvas_.ClearContextMenuItems();
  current_gfx_canvas_.ClearContextMenuItems();
  blockset_canvas_.ClearContextMenuItems();
  graphics_bin_canvas_.ClearContextMenuItems();
  properties_canvas_.ClearContextMenuItems();
  scratch_canvas_.ClearContextMenuItems();

  // These store callbacks and raw pointers into the editor. Release them while
  // all editor-owned state is still alive rather than during member teardown.
  sidebar_.reset();
  map_properties_system_.reset();
}

int OverworldEditor::DisplayedMapCount() const {
  return IsProjectTerrainMap(0xA0) ? zelda3::kExpandedMapCount
                                   : overworld_.inspected_map_count();
}

bool OverworldEditor::IsProjectTerrainMap(int map_id) const {
  return lyra_canvas_.loaded() && overworld_.is_loaded() &&
         !overworld_.is_lyra_preview() && map_id >= 0xA0 && map_id < 0xC0;
}

int OverworldEditor::EditableTile16Count() const {
  if (lyra_canvas_.loaded())
    return zelda3::kNumTile16Individual;
  return zelda3::SavableTile16Count(overworld_.expanded_tile16());
}

bool OverworldEditor::NormalizeMapSelection(int& current_world,
                                            int& current_map, int map_count) {
  map_count = std::clamp(map_count, 1, zelda3::kExpandedMapCount);
  const int clamped_world = std::clamp(current_world, 0, 2);
  int normalized_map = current_map;
  if (normalized_map < 0 || normalized_map >= map_count) {
    normalized_map = std::min(
        OverworldCanvasLayout::WorldStartMap(clamped_world), map_count - 1);
  }

  const int normalized_world =
      OverworldCanvasLayout::ClampedWorldForMap(normalized_map);
  const bool changed =
      normalized_world != current_world || normalized_map != current_map;
  current_world = normalized_world;
  current_map = normalized_map;
  return changed;
}

void OverworldEditor::Initialize() {
  // Initialize renderer from dependencies
  renderer_ = dependencies_.renderer;

  gfx_group_editor_.SetHostSurfaceHint(
      "Gfx Groups: selection syncs with the Graphics editor for this ROM "
      "session "
      "(this surface uses its own preview canvases).");

  InitMapTextureCoordinator();

  // Initialize MapRefreshCoordinator (must be before callbacks that use it)
  InitMapRefreshCoordinator();

  if (rom_) {
    upgrade_system_ = std::make_unique<zelda3::OverworldUpgradeSystem>(*rom_);
  }
  entity_mutation_service_ = std::make_unique<EntityMutationService>(
      overworld_, &undo_manager_,
      [this](zelda3::Sprite* value) { NotifyEntityModified(value); });

  InitInteractionCoordinator();

  // Note: All WindowContent instances now self-register via REGISTER_PANEL macro
  // and use ContentRegistry::Context to access the current editor.
  // See comment at include section for the current set of view wrappers.

  // Original initialization code below:
  // Initialize MapPropertiesSystem with canvas and bitmap data
  // Initialize cards
  usage_stats_card_ = std::make_unique<UsageStatisticsCard>(&overworld_);
  debug_window_card_ = std::make_unique<DebugWindowCard>();

  map_properties_system_ = std::make_unique<MapPropertiesSystem>(
      &overworld_, rom_, &maps_bmp_, &ow_map_canvas_, &game_state_);

  // Set up refresh callbacks for MapPropertiesSystem
  map_properties_system_->SetRefreshCallbacks(
      [this](int map_id) { this->RefreshMapProperties(map_id); },
      [this]() { this->RefreshOverworldMap(); },
      [this](int map_id) -> absl::Status {
        return this->RefreshMapPalette(map_id);
      },
      [this]() -> absl::Status { return this->RefreshTile16Blockset(); },
      [this](int map_index) { this->ForceRefreshGraphics(map_index); });
  map_properties_system_->SetVisualEditCallback(
      [this](int map_id, OverworldPropertyField field) {
        if (!map_refresh_) {
          return;
        }
        const bool graphics =
            field == OverworldPropertyField::kAreaGraphics ||
            field == OverworldPropertyField::kAnimatedGraphics ||
            field == OverworldPropertyField::kCustomTileset ||
            field == OverworldPropertyField::kSpriteGraphics;
        const bool palette =
            field == OverworldPropertyField::kAreaPalette ||
            field == OverworldPropertyField::kMainPalette ||
            field == OverworldPropertyField::kSpritePalette ||
            field == OverworldPropertyField::kScreenColor ||
            field == OverworldPropertyField::kAreaSpecificBgColor;
        map_refresh_->RefreshOverworldVisualEdit(
            map_id, OverworldVisualDirtyKind::kArea, 0, graphics, palette);
      });
  map_properties_system_->SetMapSelectionCallback(
      [this](int map_index, bool respect_pin) {
        this->SelectMapForEditing(map_index, respect_pin);
      });
  map_properties_system_->SetPropertyEditCallback(
      [this](const OverworldPropertyEdit& edit) {
        return this->ApplyOverworldPropertyEdit(edit);
      });
  map_properties_system_->SetPropertyEditBatchCallback(
      [this](const std::vector<OverworldPropertyEdit>& edits,
             const std::string& description) {
        return this->ApplyOverworldPropertyEdits(edits, description);
      });
  map_properties_system_->SetResourceLabelEditCallback(
      [this](const std::string& type, int id, const std::string& label) {
        return this->RenameProjectResourceLabelWithUndo(type, id, label);
      });

  // Initialize OverworldSidebar
  sidebar_ = std::make_unique<OverworldSidebar>(&overworld_, rom_,
                                                map_properties_system_.get());

  // Initialize OverworldEntityRenderer for entity visualization
  entity_renderer_ =
      std::make_unique<OverworldEntityRenderer>(&overworld_, &ow_map_canvas_);
  flight_path_overlay_ = std::make_unique<FlightPathOverlay>();
  collision_overlay_ = std::make_unique<OverworldCollisionOverlay>();
  diagnostics_overlay_ = std::make_unique<OverworldDiagnosticsOverlay>();

  sidebar_->SetRenameLabelCallback(
      [this](const std::string& type, int id, const std::string& label) {
        return this->RenameProjectResourceLabelWithUndo(type, id, label);
      });

  // Initialize canvas navigation and drawing tools. The sidebar also renders
  // quick appearance fields above the canvas.
  toolbar_ = std::make_unique<OverworldToolbar>();
  toolbar_->on_story_changed = [this](int state) {
    SetPreviewStoryState(state);
  };
  sidebar_->on_story_changed = toolbar_->on_story_changed;
  lyra_canvas_.SetToastManager(dependencies_.toast_manager);
  lyra_canvas_.SetMapsChangedCallback([this](const std::vector<uint8_t>& maps) {
    for (uint8_t m : maps) {
      if (auto* map = overworld_.mutable_overworld_map(m)) {
        map->set_game_state(std::clamp(game_state_, 0, 2));
        map->LoadAreaGraphics();
      }
      this->ForceRefreshGraphics(m);
      (void)this->RefreshMapPalette(m);
      if (m < maps_bmp_.size()) {
        maps_bmp_[m].set_modified(true);
      }
      this->RefreshOverworldMapOnDemand(m);
    }
    if (all_gfx_loaded_) {
      (void)this->RefreshTile16Blockset();
    }
    this->MarkTile16UsageDirty();
    this->RefreshOverworldMap();
  });
  sidebar_->draw_project_tools = [this](int map_id, int& state) {
    lyra_canvas_.SetToastManager(dependencies_.toast_manager);
    if (lyra_canvas_.loaded() ||
        (map_id >= 0xA0 && map_id < 0xC0 && overworld_.is_loaded() &&
         rom::IsNativeSpecialOverworldLayout(
             overworld_.resolved_layout().lyra_layout))) {
      ImGui::Spacing();
      ImGui::Separator();
      lyra_canvas_.DrawProperties(map_id, state, overworld_, undo_manager_);
    }
    if (lyra_canvas_.entity_placement_active())
      show_entities_ = true;
  };

  // Read-only Sea Zora source inspector: jumps reuse existing editors.
  {
    OverworldSidebar::SeaZoraHooks sea_hooks;
    sea_hooks.graphics_source = [this]() -> const ProjectGraphicsSource* {
      return graphics_source_.get();
    };
    sea_hooks.graphics_preview_config_path = [this]() {
      return graphics_preview_config_path_;
    };
    sea_hooks.open_sheet = [this](int sheet_id) {
      const auto status = OpenSheetInGraphicsEditor(sheet_id, false);
      if (!status.ok() && dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(std::string(status.message()),
                                          ToastType::kError);
      }
    };
    sea_hooks.open_project_resource = [this](const std::string& resource_id) {
      auto status = OpenProjectGraphicsSource();
      if (status.ok() && graphics_source_) {
        // The id may be a preview-config path rather than a resource id.
        std::string target = resource_id;
        for (const auto& resource : graphics_source_->resources()) {
          if (resource.id == resource_id ||
              (!resource_id.empty() &&
               resource.source_path.size() >= resource_id.size() &&
               resource.source_path.compare(
                   resource.source_path.size() - resource_id.size(),
                   resource_id.size(), resource_id) == 0)) {
            target = resource.id;
            break;
          }
        }
        status = graphics_source_->SelectResource(target);
      }
      if (!status.ok() && dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(std::string(status.message()),
                                          ToastType::kError);
      }
    };
    sea_hooks.select_tile16 = [this](int tile) {
      RequestTile16Selection(tile);
    };
    sea_hooks.open_tile16_inventory = [this](int tile) {
      OpenTile16InventoryManager(tile);
    };
    sea_hooks.jump_to_map = [this](int map_id) {
      JumpToMap(map_id);
    };
    sea_hooks.focus_art_catalog = [this](const std::string& search) {
      CatalogTileBrowserFocusRequest request;
      request.search = search;
      RequestCatalogTileBrowserFocus(request);
      if (dependencies_.window_manager) {
        dependencies_.window_manager->OpenWindow(
            dependencies_.window_manager->GetActiveSessionId(),
            "graphics.sheet_browser_v2");
      }
    };
    sidebar_->SetSeaZoraHooks(std::move(sea_hooks));
  }
  toolbar_->can_open_minish = [this] {
    return MinishAvailable();
  };
  toolbar_->on_open_minish = [this] {
    EnterMinish();
  };
  toolbar_->minish_active = [this] {
    return MinishActive();
  };
  toolbar_->on_world_changed = [this](int world) {
    SwitchToWorld(world);
  };
  toolbar_->on_set_mode = [this](EditingMode mode) {
    if (canvas_renderer_) {
      canvas_renderer_->annotation_tool().Stop();
    }
    SetEditingMode(mode);
  };
  toolbar_->on_set_entity_mode = [this](EntityEditMode mode) {
    SetEntityEditMode(mode);
  };
  toolbar_->on_insert_item = [this]() {
    RequestItemInsertPopup(std::nullopt);
  };
  toolbar_->on_open_map_properties = [this]() {
    OpenMapPropertiesWindow();
  };
  toolbar_->can_annotate = [this]() {
    return canvas_renderer_ && canvas_renderer_->annotation_tool().has_store();
  };
  toolbar_->is_annotating = [this]() {
    return canvas_renderer_ && canvas_renderer_->annotation_tool().active();
  };
  toolbar_->on_toggle_annotate = [this]() {
    if (canvas_renderer_) {
      auto& tool = canvas_renderer_->annotation_tool();
      tool.set_active(!tool.active());
    }
  };
  toolbar_->get_open_annotation_count = [this]() {
    return canvas_renderer_
               ? canvas_renderer_->annotation_tool().OpenAnnotationCount()
               : 0;
  };
  toolbar_->are_annotation_notes_visible = [this]() {
    return canvas_renderer_ &&
           canvas_renderer_->annotation_tool().layer_visible();
  };
  toolbar_->on_toggle_annotation_notes = [this]() {
    if (canvas_renderer_) {
      auto& tool = canvas_renderer_->annotation_tool();
      tool.set_layer_visible(!tool.layer_visible());
    }
  };
  toolbar_->on_toggle_bg_subscreen = [this]() {
    ToggleBgSubscreenLayer();
  };
  toolbar_->is_bg_subscreen_enabled = [this]() {
    return bg_subscreen_layer_enabled();
  };
  toolbar_->on_toggle_fg_subscreen = [this]() {
    ToggleFgSubscreenLayer();
  };
  toolbar_->is_fg_subscreen_enabled = [this]() {
    return fg_subscreen_layer_enabled();
  };
  toolbar_->on_toggle_event_overlay_preview = [this]() {
    ToggleEventOverlayPreview();
  };
  toolbar_->is_event_overlay_preview_enabled = [this]() {
    return event_overlay_preview_enabled();
  };
  toolbar_->on_toggle_event_overlay_edit = [this]() {
    ToggleEventOverlayEditMode();
  };
  toolbar_->is_event_overlay_edit_mode = [this]() {
    return event_overlay_edit_mode();
  };
  toolbar_->on_toggle_grid = [this]() {
    ToggleGrid();
  };
  toolbar_->is_grid_visible = [this]() {
    return grid_visible();
  };
  toolbar_->on_toggle_entities = [this]() {
    ToggleEntityVisibility();
  };
  toolbar_->are_entities_visible = [this]() {
    return entities_visible();
  };
  toolbar_->on_toggle_flight_paths = [this]() {
    if (flight_path_overlay_) {
      flight_path_overlay_->ToggleVisible();
    }
  };
  toolbar_->is_flight_paths_visible = [this]() {
    return flight_path_overlay_ && flight_path_overlay_->visible();
  };
  toolbar_->on_toggle_fly_locations = [this]() {
    ToggleFlyLocations();
  };
  toolbar_->are_fly_locations_visible = [this]() {
    return fly_locations_visible();
  };
  toolbar_->on_toggle_diagnostics_overlay = [this]() {
    if (diagnostics_overlay_) {
      diagnostics_overlay_->Toggle();
    }
  };
  toolbar_->is_diagnostics_overlay_visible = [this]() {
    return diagnostics_overlay_ && diagnostics_overlay_->visible();
  };
  toolbar_->on_open_diagnostics_panel = [this]() {
    if (dependencies_.window_manager) {
      const size_t session_id =
          dependencies_.window_manager->GetActiveSessionId();
      dependencies_.window_manager->OpenWindow(session_id,
                                               OverworldPanelIds::kDiagnostics);
      dependencies_.window_manager->MarkWindowRecentlyUsed(
          OverworldPanelIds::kDiagnostics);
    }
  };
  toolbar_->on_toggle_player_overlap = [this]() {
    if (canvas_renderer_) {
      canvas_renderer_->TogglePlayerOverlap();
    }
  };
  toolbar_->is_player_overlap_enabled = [this]() {
    return canvas_renderer_ && canvas_renderer_->player_overlap_enabled();
  };
  toolbar_->can_toggle_player_overlap = [this]() {
    return canvas_renderer_ && canvas_renderer_->CanTogglePlayerOverlap();
  };
  toolbar_->on_zoom_in = [this]() {
    ZoomIn();
  };
  toolbar_->on_zoom_out = [this]() {
    ZoomOut();
  };
  toolbar_->on_zoom_fit = [this]() {
    ZoomToFit();
  };
  toolbar_->on_set_zoom = [this](float scale) {
    SetZoomScale(scale);
  };
  toolbar_->on_center_map = [this]() {
    CenterOverworldView();
  };
  toolbar_->get_zoom = [this]() {
    return ActiveOverworldCanvas().global_scale();
  };
  toolbar_->is_stride_repeat_mode = [this]() {
    return tile_painting_ && tile_painting_->is_stride_repeat_mode();
  };
  toolbar_->on_toggle_stride_repeat = [this]() {
    if (tile_painting_) {
      tile_painting_->ToggleBrushDragMode();
    }
  };
  toolbar_->get_layout_mode = [this]() {
    return canvas_layout_mode();
  };
  toolbar_->on_set_layout_mode = [this](OverworldCanvasLayoutMode mode) {
    SetCanvasLayoutMode(mode);
  };
  toolbar_->on_split_preset_lw_sw = [this]() {
    ApplySplitPresetLightSpecial();
  };
  toolbar_->on_split_preset_dw_sw = [this]() {
    ApplySplitPresetDarkSpecial();
  };
  toolbar_->is_split_lw_sw = [this]() {
    return IsSplitView() && split_view_.IsLightSpecialPreset();
  };
  toolbar_->is_split_dw_sw = [this]() {
    return IsSplitView() && split_view_.IsDarkSpecialPreset();
  };
  toolbar_->is_split_link_zoom = [this]() {
    return split_view_.link_zoom();
  };
  toolbar_->on_toggle_split_link_zoom = [this]() {
    SetSplitLinkZoom(!split_view_.link_zoom());
  };
  if (dependencies_.user_settings) {
    unified_world_visibility_ = OverworldWorldVisibility::FromMask(
        dependencies_.user_settings->prefs().overworld_unified_world_mask);
  }
  toolbar_->get_unified_worlds = [this]() {
    return unified_world_visibility_;
  };
  toolbar_->on_set_unified_worlds =
      [this](OverworldWorldVisibility visibility) {
        SetUnifiedWorldVisibility(visibility);
      };
  toolbar_->on_upgrade_rom_version = [this](int) {
    ImGui::OpenPopup("UpgradeROMVersion");
  };

  // Initialize OverworldCanvasRenderer for canvas and panel drawing
  canvas_renderer_ = std::make_unique<OverworldCanvasRenderer>(this);
  map_properties_system_->SetOpenMapPropertiesCallback(
      [this]() { OpenMapPropertiesWindow(); });
  map_properties_system_->SetContextNavigationCallbacks(
      [this]() { SetZoomScale(kOverworldDefaultZoom); }, [this]() { ZoomIn(); },
      [this]() { ZoomOut(); }, [this]() { ZoomToFit(); },
      [this]() { CenterOverworldView(); });
  map_properties_system_->SetContextViewToggles(
      {[this]() { return grid_visible(); }, [this]() { ToggleGrid(); }},
      {[this]() { return entities_visible(); },
       [this]() { ToggleEntityVisibility(); }},
      {[this]() { return overlay_preview_enabled(); },
       [this]() {
         const bool next = !overlay_preview_enabled();
         show_bg_subscreen_layer_ = next;
         show_fg_subscreen_layer_ = next;
       }});
  map_properties_system_->SetSubscreenViewToggles(
      {[this]() { return bg_subscreen_layer_enabled(); },
       [this]() { ToggleBgSubscreenLayer(); }},
      {[this]() { return fg_subscreen_layer_enabled(); },
       [this]() { ToggleFgSubscreenLayer(); }});
  map_properties_system_->SetEventOverlayControls(
      {[this]() { return event_overlay_preview_enabled(); },
       [this]() { ToggleEventOverlayPreview(); }},
      {[this]() { return event_overlay_edit_mode(); },
       [this]() { ToggleEventOverlayEditMode(); }},
      [this](const OverworldContextTarget& target) {
        return HasEventOverlayTileAtContext(target);
      },
      [this](const OverworldContextTarget& target) {
        return EraseEventOverlayTileFromContext(target);
      },
      [this](int) {
        if (canvas_renderer_) {
          canvas_renderer_->InvalidateOverlayLayers();
        }
      });
  map_properties_system_->SetFlyLocationViewToggle(
      {[this]() { return fly_locations_visible(); },
       [this]() { ToggleFlyLocations(); }});
  map_properties_system_->SetCurrentMapProvider(
      [this]() { return current_map_; });
  map_properties_system_->SetMapJumpCallback(
      [this](int map_id) { JumpToMap(map_id); });
  map_properties_system_->SetShortcutHintProvider(
      [this](const char* name) -> std::string {
        return dependencies_.shortcut_manager
                   ? dependencies_.shortcut_manager->GetDisplayString(name)
                   : std::string();
      });

  InitCanvasNavigationManager();
  InitTilePaintingManager();
  SetupCanvasAutomation();
}

void OverworldEditor::InitInteractionCoordinator() {
  OverworldCommandSink sink;
  sink.on_set_editor_mode = [this](EditingMode mode) {
    SetEditingMode(mode);
  };
  sink.on_set_entity_mode = [this](EntityEditMode mode) {
    SetEntityEditMode(mode);
  };
  sink.on_pick_tile_from_hover = [this]() {
    (void)PickTile16FromHoveredCanvas();
  };
  sink.on_duplicate_selected = [this]() {
    (void)DuplicateSelectedItem();
  };
  sink.on_nudge_selected = [this](int delta_x, int delta_y, bool shift_held) {
    (void)NudgeSelectedItem(delta_x * (shift_held ? 16 : 1),
                            delta_y * (shift_held ? 16 : 1));
  };
  sink.on_entity_context_menu = [this](zelda3::GameEntity* entity) {
    if (!dependencies_.window_manager)
      return;
    if (auto* workbench = static_cast<OverworldEntityWorkbench*>(
            dependencies_.window_manager->GetWindowContent(
                "overworld.entity_workbench"))) {
      workbench->OpenContextMenuFor(entity);
    }
  };
  sink.on_entity_double_click = [this](zelda3::GameEntity* entity) {
    if (!entity)
      return;
    switch (entity->entity_type_) {
      case zelda3::GameEntity::EntityType::kExit:
        this->jump_to_tab_ =
            static_cast<zelda3::OverworldExit*>(entity)->room_id_;
        break;
      case zelda3::GameEntity::EntityType::kEntrance:
        RequestJumpToEntrance(
            static_cast<zelda3::OverworldEntrance*>(entity)->entrance_id_);
        break;
      default:
        break;
    }
  };
  sink.can_edit_items = [this]() {
    return current_mode == EditingMode::MOUSE &&
           (entity_edit_mode_ == EntityEditMode::ITEMS ||
            (entity_edit_mode_ == EntityEditMode::NONE &&
             GetSelectedItem() != nullptr));
  };
  sink.on_reset_zoom_true_size = [this]() {
    SetZoomScale(kOverworldDefaultZoom);
  };
  sink.on_undo = [this]() {
    status_ = Undo();
  };
  sink.on_redo = [this]() {
    status_ = Redo();
  };
  interaction_coordinator_ =
      std::make_unique<OverworldInteractionCoordinator>(std::move(sink));
}

void OverworldEditor::InitTilePaintingManager() {
  TilePaintingDependencies deps;
  deps.ow_map_canvas = &ow_map_canvas_;
  deps.overworld = &overworld_;
  deps.maps_bmp = &maps_bmp_;
  deps.tile16_blockset = &tile16_blockset_;
  deps.current_tile16 = &current_tile16_;
  deps.selected_tile16_ids = &selected_tile16_ids_;
  deps.current_map = &current_map_;
  deps.current_world = &current_world_;
  deps.current_mode = &current_mode;
  deps.rom = rom_;

  TilePaintingCallbacks callbacks;
  callbacks.create_undo_point = [this](int map_id, int world, int x, int y,
                                       int old_tile_id) {
    this->CreateUndoPoint(map_id, world, x, y, old_tile_id);
  };
  callbacks.finalize_paint_operation = [this]() {
    this->FinalizePaintOperation();
  };
  callbacks.refresh_overworld_map_on_demand = [this](int map_index) {
    this->RefreshOverworldMapOnDemand(map_index);
  };
  callbacks.scroll_blockset_to_current_tile = [this]() {
    this->ScrollBlocksetCanvasToCurrentTile();
  };
  callbacks.request_tile16_selection = [this](int tile_id) {
    this->RequestTile16Selection(tile_id);
  };
  callbacks.select_map_for_editing = [this](int map_id) {
    if (map_id == current_map_) {
      return;
    }
    // Respects the pin and refreshes the Tile16 selector palette for the
    // newly selected map. A same-map stroke does not rebuild the atlas.
    SelectMapForEditing(map_id, true);
  };
  callbacks.is_project_tile = [this](int world, int x, int y) {
    return lyra_canvas_.loaded() && world == 2 && x >= 0 && x < 256 &&
           y >= 128 && y < 256;
  };
  callbacks.read_project_tile = [this](int world, int x,
                                       int y) -> absl::StatusOr<uint16_t> {
    if (!lyra_canvas_.loaded() || world != 2)
      return absl::FailedPreconditionError("Lyra terrain is unavailable");
    return lyra_canvas_.document()->tile(x, y - 128);
  };
  callbacks.paint_project_pattern = [this](const TileBrush& brush, int x, int y,
                                           int width, int height,
                                           bool finalize) {
    status_ = lyra_canvas_.PaintPattern(brush, x, y - 128, width, height,
                                        finalize, undo_manager_);
    return status_;
  };
  callbacks.finalize_project_paint = [this]() {
    lyra_canvas_.FinishStroke(undo_manager_);
  };
  callbacks.project_tile_atlas = [this](int map_id) -> const gfx::Bitmap* {
    return lyra_canvas_.loaded() ? &lyra_canvas_.MapAtlas(map_id) : nullptr;
  };
  callbacks.allocated_rows = [this](int world) {
    if (world == 2 && lyra_canvas_.loaded())
      return 8;
    return (std::clamp(overworld_.materialized_map_count() -
                           OverworldCanvasLayout::WorldStartMap(world),
                       0, kOverworldMapsPerWorld) +
            7) /
           8;
  };
  callbacks.canvas_layout = [this]() {
    return GetCanvasLayout();
  };
  callbacks.show_toast = [this](const std::string& message, ToastType type) {
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(message, type);
    }
  };
  callbacks.set_editing_mode = [this](EditingMode mode) {
    SetEditingMode(mode);
  };
  callbacks.cancel_entity_drag = [this]() {
    current_entity_ = nullptr;
    dragged_entity_ = nullptr;
    is_dragging_entity_ = false;
    dragged_entity_free_movement_ = false;
    editing_target_.reset();
    if (canvas_renderer_) {
      canvas_renderer_->CancelEntityDrag();
    }
  };
  callbacks.stop_annotations = [this]() {
    if (canvas_renderer_) {
      canvas_renderer_->annotation_tool().Stop();
    }
  };
  callbacks.sync_split_canvas_settings = [this]() {
    SyncSplitCanvasSettings();
  };
  callbacks.is_event_overlay_edit_mode = [this]() {
    return event_overlay_edit_mode_;
  };
  callbacks.is_event_overlay_preview_enabled = [this]() {
    return show_event_overlay_preview_;
  };
  callbacks.is_event_overlay_erase_tool = [this]() {
    return event_overlay_erase_tool_;
  };
  callbacks.paint_event_overlay_tile = [this](int world, int x, int y,
                                              uint16_t tile_id) {
    return PaintEventOverlayTileAtWorld(world, x, y, tile_id);
  };
  callbacks.erase_event_overlay_tile = [this](int world, int x, int y) {
    return EraseEventOverlayTileAtWorld(world, x, y);
  };
  callbacks.finalize_event_overlay_edit = [this]() {
    FinalizeEventOverlayEdit();
  };
  callbacks.lookup_event_overlay_tile = [this](int world, int x, int y) {
    return LookupEventOverlayTileAtWorld(world, x, y);
  };

  tile_painting_ = std::make_unique<TilePaintingManager>(deps, callbacks);
}

void OverworldEditor::InitCanvasNavigationManager() {
  CanvasNavigationContext ctx;
  ctx.ow_map_canvas = &ow_map_canvas_;
  ctx.overworld = &overworld_;
  ctx.rom = rom_;
  ctx.current_map = &current_map_;
  ctx.current_world = &current_world_;
  ctx.current_parent = &current_parent_;
  ctx.current_tile16 = &current_tile16_;
  ctx.hovered_map = &hovered_map_;
  ctx.current_mode = &current_mode;
  ctx.current_map_lock = &current_map_lock_;
  ctx.is_dragging_entity = &is_dragging_entity_;
  ctx.maps_bmp = &maps_bmp_;
  ctx.tile16_blockset = &tile16_blockset_;
  ctx.blockset_selector = &blockset_selector_;

  CanvasNavigationCallbacks callbacks;
  callbacks.displayed_map_count = [this]() {
    return DisplayedMapCount();
  };
  callbacks.is_project_terrain_map = [this](int map_id) {
    return IsProjectTerrainMap(map_id);
  };
  callbacks.editable_tile16_count = [this]() {
    return EditableTile16Count();
  };
  callbacks.refresh_overworld_map = [this]() {
    this->RefreshOverworldMap();
  };
  callbacks.refresh_tile16_blockset = [this]() -> absl::Status {
    return this->RefreshTile16Blockset();
  };
  callbacks.ensure_map_texture = [this](int map_index) {
    this->EnsureMapTexture(map_index);
  };
  callbacks.select_map_for_editing = [this](int map_index, bool respect_pin) {
    this->SelectMapForEditing(map_index, respect_pin);
  };
  callbacks.pick_tile16_from_hovered_canvas = [this]() -> bool {
    return this->PickTile16FromHoveredCanvas();
  };
  callbacks.is_entity_hovered = [this]() -> bool {
    return (entity_renderer_ &&
            entity_renderer_->hovered_entity() != nullptr) ||
           (flight_path_overlay_ && flight_path_overlay_->IsCapturingPointer());
  };
  callbacks.open_map_properties = [this]() {
    OpenMapPropertiesWindow();
  };
  callbacks.canvas_layout = [this]() {
    return GetCanvasLayout();
  };

  canvas_nav_ = std::make_unique<CanvasNavigationManager>();
  canvas_nav_->Initialize(ctx, callbacks);

  InitSplitPaneNavigation(OverworldSplitPane::kLeft);
  InitSplitPaneNavigation(OverworldSplitPane::kRight);
}

void OverworldEditor::InitSplitPaneNavigation(OverworldSplitPane pane) {
  const size_t idx = pane == OverworldSplitPane::kLeft ? 0u : 1u;
  CanvasNavigationContext ctx;
  ctx.ow_map_canvas = &split_pane_canvas(pane);
  ctx.overworld = &overworld_;
  ctx.rom = rom_;
  ctx.current_map = &split_view_.mutable_pane(pane).map_id;
  ctx.current_world = &split_view_.mutable_pane(pane).world;
  ctx.current_parent = &split_pane_parents_[idx];
  ctx.current_tile16 = &current_tile16_;
  ctx.hovered_map = &split_pane_hovered_maps_[idx];
  ctx.current_mode = &current_mode;
  ctx.current_map_lock = &current_map_lock_;
  ctx.is_dragging_entity = &is_dragging_entity_;
  ctx.maps_bmp = &maps_bmp_;
  ctx.tile16_blockset = &tile16_blockset_;
  ctx.blockset_selector = &blockset_selector_;

  CanvasNavigationCallbacks callbacks;
  callbacks.displayed_map_count = [this]() {
    return DisplayedMapCount();
  };
  callbacks.is_project_terrain_map = [this](int map_id) {
    return IsProjectTerrainMap(map_id);
  };
  callbacks.editable_tile16_count = [this]() {
    return EditableTile16Count();
  };
  callbacks.refresh_overworld_map = [this]() {
    this->RefreshOverworldMap();
  };
  callbacks.refresh_tile16_blockset = [this]() -> absl::Status {
    return this->RefreshTile16Blockset();
  };
  callbacks.ensure_map_texture = [this](int map_index) {
    this->EnsureMapTexture(map_index);
  };
  callbacks.select_map_for_editing = [this, pane](int map_index,
                                                  bool respect_pin) {
    if (respect_pin && current_map_lock_) {
      return;
    }
    if (respect_pin && pane != split_view_.active_pane()) {
      return;
    }
    if (pane != split_view_.active_pane()) {
      this->ActivateSplitPane(pane);
    }
    this->SelectMapForEditing(map_index, respect_pin);
  };
  callbacks.pick_tile16_from_hovered_canvas = [this, pane]() -> bool {
    if (!tile_painting_) {
      return false;
    }
    tile_painting_->SetTargetContext(&split_pane_canvas(pane),
                                     &split_view_.mutable_pane(pane).world,
                                     &split_view_.mutable_pane(pane).map_id,
                                     /*transfer_selection=*/false);
    const bool picked = this->PickTile16FromHoveredCanvas();
    if (IsSplitView() && pane != split_view_.active_pane()) {
      const auto active = split_view_.active_pane();
      tile_painting_->SetTargetContext(&split_pane_canvas(active),
                                       &split_view_.mutable_pane(active).world,
                                       &split_view_.mutable_pane(active).map_id,
                                       /*transfer_selection=*/false);
    }
    return picked;
  };
  callbacks.is_entity_hovered = [this]() -> bool {
    return (entity_renderer_ &&
            entity_renderer_->hovered_entity() != nullptr) ||
           (flight_path_overlay_ && flight_path_overlay_->IsCapturingPointer());
  };
  callbacks.open_map_properties = [this, pane]() {
    ActivateSplitPane(pane);
    OpenMapPropertiesWindow();
  };
  callbacks.canvas_layout = [this]() {
    return OverworldCanvasLayout(OverworldCanvasLayoutMode::kSplitView,
                                 unified_world_visibility_);
  };

  auto nav = std::make_unique<CanvasNavigationManager>();
  nav->Initialize(ctx, callbacks);
  if (pane == OverworldSplitPane::kLeft) {
    split_left_nav_ = std::move(nav);
  } else {
    split_right_nav_ = std::move(nav);
  }
}

void OverworldEditor::SetCurrentEntity(zelda3::GameEntity* entity) {
  current_entity_ = entity;
  if (!entity) {
    selected_item_identity_.reset();
    return;
  }
  if (entity->entity_type_ == zelda3::GameEntity::EntityType::kItem) {
    selected_item_identity_ = *static_cast<zelda3::OverworldItem*>(entity);
  } else {
    selected_item_identity_.reset();
  }
}

void OverworldEditor::NotifyEntityModified(zelda3::GameEntity* entity) {
  if (rom_) {
    rom_->set_dirty(true);
  }
  InvalidateDiagnosticsCache(entity ? entity->map_id_ : -1);
}

absl::Status OverworldEditor::CheckRomReplacement(
    const Rom& replacement) const {
  if (lyra_canvas_.dirty())
    return absl::FailedPreconditionError(
        "Save the Lyra terrain draft before replacing ROM data");
  const auto layout = replacement.InspectLyraLayout();
  if (!overworld_.is_loaded() ||
      (!is_lyra_preview() &&
       (layout.presence == rom::LyraLayoutPresence::kAbsent ||
        (layout.presence == rom::LyraLayoutPresence::kValid &&
         rom::IsNativeSpecialOverworldLayout(layout)))) ||
      (is_lyra_preview() &&
       util::ComputeSha1Hex(replacement.data(), replacement.size()) ==
           lyra_loaded_rom_sha1_)) {
    return absl::OkStatus();
  }
  return absl::FailedPreconditionError(
      "Lyra canvas session replacement requires a fresh editor session");
}

absl::Status OverworldEditor::Load() {
  GetPencilLink().revoke(this);
  if (minish_ && minish_->dirty())
    return absl::FailedPreconditionError(
        "Save the Minish terrain draft before reloading");
  gfx::ScopedTimer timer("OverworldEditor::Load");
  if (graphics_source_ && graphics_source_->any_dirty())
    return absl::FailedPreconditionError(
        "Publish project graphics before reloading overworld data");

  LOG_DEBUG("OverworldEditor", "Loading overworld.");
  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (entity_renderer_) {
    entity_renderer_->ReloadFlyLocations(*rom_, dependencies_.project);
  }
  if (lyra_canvas_.dirty()) {
    return absl::FailedPreconditionError(
        "Save the Lyra terrain draft before reloading overworld data");
  }
  const auto lyra = rom_->InspectLyraLayout();
  if (lyra.presence == rom::LyraLayoutPresence::kInvalid) {
    return absl::FailedPreconditionError(
        "Invalid Lyra descriptor; overworld loading refused");
  }
  if (lyra.has_stale_crcs() && dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(
        "Special-overworld CRCs are stale (ROM edited by another tool). "
        "Saving will reseal them.",
        ToastType::kWarning);
  }
  if (overworld_.is_loaded() && overworld_.is_lyra_preview() &&
      lyra.presence == rom::LyraLayoutPresence::kValid &&
      util::ComputeSha1Hex(rom_->data(), rom_->size()) ==
          lyra_loaded_rom_sha1_) {
    // The manager may call Load again after restoring the same ROM bytes.
    // Keep the bound maps, descriptor pointer, textures and undo state.
    return absl::OkStatus();
  }
  if (overworld_.is_loaded() &&
      ((lyra.presence == rom::LyraLayoutPresence::kValid &&
        lyra.revision < 3) ||
       overworld_.is_lyra_preview())) {
    return absl::FailedPreconditionError(
        "Lyra canvas session replacement requires a fresh editor session");
  }
  pending_entity_insertion_.reset();
  current_entity_ = nullptr;
  dragged_entity_ = nullptr;
  is_dragging_entity_ = false;
  dragged_entity_free_movement_ = false;
  editing_target_.reset();
  item_placement_armed_ = false;
  if (canvas_renderer_) {
    canvas_renderer_->CancelEntityDrag();
    canvas_renderer_->InvalidateOverlayLayers();
    canvas_renderer_->InvalidateEventOverlayLayers();
  }
  pending_event_overlay_map_id_.reset();
  event_overlay_edit_mode_ = false;
  event_overlay_erase_tool_ = false;
  ow_map_canvas_.ClearContextMenuItems();
  split_left_canvas_.ClearContextMenuItems();
  split_right_canvas_.ClearContextMenuItems();
  split_pane_hovered_maps_ = {{-1, -1}};

  if (dependencies_.window_manager) {
    dependencies_.window_manager->RegisterPanelAlias("overworld.debug_window",
                                                     "overworld.debug");
  }

  graphics_source_.reset();
  graphics_source_project_ = nullptr;
  graphics_import_applied_ = false;
  graphics_import_asset_.reset();
  graphics_import_plan_.reset();
  graphics_source_open_ = false;

  // Clear undo/redo state when loading new ROM data
  ResetMinish();
  current_paint_operation_.reset();
  undo_manager_.Clear();
  // Proposals were offered against the previous ROM data; accepting one
  // here would bypass proposal.offer's ROM identity check.
  live_proposals_.Clear();
  CancelScreenColorEdit();
  if (sidebar_)
    sidebar_->InvalidateTile16ReferenceContext();

  RETURN_IF_ERROR(LoadGraphics());
  LoadTile16Protection();
  LoadDefaultTile16Catalog();
  LoadDefaultTerrainCatalog();
  tile16_bound_world_bank_ = -1;
  if (overworld_.is_lyra_preview()) {
    lyra_loaded_rom_sha1_ = util::ComputeSha1Hex(rom_->data(), rom_->size());
    all_gfx_loaded_ = true;
    tile16_editor_.set_editable_tile16_count(EditableTile16Count());
    tile16_usage_maps_dirty_ = true;
    tile16_usage_asm_dirty_ = true;
    NoteTile16GraphicsBaseline();
    return absl::OkStatus();
  }
  // Bind the active world's Tile16 table (shared $3D:8000 or OOST v1 World-1
  // $5A:8000) plus page-local override routing.
  SyncTile16EditorWorldBinding();
  tile16_editor_.BindPageOverrides(&overworld_,
                                   [this]() { return current_map_; });
  RETURN_IF_ERROR(
      tile16_editor_.Initialize(tile16_blockset_bmp_, current_gfx_bmp_,
                                *overworld_.mutable_all_tiles_types()));
  tile16_editor_.ClearCollisionTypes();
  const auto collision_types = overworld_.GetTile8CollisionTypes(current_map_);
  if (collision_types.ok()) {
    tile16_editor_.SetCollisionTypes(*collision_types);
  } else {
    LOG_WARN("OverworldEditor", "Collision labels unavailable: %s",
             collision_types.status().ToString().c_str());
  }

  // CRITICAL FIX: Initialize tile16 editor with the correct overworld palette
  tile16_editor_.set_palette(palette_);
  tile16_editor_.SetRom(rom_);
  tile16_editor_.set_on_current_tile_changed(
      [this](int id) { current_tile16_ = id; });
  tile16_editor_.SetOpenGraphicsForQuadrant(
      [this](int tile16_id, int quadrant) {
        return OpenGraphicsForTile16Quadrant(tile16_id, quadrant);
      });
  tile16_editor_.SetHoverDetailProvider([this](int tile_id) -> std::string {
    const auto& snapshot = tile16_usage_snapshot();
    if (!snapshot.ready()) {
      const int count = GetTile16UsageCount(tile_id);
      if (count <= 0) {
        return {};
      }
      return absl::StrFormat("Placed %d times (%s)", count,
                             GetTile16ScopeLabel());
    }
    const auto classification = ClassifyTile16Slot(snapshot, tile_id);
    if (classification.slot_class == Tile16SlotClass::kUnused) {
      return Tile16UnusedSourceText(snapshot);
    }
    std::string line =
        absl::StrFormat("Placed %d times", classification.map_uses);
    if (classification.asm_referenced) {
      line += " · overlay/ASM";
    }
    return line;
  });
  {
    Tile16Editor::Services services;
    services.usage_snapshot = [this]() -> const Tile16UsageSnapshot& {
      return tile16_usage_snapshot();
    };
    services.maps_using_current = [this]() {
      return Tile16MapsUsing(current_tile16_);
    };
    services.jump_to_map = [this](int map_id) {
      JumpToMap(map_id);
    };
    services.open_tile8_sheet = [this](int tile8_id) {
      return OpenTile8InGraphicsEditor(tile8_id);
    };
    services.describe_tile8 = [this](int tile8_id) {
      return DescribeTile8Source(tile8_id);
    };
    services.sync_graphics_preview = [this]() {
      return SyncTile16PreviewWithGraphics();
    };
    services.notify_cloned = [this](int source, int dest) {
      RequestTile16Selection(dest);
      if (dependencies_.toast_manager) {
        const int world = current_world_id();
        const char* bank_label =
            (overworld_.is_loaded() &&
             overworld_.HasDedicatedWorldTile16(world))
                ? (world == 1 ? "OOST W1 DW"
                              : (world == 2 ? "OOST W2 Sp" : "OOST W0 LW"))
                : "Shared W0";
        dependencies_.toast_manager->Show(
            absl::StrFormat("Cloned Tile16 0x%03X -> free safe 0x%03X (%s)",
                            source, dest, bank_label),
            ToastType::kSuccess);
      }
    };
    services.usage_filter = [this]() {
      return tile16_usage_filter_;
    };
    services.set_usage_filter = [this](Tile16UsageFilter filter) {
      SetTile16UsageFilter(filter);
    };
    services.select_tile = [this](int tile_id) -> absl::Status {
      // A New request encodes its expected source outside the tile ID range.
      if (tile_id <= -0x10000 && tile_id > -0x11000) {
        const int source = -0x10000 - tile_id;
        if (source != current_tile16_ ||
            source != tile16_editor_.current_tile16())
          return absl::FailedPreconditionError("Select the source tile again.");
        return CloneTile16ToFirstUnused();
      }
      if (tile_id < 0 || tile_id >= EditableTile16Count()) {
        return absl::OutOfRangeError(
            absl::StrFormat("Tile16 0x%03X out of range", tile_id));
      }
      RequestTile16Selection(tile_id);
      return absl::OkStatus();
    };
    services.active_bank_label = [this]() -> std::string {
      const int world = current_world_id();
      if (overworld_.is_loaded() && overworld_.HasDedicatedWorldTile16(world)) {
        static constexpr const char* kWorldShort[] = {"W0 LW", "W1 DW",
                                                      "W2 Sp"};
        return absl::StrFormat("OOST %s", kWorldShort[std::clamp(world, 0, 2)]);
      }
      return "Shared W0";
    };
    tile16_editor_.SetServices(std::move(services));
  }

  tile16_editor_.set_on_document_changed(
      [this](const std::vector<Tile16Commit>&) {
        MarkTile16UsageDirty();
        if (map_refresh_) {
          map_refresh_->InvalidateTile16Definitions();
          RefreshOverworldMap();
          status_ = RefreshTile16Blockset();
        }
      });

  // Set up entity insertion callback for MapPropertiesSystem
  if (map_properties_system_) {
    map_properties_system_->SetEntityCallbacks(
        [this](const std::string& entity_type,
               const OverworldContextTarget& target) {
          HandleEntityInsertion(entity_type, target);
        });

    // Set up tile16 edit callback for context menu in MOUSE mode
    map_properties_system_->SetTile16SampleCallback(
        [this](const OverworldContextTarget& target) {
          return SampleContextTile16(target);
        });
    map_properties_system_->SetTile16EditCallback(
        [this](const OverworldContextTarget& target) {
          HandleTile16Edit(target);
        });
    map_properties_system_->SetTile16GraphicsCallback(
        [this](const OverworldContextTarget& target) {
          status_ = OpenGraphicsForContextTile16(target);
        });
    map_properties_system_->SetTile16GraphicsLiveCallback(
        [this](const OverworldContextTarget& target) {
          status_ = OpenGraphicsForContextTile16Live(target);
        });
    map_properties_system_->SetAreaPaletteEditCallback(
        [this](const OverworldContextTarget& target) {
          status_ = OpenAreaPaletteForContext(target);
        });
    map_properties_system_->SetSelectionPresetCallbacks(
        [this]() {
          const auto* brush = selection_brush();
          return brush != nullptr && brush->valid();
        },
        [this]() { RequestSavePresetFromSelection(); });
  }

  ASSIGN_OR_RETURN(entrance_tiletypes_, zelda3::LoadEntranceTileTypes(rom_));

  // Register as palette listener to refresh graphics when palettes change
  if (palette_listener_id_ < 0) {
    palette_listener_id_ = gfx::Arena::Get().RegisterPaletteListener(
        [this](const std::string& group_name, int palette_index) {
          if (!gfx::PaletteManager::Get().IsManaging(game_data_) ||
              !all_gfx_loaded_ || !map_refresh_) {
            return;
          }
          status_ =
              map_refresh_->RefreshPaletteUsers(group_name, palette_index);
        });
    LOG_DEBUG("OverworldEditor", "Registered as palette listener (ID: %d)",
              palette_listener_id_);
  }

  all_gfx_loaded_ = true;

  if (rom::IsNativeSpecialOverworldLayout(lyra)) {
    // Native terrain belongs to the ROM document. An old sidecar must not
    // replace that data during ordinary loading.
    lyra_canvas_.Reset();
    lyra_canvas_status_ = absl::OkStatus();
  } else {
    lyra_canvas_status_ = lyra_canvas_.Load(TerrainProject(), overworld_);
  }
  if (flight_path_overlay_) {
    flight_path_overlay_->SyncWithProject(dependencies_.project);
  }
  InvalidateDiagnosticsCache(-1);
  tile16_editor_.set_editable_tile16_count(EditableTile16Count());
  if (IsProjectTerrainMap(0xA0)) {
    SelectMapForEditing(0xA0, false);
    hovered_map_ = -1;
    if (auto* nav = ActiveCanvasNav()) {
      nav->SuspendHoverFollowUntilMouseMoves();
      nav->CenterOnMap(0xA0);
    }
  }

  auto scratch_status = LoadScratchPad();
  if (!scratch_status.ok()) {
    LOG_WARN("OverworldEditor", "Failed to load scratch pad: %s",
             std::string(scratch_status.message()).c_str());
  }

  auto presets_status = LoadShapePresets();
  if (!presets_status.ok()) {
    LOG_WARN("OverworldEditor", "Failed to load shape presets: %s",
             std::string(presets_status.message()).c_str());
  }

  tile16_usage_maps_dirty_ = true;
  tile16_usage_asm_dirty_ = true;
  NoteTile16GraphicsBaseline();

  if (pending_tile16_selection_after_gfx_) {
    const int pending = *pending_tile16_selection_after_gfx_;
    pending_tile16_selection_after_gfx_.reset();
    RequestTile16Selection(pending);
  }

  return absl::OkStatus();
}

void OverworldEditor::SetPreviewStoryState(int state) {
  state = std::clamp(state, 0, 2);
  if (state == game_state_)
    return;
  if (current_entity_ && current_entity_->entity_type_ ==
                             zelda3::GameEntity::EntityType::kSprite) {
    SetCurrentEntity(nullptr);
  }
  game_state_ = state;
  overworld_.set_game_state(state);
  for (int id = 0; id < overworld_.materialized_map_count(); ++id) {
    if (auto* map = overworld_.mutable_overworld_map(id)) {
      map->set_game_state(state);
      ForceRefreshGraphics(id);
    }
  }
  if (all_gfx_loaded_) {
    RefreshOverworldMap();
    status_.Update(RefreshTile16Blockset());
  }
}

void OverworldEditor::RefreshMapsForSheetEdits() {
  overworld_.set_game_state(game_state_);
  bool refresh_selection = false;
  for (int map = 0; map < overworld_.materialized_map_count(); ++map) {
    auto* overworld_map = overworld_.mutable_overworld_map(map);
    if (overworld_map != nullptr) {
      overworld_map->set_game_state(std::clamp(game_state_, 0, 2));
    }
    // A map already marked for refresh waits for its rebuild, which records
    // the new sheet revisions; marking it again every frame would keep
    // clearing the blockset cache.
    if (overworld_map != nullptr && !maps_bmp_[map].modified() &&
        overworld_map->SourceSheetsChanged()) {
      ForceRefreshGraphics(map);
      refresh_selection |= map == current_map_;
    }
  }
  if (refresh_selection) {
    // Keep the selected map, Tile16 thumbnails and pixel-source metadata in
    // agreement even when the map canvas is closed. Other maps refresh lazily.
    RefreshOverworldMapOnDemand(current_map_);
    status_.Update(RefreshTile16Blockset());
  }
}

absl::Status OverworldEditor::Update() {
  auto& link = GetPencilLink();
  if (link.editor == this) {
    if (!link.active() || link.nav != ActiveCanvasNav() ||
        !GetCanvasLayout().IsUnified() ||
        unified_world_visibility().Mask() != 5)
      link.revoke(this);
    else
      link.blocked = map_tile_save_transaction_open_ || is_lyra_preview() ||
                     selection_brush() || scratch_select_active_;
  }
  status_ = absl::OkStatus();
  // Focused palette markers learn here when a native Undo vacated their step.
  if (palette_history_link_) {
    palette_history_link_->Observe();
  }
  if (minish_active_ && !MinishAvailable())
    LeaveMinish();

  // Safety check: Ensure ROM is loaded and graphics are ready
  if (!rom_ || !rom_->is_loaded()) {
    gui::DrawEmptyState(gui::EmptyNoRom());
    return absl::OkStatus();
  }

  if (!all_gfx_loaded_) {
    gui::DrawEmptyState(gui::EmptyLoading("Loading overworld graphics…"));
    return absl::OkStatus();
  }

  if (overworld_.is_lyra_preview()) {
    NormalizeCurrentSelectionState();
    ProcessDeferredTextures();
    return status_;
  }

  NormalizeCurrentSelectionState();
  status_.Update(SyncProjectGraphicsPreview());

  DrawProjectGraphicsSource();

  // Process deferred textures for smooth loading
  ProcessDeferredTextures();

  // Show unsaved shared assignments and pixels in maps using those sources.
  RefreshMapsForSheetEdits();

  DrawSaveShapePresetModal();

  // Early return if window_manager is not available
  // (panels won't be drawn without it, so no point continuing)
  if (!dependencies_.window_manager) {
    return status_;
  }

  if (overworld_canvas_fullscreen_) {
    return status_;
  }

  // ===========================================================================
  // Main Overworld Canvas
  // ===========================================================================
  // The panels (Tile16 Selector, Area Graphics, etc.) are now managed by
  // WindowContent/WorkspaceWindowManager and drawn automatically. This section only
  // handles the main canvas and toolbar.

  // ===========================================================================
  // Non-Panel Windows (not managed by WindowContent system)
  // ===========================================================================
  // These are separate feature windows, not part of the panel system

  // Custom Background Color Editor
  if (show_custom_bg_color_editor_) {
    ImGui::SetNextWindowSize(ImVec2(400, 500), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(ICON_MD_FORMAT_COLOR_FILL " Background Color",
                     &show_custom_bg_color_editor_)) {
      if (rom_->is_loaded() && overworld_.is_loaded() &&
          !IsProjectTerrainMap(current_map_) && map_properties_system_) {
        map_properties_system_->DrawCustomBackgroundColorEditor(
            current_map_, show_custom_bg_color_editor_);
      }
    }
    ImGui::End();
  }

  // Subscreen Layers Editor (Background & Foreground layers)
  if (show_overlay_editor_) {
    ImGui::SetNextWindowSize(ImVec2(500, 450), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(ICON_MD_LAYERS " Subscreen Layers###OverlayEditor",
                     &show_overlay_editor_)) {
      if (rom_->is_loaded() && overworld_.is_loaded() &&
          !IsProjectTerrainMap(current_map_) && map_properties_system_) {
        map_properties_system_->DrawOverlayEditor(current_map_,
                                                  show_overlay_editor_);
      }
    }
    ImGui::End();
  }

  // Note: Tile16 Editor is now managed as an WindowContent (Tile16EditorPanel)
  // It uses UpdateAsPanel() which provides a context menu instead of MenuBar

  if (auto* workbench = GetWorkbench()) {
    workbench->ProcessPendingInsertion(entity_mutation_service_.get());
    workbench->DrawPopups();
  }

  if (ImGui::BeginPopupModal("UpgradeROMVersion", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text(ICON_MD_UPGRADE " Upgrade ROM to ZSCustomOverworld");
    ImGui::Separator();
    ImGui::TextWrapped(
        tr("This will apply the ZSCustomOverworld ASM patch to your ROM,\n"
           "enabling advanced overworld features."));
    ImGui::Separator();

    const uint8_t current_version =
        rom_ != nullptr ? (*rom_)[zelda3::OverworldCustomASMHasBeenApplied]
                        : 0xFF;
    ImGui::Text(tr("Current Version: %s"),
                current_version == 0xFF
                    ? "Vanilla"
                    : absl::StrFormat("v%d", current_version).c_str());

    ImGui::RadioButton(tr("v3 (Wide/tall areas and per-area graphics)"),
                       &upgrade_target_version_, 3);
    ImGui::TextWrapped(
        tr("Preserves supported vanilla/v2 map layouts. Existing optional "
           "features are retained; new optional features stay disabled until "
           "their data is authored. Native special-overworld expansion and "
           "project graphics sources are separate capabilities."));

    ImGui::Separator();

    if (ImGui::Button(ICON_MD_CHECK " Apply Upgrade", ImVec2(150.0f, 0.0f))) {
      auto upgrade_status =
          upgrade_system_ != nullptr
              ? upgrade_system_->ApplyZSCustomOverworldASM(
                    upgrade_target_version_)
              : absl::FailedPreconditionError("Upgrade system not initialized");
      if (upgrade_status.ok()) {
        status_ = Clear();
        if (status_.ok()) {
          status_ = Load();
        }
        if (status_.ok()) {
          ImGui::CloseCurrentPopup();
        }
      } else {
        LOG_ERROR("OverworldEditor", "Upgrade failed: %s",
                  upgrade_status.message().data());
      }
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_CANCEL " Cancel", ImVec2(150.0f, 0.0f))) {
      ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
  }

  // ===========================================================================
  // Centralized Entity Interaction Logic (extracted to dedicated method)
  // ===========================================================================
  zelda3::GameEntity* hovered_entity =
      entity_renderer_ ? entity_renderer_->hovered_entity() : nullptr;
  if (interaction_coordinator_ && !MinishActive()) {
    interaction_coordinator_->Update(hovered_entity);
  }

  return absl::OkStatus();
}

void OverworldEditor::DrawOverworldCanvas() {
  NormalizeCurrentSelectionState();

  if (canvas_renderer_) {
    canvas_renderer_->DrawOverworldCanvas();
  }
}

absl::Status OverworldEditor::PrepareProjectSave() {
  if (graphics_source_ && graphics_source_->any_dirty())
    return absl::FailedPreconditionError(
        "Publish project graphics before Save Project");
  FinishScratchEdit("Edit scratch layout");
  RETURN_IF_ERROR(FlushScratchPadIfDirty());
  RETURN_IF_ERROR(SaveShapePresetAssets());
  lyra_canvas_.FinishStroke(undo_manager_);
  RETURN_IF_ERROR(PrepareMinishProjectSave(TerrainProject()));
  return lyra_canvas_.Save(TerrainProject(), overworld_);
}

absl::Status OverworldEditor::CreateLyraTerrain() {
  if (rom::IsNativeSpecialOverworldLayout(
          overworld_.resolved_layout().lyra_layout))
    return absl::FailedPreconditionError(
        "Native special-overworld terrain belongs to the ROM document");
  const auto* previous = lyra_canvas_.document();
  RETURN_IF_ERROR(lyra_canvas_.Create(TerrainProject(), overworld_));
  if (previous && previous != lyra_canvas_.document())
    undo_manager_.Clear();
  lyra_canvas_status_ = absl::OkStatus();
  FocusLyraTerrain();
  return absl::OkStatus();
}

absl::Status OverworldEditor::OpenLyraTerrain(const std::string& path) {
  if (rom::IsNativeSpecialOverworldLayout(
          overworld_.resolved_layout().lyra_layout))
    return absl::FailedPreconditionError(
        "Native special overworld requires terrain import, not an active "
        "sidecar");
  const auto* previous = lyra_canvas_.document();
  RETURN_IF_ERROR(lyra_canvas_.Open(TerrainProject(), path, overworld_));
  if (previous && previous != lyra_canvas_.document())
    undo_manager_.Clear();
  lyra_canvas_status_ = absl::OkStatus();
  FocusLyraTerrain();
  return absl::OkStatus();
}

absl::Status OverworldEditor::SaveProjectTerrainAs(
    project::YazeProject* project, const std::string& project_path) {
  if (graphics_source_ && graphics_source_->any_dirty())
    return absl::FailedPreconditionError(
        "Publish project graphics before Save Project As");
  lyra_canvas_.FinishStroke(undo_manager_);
  RETURN_IF_ERROR(PrepareMinishProjectSave(project));
  return lyra_canvas_.SaveAs(project, project_path, overworld_);
}

void OverworldEditor::FocusLyraTerrain() {
  SelectMapForEditing(core::LyraTerrainDocument::kFirstMap, false);
  hovered_map_ = -1;
  if (auto* nav = ActiveCanvasNav()) {
    nav->SuspendHoverFollowUntilMouseMoves();
    nav->CenterOnMap(core::LyraTerrainDocument::kFirstMap);
  }
}

bool OverworldEditor::NormalizeCurrentSelectionState() {
  bool changed = false;
  if (overworld_.is_lyra_preview()) {
    const int normalized =
        std::clamp(current_map_, 0, overworld_.inspected_map_count() - 1);
    const int world = OverworldCanvasLayout::WorldForMap(normalized);
    changed = normalized != current_map_ || world != current_world_;
    current_map_ = normalized;
    current_world_ = world;
  } else {
    changed = NormalizeMapSelection(current_world_, current_map_,
                                    DisplayedMapCount());
    split_view_.Normalize(DisplayedMapCount());
    for (OverworldSplitPane pane :
         {OverworldSplitPane::kLeft, OverworldSplitPane::kRight}) {
      const int map_id = split_view_.PaneMap(pane);
      const size_t idx = pane == OverworldSplitPane::kLeft ? 0u : 1u;
      if (const auto* map = overworld_.overworld_map(map_id)) {
        split_pane_parents_[idx] = map->parent();
      } else {
        split_pane_parents_[idx] = map_id;
      }
    }
  }

  if (!IsProjectTerrainMap(current_map_)) {
    overworld_.set_current_world(current_world_);
    overworld_.set_current_map(current_map_);
  }
  if (const auto* map = overworld_.overworld_map(current_map_)) {
    current_parent_ = map->parent();
  } else {
    current_parent_ = current_map_;
  }

  if (changed) {
    LOG_WARN("OverworldEditor",
             "Normalized stale overworld selection to world=%d map=%d",
             current_world_, current_map_);
  }
  return changed;
}

void OverworldEditor::SelectMapForEditing(int map_id, bool respect_pin) {
  if (respect_pin && current_map_lock_) {
    return;
  }
  if (map_id < 0 || map_id >= DisplayedMapCount()) {
    return;
  }
  LeaveMinish();
  EnsureUnifiedWorldVisible(OverworldCanvasLayout::WorldForMap(map_id));
  if (IsSplitView()) {
    const int target_world = OverworldCanvasLayout::ClampedWorldForMap(map_id);
    if (split_view_.PaneWorld(split_view_.active_pane()) != target_world) {
      if (auto matching = split_view_.FindPaneForWorld(target_world);
          matching.has_value()) {
        split_view_.SetActivePane(*matching);
      }
    }
  }
  const bool project_terrain = IsProjectTerrainMap(map_id);
  const auto* map = overworld_.overworld_map(map_id);
  if (!project_terrain && !map) {
    return;
  }
  if (overworld_.is_lyra_preview()) {
    current_map_ = map_id;
    current_world_ = OverworldCanvasLayout::WorldForMap(map_id);
    current_parent_ = map->parent();
    overworld_.set_current_map(current_map_);
    overworld_.set_current_world(current_world_);
    status_ = overworld_.EnsureMapBuilt(map_id);
    if (status_.ok()) {
      EnsureMapTexture(map_id);
    }
    return;
  }

  // Cursor tracking may cross screens during one paint stroke. Preserve its
  // undo batch within the same world; explicit selection still finalizes it.
  const bool tracking_paint =
      respect_pin &&
      (current_mode == EditingMode::DRAW_TILE ||
       current_mode == EditingMode::FILL_TILE) &&
      OverworldCanvasLayout::WorldForMap(map_id) == current_world_;
  if (!tracking_paint) {
    FinalizePaintOperation();
  }
  if (!tracking_paint || !project_terrain) {
    lyra_canvas_.FinishStroke(undo_manager_);
  }
  current_map_ = map_id;
  current_world_ = OverworldCanvasLayout::ClampedWorldForMap(map_id);
  current_parent_ = map ? map->parent() : map_id;
  if (IsSplitView()) {
    const auto active_pane = split_view_.active_pane();
    const size_t idx = active_pane == OverworldSplitPane::kLeft ? 0u : 1u;
    split_view_.SetPaneMap(active_pane, current_map_, DisplayedMapCount());
    split_pane_parents_[idx] = current_parent_;
    if (tile_painting_) {
      tile_painting_->SetTargetContext(
          &split_pane_canvas(active_pane),
          &split_view_.mutable_pane(active_pane).world,
          &split_view_.mutable_pane(active_pane).map_id,
          /*transfer_selection=*/!respect_pin);
    }
    if (entity_renderer_) {
      entity_renderer_->SetCanvas(&split_pane_canvas(active_pane));
    }
  }
  if (project_terrain) {
    SetCurrentEntity(nullptr);
    entity_edit_mode_ = EntityEditMode::NONE;
  }
  if (map != nullptr) {
    overworld_.set_current_map(current_map_);
    overworld_.set_current_world(current_world_);
    SyncTile16EditorWorldBinding();

    if (all_gfx_loaded_) {
      RefreshMapsForSheetEdits();
    }
    status_ = overworld_.EnsureMapBuilt(current_map_);
    if (!status_.ok()) {
      PRINT_IF_ERROR(status_);
      return;
    }

    if (!project_terrain) {
      EnsureMapTexture(current_map_);
    }
    if (all_gfx_loaded_) {
      PRINT_IF_ERROR(RefreshTile16Blockset());
      RefreshMapProperties();
      if (map_blockset_loaded_ && tile16_editor_.blockset_loaded() &&
          !tile16_editor_.has_pending_changes()) {
        tile16_editor_.set_tile8_usage_cache_dirty(true);
        PRINT_IF_ERROR(
            tile16_editor_.SetCurrentTile(tile16_editor_.current_tile16()));
      }
    }
  }
}

void OverworldEditor::PrimeWorldMaps(int world, bool process_texture_queue) {
  if (map_texture_)
    map_texture_->PrimeWorldMaps(world, process_texture_queue);
}

void OverworldEditor::SwitchToWorld(int world) {
  LeaveMinish();
  FinalizePaintOperation();
  lyra_canvas_.FinishStroke(undo_manager_);
  if (IsUnifiedCanvas()) {
    SwitchToWorldUnified(world);
    return;
  }
  if (IsSplitView()) {
    const int clamped_world = std::clamp(world, 0, 2);
    hovered_map_ = -1;
    if (auto matching = split_view_.FindPaneForWorld(clamped_world);
        matching.has_value()) {
      ActivateSplitPane(*matching);
    } else {
      SwitchSplitPaneWorld(split_view_.active_pane(), clamped_world,
                           /*center=*/true);
    }
    return;
  }

  const int clamped_world = std::clamp(world, 0, 2);
  const int local_map = OverworldCanvasLayout::LocalIndex(current_map_);
  const int world_start = OverworldCanvasLayout::WorldStartMap(clamped_world);
  const int maps_remaining = DisplayedMapCount() - world_start;
  if (maps_remaining <= 0) {
    return;
  }

  hovered_map_ = -1;
  SelectMapForEditing(world_start + std::min(local_map, maps_remaining - 1),
                      false);
  NormalizeCurrentSelectionState();
  if (IsProjectTerrainMap(current_map_)) {
    return;
  }
  if (overworld_.is_lyra_preview()) {
    PrimeWorldMaps(current_world_);
    return;
  }

  status_ = overworld_.EnsureMapBuilt(current_map_);
  if (!status_.ok()) {
    PRINT_IF_ERROR(status_);
    return;
  }

  EnsureMapTexture(current_map_);
  ForceRefreshGraphics(current_map_);
  RefreshOverworldMapOnDemand(current_map_);
  PRINT_IF_ERROR(RefreshTile16Blockset());
  PrimeWorldMaps(current_world_);
}

bool OverworldEditor::SelectItemByIdentity(
    const zelda3::OverworldItem& item_identity) {
  auto* item = FindItemByIdentity(&overworld_, item_identity);
  if (!item) {
    return false;
  }

  selected_item_identity_ = *item;
  current_entity_ = item;
  if (dependencies_.window_manager) {
    auto* workbench = static_cast<OverworldEntityWorkbench*>(
        dependencies_.window_manager->GetWindowContent(
            "overworld.entity_workbench"));
    if (workbench) {
      workbench->SetActiveEntity(item);
    }
  }
  return true;
}

void OverworldEditor::ClearSelectedItem() {
  selected_item_identity_.reset();
  current_entity_ = nullptr;
  if (dependencies_.window_manager) {
    auto* workbench = static_cast<OverworldEntityWorkbench*>(
        dependencies_.window_manager->GetWindowContent(
            "overworld.entity_workbench"));
    if (workbench) {
      workbench->SetActiveEntity(nullptr);
    }
  }
}

OverworldEntityWorkbench* OverworldEditor::GetWorkbench() {
  if (is_lyra_preview()) {
    return nullptr;
  }
  if (!dependencies_.window_manager)
    return nullptr;
  return static_cast<OverworldEntityWorkbench*>(
      dependencies_.window_manager->GetWindowContent(
          "overworld.entity_workbench"));
}

zelda3::OverworldItem* OverworldEditor::GetSelectedItem() {
  if (!selected_item_identity_.has_value()) {
    return nullptr;
  }

  auto* item = FindItemByIdentity(&overworld_, *selected_item_identity_);
  if (!item) {
    ClearSelectedItem();
    return nullptr;
  }

  current_entity_ = item;
  if (auto* workbench = GetWorkbench()) {
    workbench->SetActiveEntity(item);
  }
  return item;
}

const zelda3::OverworldItem* OverworldEditor::GetSelectedItem() const {
  return const_cast<OverworldEditor*>(this)->GetSelectedItem();
}

OverworldItemsSnapshot OverworldEditor::CaptureItemUndoSnapshot() const {
  OverworldItemsSnapshot snapshot;
  snapshot.items = overworld_.all_items();
  snapshot.selected_item_identity = selected_item_identity_;
  return snapshot;
}

void OverworldEditor::RestoreItemUndoSnapshot(
    const OverworldItemsSnapshot& snapshot) {
  auto* items = overworld_.mutable_all_items();
  if (!items) {
    return;
  }

  *items = snapshot.items;
  selected_item_identity_ = snapshot.selected_item_identity;
  if (selected_item_identity_.has_value()) {
    auto* selected_item =
        FindItemByIdentity(&overworld_, *selected_item_identity_);
    if (selected_item) {
      current_entity_ = selected_item;
      if (auto* workbench = GetWorkbench()) {
        workbench->SetActiveEntity(selected_item);
      }
    } else {
      ClearSelectedItem();
    }
  } else {
    ClearSelectedItem();
  }

  if (rom_) {
    rom_->set_dirty(true);
  }
  RefreshOverworldMap();
}

void OverworldEditor::PushItemUndoAction(OverworldItemsSnapshot before,
                                         std::string description) {
  OverworldItemsSnapshot after = CaptureItemUndoSnapshot();
  if (ItemSnapshotsEqual(before, after)) {
    return;
  }

  undo_manager_.Push(std::make_unique<OverworldItemsEditAction>(
      std::move(before), std::move(after),
      [this](const OverworldItemsSnapshot& snapshot) {
        RestoreItemUndoSnapshot(snapshot);
      },
      std::move(description)));
}

bool OverworldEditor::DuplicateSelectedItem(int offset_x, int offset_y) {
  auto* selected_item = GetSelectedItem();
  if (!selected_item) {
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(
          "Select an overworld item first (click one, or Items mode: 5)",
          ToastType::kInfo);
    }
    return false;
  }

  auto before_snapshot = CaptureItemUndoSnapshot();
  EntityMutationService::MutationResult duplicate_result;
  if (entity_mutation_service_) {
    duplicate_result = entity_mutation_service_->DuplicateItem(
        *selected_item, offset_x, offset_y);
  } else {
    auto duplicate_or = DuplicateItemByIdentity(&overworld_, *selected_item,
                                                offset_x, offset_y);
    if (duplicate_or.ok()) {
      duplicate_result.entity = *duplicate_or;
      duplicate_result.status = absl::OkStatus();
    } else {
      duplicate_result.status = duplicate_or.status();
      duplicate_result.error_message =
          "Failed to duplicate overworld item: " +
          std::string(duplicate_or.status().message());
    }
  }
  if (!duplicate_result.ok()) {
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(
          duplicate_result.error_message.empty()
              ? "Failed to duplicate overworld item"
              : duplicate_result.error_message,
          ToastType::kError);
    }
    return false;
  }

  auto* duplicated_item =
      static_cast<zelda3::OverworldItem*>(duplicate_result.entity);
  selected_item_identity_ = *duplicated_item;
  current_entity_ = duplicated_item;
  if (auto* workbench = GetWorkbench()) {
    workbench->SetActiveEntity(duplicated_item);
  }
  PushItemUndoAction(std::move(before_snapshot),
                     absl::StrFormat("Duplicate overworld item 0x%02X",
                                     static_cast<int>(duplicated_item->id_)));
  rom_->set_dirty(true);
  if (dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(
        absl::StrFormat("Duplicated item 0x%02X",
                        static_cast<int>(duplicated_item->id_)),
        ToastType::kSuccess);
  }
  return true;
}

bool OverworldEditor::NudgeSelectedItem(int delta_x, int delta_y) {
  auto* selected_item = GetSelectedItem();
  if (!selected_item) {
    return false;
  }

  auto before_snapshot = CaptureItemUndoSnapshot();
  auto status = NudgeItem(selected_item, delta_x, delta_y, &overworld_);
  if (!status.ok()) {
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show("Failed to move selected item",
                                        ToastType::kError);
    }
    return false;
  }

  selected_item_identity_ = *selected_item;
  current_entity_ = selected_item;
  if (auto* workbench = GetWorkbench()) {
    workbench->SetActiveEntity(selected_item);
  }
  PushItemUndoAction(
      std::move(before_snapshot),
      absl::StrFormat("Move overworld item 0x%02X (%+d,%+d)",
                      static_cast<int>(selected_item->id_), delta_x, delta_y));
  rom_->set_dirty(true);
  return true;
}

bool OverworldEditor::DeleteSelectedItem() {
  auto* selected_item = GetSelectedItem();
  if (!selected_item) {
    return false;
  }

  auto before_snapshot = CaptureItemUndoSnapshot();
  const zelda3::OverworldItem selected_identity = *selected_item;
  const uint8_t deleted_item_id = selected_identity.id_;
  absl::Status remove_status =
      absl::FailedPreconditionError("Entity mutation service not initialized");
  if (entity_mutation_service_) {
    remove_status =
        entity_mutation_service_->DeleteItem(selected_identity).status;
  } else {
    remove_status = RemoveItemByIdentity(&overworld_, selected_identity);
  }
  if (!remove_status.ok()) {
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show("Failed to delete selected item",
                                        ToastType::kError);
    }
    return false;
  }

  auto* nearest_item =
      entity_mutation_service_
          ? entity_mutation_service_->ResolveNextSelection(selected_identity)
          : FindNearestItemForSelection(&overworld_, selected_identity);
  if (nearest_item) {
    selected_item_identity_ = *nearest_item;
    current_entity_ = nearest_item;
    if (auto* workbench = GetWorkbench()) {
      workbench->SetActiveEntity(nearest_item);
    }
  } else {
    ClearSelectedItem();
  }

  PushItemUndoAction(std::move(before_snapshot),
                     absl::StrFormat("Delete overworld item 0x%02X",
                                     static_cast<int>(deleted_item_id)));
  rom_->set_dirty(true);
  if (dependencies_.toast_manager) {
    if (nearest_item) {
      dependencies_.toast_manager->Show(
          absl::StrFormat("Deleted item 0x%02X (selected nearest 0x%02X)",
                          static_cast<int>(deleted_item_id),
                          static_cast<int>(nearest_item->id_)),
          ToastType::kSuccess);
    } else {
      dependencies_.toast_manager->Show(
          absl::StrFormat("Deleted overworld item 0x%02X",
                          static_cast<int>(deleted_item_id)),
          ToastType::kSuccess);
    }
  }
  return true;
}

void OverworldEditor::CheckForOverworldEdits() {
  if (tile_painting_) {
    tile_painting_->CheckForOverworldEdits();
  }
}

bool OverworldEditor::PickTile16FromHoveredCanvas() {
  return tile_painting_ && tile_painting_->PickTile16FromHoveredCanvas();
}

absl::Status OverworldEditor::Copy() {
  if (!dependencies_.shared_clipboard) {
    return absl::FailedPreconditionError("Clipboard unavailable");
  }
  if (tile_painting_) {
    if (const auto* brush = tile_painting_->selection_brush()) {
      dependencies_.shared_clipboard->overworld_tile16_ids = brush->tile_ids;
      dependencies_.shared_clipboard->overworld_width = brush->width;
      dependencies_.shared_clipboard->overworld_height = brush->height;
      dependencies_.shared_clipboard->has_overworld_tile16 = true;
      return absl::OkStatus();
    }
  }
  // Single tile copy fallback
  if (current_tile16_ >= 0) {
    dependencies_.shared_clipboard->overworld_tile16_ids = {current_tile16_};
    dependencies_.shared_clipboard->overworld_width = 1;
    dependencies_.shared_clipboard->overworld_height = 1;
    dependencies_.shared_clipboard->has_overworld_tile16 = true;
    return absl::OkStatus();
  }
  return absl::FailedPreconditionError("Nothing selected to copy");
}

absl::Status OverworldEditor::Paste() {
  if (is_lyra_preview()) {
    return absl::FailedPreconditionError("Lyra preview is read-only");
  }
  if (!dependencies_.shared_clipboard) {
    return absl::FailedPreconditionError("Clipboard unavailable");
  }
  if (!dependencies_.shared_clipboard->has_overworld_tile16) {
    return absl::FailedPreconditionError("Clipboard empty");
  }
  if (!tile_painting_) {
    return absl::FailedPreconditionError("Tile painting is unavailable");
  }
  const auto& clipboard = *dependencies_.shared_clipboard;
  return tile_painting_->PasteBrush({clipboard.overworld_width,
                                     clipboard.overworld_height,
                                     clipboard.overworld_tile16_ids});
}

absl::StatusOr<int> OverworldEditor::ApplyTile16Stencil(
    int map_id, const std::vector<GuardedTileCell>& cells) {
  if (is_lyra_preview()) {
    return absl::FailedPreconditionError("Lyra preview is read-only");
  }
  if (!overworld_.is_loaded() || !tile_painting_) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }
  if (map_id < 0 || map_id >= overworld_.materialized_map_count() ||
      IsProjectTerrainMap(map_id)) {
    return absl::OutOfRangeError("Stencil map must be a ROM overworld map");
  }
  SelectMapForEditing(map_id, /*respect_pin=*/false);
  if (current_map_ != map_id) {
    return absl::FailedPreconditionError("Stencil map could not be selected");
  }
  return tile_painting_->ApplyGuardedCells(map_id, cells);
}

absl::Status OverworldEditor::CheckForCurrentMap() {
  if (auto* nav = ActiveCanvasNav())
    return nav->CheckForCurrentMap();
  return absl::OkStatus();
}

absl::Status OverworldEditor::UpdateGfxGroupEditor() {
  if (is_lyra_preview()) {
    ImGui::TextDisabled("Lyra preview: graphics editing unavailable");
    return absl::OkStatus();
  }
  // Delegate to the existing GfxGroupEditor. Previews follow the selected
  // map's resolved palette instead of the arena's HUD/dungeon default.
  if (rom_ && rom_->is_loaded()) {
    gfx_group_editor_.SetSheetPaletteProvider([this](int slot) {
      const auto* selected = overworld_.overworld_map(current_map_);
      const int property_map = selected ? selected->parent() : current_map_;
      const auto* map = overworld_.overworld_map(property_map);
      if (!map || map->current_palette().empty()) {
        return gfx::SnesPalette();
      }
      return OverworldSlotPreviewPalette(map->current_palette(), slot);
    });
    gfx_group_editor_.SetAssignmentChangedCallback(
        [this](bool roomset, int group) {
          if (!map_refresh_ || !all_gfx_loaded_) {
            return;
          }
          current_graphics_set_.clear();
          map_refresh_->RefreshOverworldVisualEdit(
              current_map_,
              roomset ? OverworldVisualDirtyKind::kSharedGraphicsGroup
                      : OverworldVisualDirtyKind::kSharedMainGfx,
              group, /*reload_graphics=*/true, /*reload_palette=*/false);
        });
    return gfx_group_editor_.Update();
  } else {
    gui::DrawEmptyState(gui::EmptyNoRom(/*compact=*/true));
    return absl::OkStatus();
  }
}

// DrawV3Settings - now in OverworldCanvasRenderer

// DrawMapProperties - now in OverworldCanvasRenderer

absl::Status OverworldEditor::BeginSaveTransaction() {
  if (map_tile_save_transaction_open_) {
    return absl::FailedPreconditionError(
        "Overworld save transaction is already active");
  }
  overworld_.RollbackSavedMapTiles();
  pending_skipped_native_items_warning_ = false;
  map_tile_save_transaction_open_ = true;
  return absl::OkStatus();
}

void OverworldEditor::RollbackSaveTransaction() {
  if (!map_tile_save_transaction_open_) {
    return;
  }
  overworld_.RollbackSavedMapTiles();
  pending_skipped_native_items_warning_ = false;
  map_tile_save_transaction_open_ = false;
}

void OverworldEditor::CommitSaveTransaction() {
  if (!map_tile_save_transaction_open_) {
    return;
  }
  overworld_.CommitSavedMapTiles();
  map_tile_save_transaction_open_ = false;
  if (pending_skipped_native_items_warning_) {
    pending_skipped_native_items_warning_ = false;
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(
          tr("Overworld item edits were not saved (Save items is disabled)"),
          ToastType::kWarning);
    }
  }
}

absl::Status OverworldEditor::Save() {
  if (graphics_source_ && graphics_source_->any_dirty())
    return absl::FailedPreconditionError(
        "Publish project graphics before Save ROM (Edit / Import Project "
        "Graphics)");
  RETURN_IF_ERROR(SaveScratchAssets());
  return SaveRomData();
}

absl::Status OverworldEditor::SaveScratchAssets() {
  FinishScratchEdit("Edit scratch layout");
  RETURN_IF_ERROR(FlushScratchPadIfDirty());
  return SaveShapePresetAssets();
}

absl::Status OverworldEditor::SaveRomData() {
  if (graphics_source_ && graphics_source_->any_dirty())
    return absl::FailedPreconditionError(
        "Publish project graphics before Save ROM (Edit / Import Project "
        "Graphics)");
  if (rom_ == nullptr) {
    return absl::FailedPreconditionError("No ROM for overworld sprites");
  }
  if (dependencies_.project && dependencies_.project->hack_manifest.loaded()) {
    RETURN_IF_ERROR(rom_->AttachLyraPrivateReservation(
        dependencies_.project->hack_manifest));
  }
  RETURN_IF_ERROR(overworld_.ValidatePrivateNativeTerrainSave());
  if (rom::IsNativeSpecialOverworldLayout(
          overworld_.resolved_layout().lyra_layout)) {
    if (dependencies_.project && dependencies_.project->hack_manifest.loaded())
      RETURN_IF_ERROR(ValidateHackManifestSaveConflicts(
          dependencies_.project->hack_manifest,
          dependencies_.project->rom_metadata.write_policy,
          overworld_.GetProjectedWriteRanges(), "native overworld terrain",
          "OverworldEditor", dependencies_.toast_manager));
    const bool skipped_native_items =
        !core::FeatureFlags::get().overworld.kSaveOverworldItems &&
        overworld_.HasPendingNativeItemChanges();
    RETURN_IF_ERROR(overworld_.SaveNativeTerrain());
    if (skipped_native_items) {
      if (map_tile_save_transaction_open_) {
        pending_skipped_native_items_warning_ = true;
      } else if (dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(
            tr("Overworld item edits were not saved (Save items is disabled)"),
            ToastType::kWarning);
      }
    }
    RecordLiveProposalAdjustmentsOnSave();
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(rom_->CheckLayoutWritable());
  // A disabled save domain must neither validate nor serialize staged edits.
  const bool saving_sprites =
      core::FeatureFlags::get().overworld.kSaveOverworldSprites;
  zelda3::OverworldSpriteSavePlan sprite_plan;
  if (saving_sprites) {
    ASSIGN_OR_RETURN(sprite_plan, overworld_.PrepareSpriteSave());
  }
  if (!sprite_plan.empty() && dependencies_.project &&
      dependencies_.project->hack_manifest.loaded()) {
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    for (const auto& write : sprite_plan) {
      ranges.emplace_back(write.address, write.address + write.bytes.size());
    }
    RETURN_IF_ERROR(ValidateHackManifestSaveConflicts(
        dependencies_.project->hack_manifest,
        dependencies_.project->rom_metadata.write_policy, ranges,
        "overworld sprites", "OverworldEditor", dependencies_.toast_manager));
  }

  ScopedRomTransaction save_transaction(*rom_);
  // HACK MANIFEST VALIDATION
  const bool saving_maps =
      core::FeatureFlags::get().overworld.kSaveOverworldMaps;
  if (saving_maps && dependencies_.project &&
      dependencies_.project->hack_manifest.loaded()) {
    const auto& manifest = dependencies_.project->hack_manifest;
    const auto write_policy = dependencies_.project->rom_metadata.write_policy;

    // Calculate memory ranges that would be written by overworld map saves.
    // `ranges` are PC offsets (ROM file offsets). The hack manifest is in SNES
    // address space (LoROM), so convert before analysis.
    auto ranges = overworld_.GetProjectedWriteRanges();
    RETURN_IF_ERROR(ValidateHackManifestSaveConflicts(
        manifest, write_policy, ranges, "overworld maps", "OverworldEditor",
        dependencies_.toast_manager));
  }

  if (saving_maps) {
    overworld_.ReResolveLayoutFromRom();
    RETURN_IF_ERROR(overworld_.resolved_layout().CheckOperation(
        zelda3::OverworldLayoutDomain::kTerrainPointers,
        zelda3::OverworldLayoutOperation::kSerialize, -1, 0));
    const auto profile =
        zelda3::ToOverworldRomProfile(overworld_.resolved_layout());
    RETURN_IF_ERROR(overworld_.CreateTile32Tilemap());
    if (profile.has_expanded_tile32) {
      RETURN_IF_ERROR(overworld_.SaveMap32Expanded());
    } else {
      RETURN_IF_ERROR(overworld_.SaveMap32Tiles());
    }
    if (profile.has_expanded_tile16) {
      RETURN_IF_ERROR(overworld_.SaveMap16Expanded());
    } else {
      RETURN_IF_ERROR(overworld_.SaveMap16Tiles());
    }
    RETURN_IF_ERROR(overworld_.SaveOverworldMaps());
  }
  if (core::FeatureFlags::get().overworld.kSaveOverworldEntrances) {
    RETURN_IF_ERROR(overworld_.SaveEntrances());
  }
  if (core::FeatureFlags::get().overworld.kSaveOverworldExits) {
    RETURN_IF_ERROR(overworld_.SaveExits());
  }
  if (core::FeatureFlags::get().overworld.kSaveOverworldItems) {
    RETURN_IF_ERROR(overworld_.SaveItems());
  }
  if (core::FeatureFlags::get().overworld.kSaveOverworldProperties) {
    RETURN_IF_ERROR(overworld_.SaveMapProperties());
    RETURN_IF_ERROR(overworld_.SaveMusic());
    RETURN_IF_ERROR(overworld_.SaveCustomOverworldData());
  }
  if (saving_maps ||
      core::FeatureFlags::get().overworld.kSaveOverworldProperties) {
    RETURN_IF_ERROR(overworld_.SaveMapOverlays());
  }
  if (saving_sprites) {
    RETURN_IF_ERROR(zelda3::ApplyOverworldSpriteSave(*rom_, sprite_plan));
  }
  save_transaction.Commit();
  // Accepted proposal groups the person edited since report it on Save.
  RecordLiveProposalAdjustmentsOnSave();
  return absl::OkStatus();
}

absl::Status OverworldEditor::PaintLyraA0Terrain(int map_id, int x, int y,
                                                 uint16_t tile) {
  if (map_id != 0xA0 || !lyra_a0_terrain_writable() || x < 0 || x >= 16 ||
      y < 0 || y >= 16) {
    return absl::FailedPreconditionError("Only Lyra A0 terrain is writable");
  }
  const uint16_t before = overworld_.lyra_a0_tiles()[y * 16 + x];
  auto apply = [this, x, y](uint16_t value) -> absl::Status {
    RETURN_IF_ERROR(overworld_.SetLyraA0Tile32(x, y, value));
    maps_bmp_[0xA0].set_modified(true);
    EnsureMapTexture(0xA0);
    rom_->set_dirty(true);
    return absl::OkStatus();
  };
  // Validate even no-op requests; unsupported brushes never create history.
  RETURN_IF_ERROR(overworld_.SetLyraA0Tile32(x, y, tile));
  if (before == tile) {
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(apply(tile));
  undo_manager_.Push(
      std::make_unique<LyraTerrainPaintAction>(before, tile, std::move(apply)));
  return absl::OkStatus();
}

absl::Status OverworldEditor::SaveLyraA0TerrainAs(const std::string& filename) {
  if (!rom_ || !lyra_a0_terrain_writable()) {
    return absl::FailedPreconditionError("Lyra A0 terrain writer unavailable");
  }
  if (dependencies_.project && dependencies_.project->hack_manifest.loaded()) {
    const std::vector<std::pair<uint32_t, uint32_t>> ranges = {
        {rom::kLyraA0HighStreamPc, rom::kLyraA0HighStreamPc + 259},
        {rom::kLyraA0LowStreamPc, rom::kLyraA0LowStreamPc + 259},
        {0x14701C, 0x147020},
        {0x14724C, 0x147250},
        {0x14725C, 0x147260}};
    RETURN_IF_ERROR(ValidateHackManifestSaveConflicts(
        dependencies_.project->hack_manifest,
        dependencies_.project->rom_metadata.write_policy, ranges,
        "Lyra A0 terrain", "OverworldEditor", dependencies_.toast_manager));
  }
  RETURN_IF_ERROR(
      rom_->SaveLyraA0TerrainAs(overworld_.lyra_a0_tiles(), filename));
  lyra_loaded_rom_sha1_ = util::ComputeSha1Hex(rom_->data(), rom_->size());
  return absl::OkStatus();
}

// ============================================================================
// Undo/Redo System Implementation
// ============================================================================

auto& OverworldEditor::GetWorldTiles(int world) {
  switch (world) {
    case 0:
      return overworld_.mutable_map_tiles()->light_world;
    case 1:
      return overworld_.mutable_map_tiles()->dark_world;
    default:
      return overworld_.mutable_map_tiles()->special_world;
  }
}

void OverworldEditor::CreateUndoPoint(int map_id, int world, int x, int y,
                                      int old_tile_id) {
  auto now = std::chrono::steady_clock::now();

  // A stroke can cross screen boundaries. Keep one batch within the same world
  // until release; the undo action refreshes every screen touched by its tiles.
  if (current_paint_operation_.has_value() &&
      current_paint_operation_->world == world) {
    // Add to existing operation
    current_paint_operation_->tile_changes.emplace_back(std::make_pair(x, y),
                                                        old_tile_id);
  } else {
    // Finalize any pending operation before starting a new one
    FinalizePaintOperation();

    // Start new operation
    current_paint_operation_ =
        OverworldUndoPoint{.map_id = map_id,
                           .world = world,
                           .tile_changes = {{{x, y}, old_tile_id}},
                           .timestamp = now};
  }
}

void OverworldEditor::FinalizePaintOperation() {
  if (!current_paint_operation_.has_value()) {
    return;
  }

  // Push to the UndoManager (new framework path).
  auto& world_tiles = GetWorldTiles(current_paint_operation_->world);
  std::vector<OverworldTileChange> changes;
  changes.reserve(current_paint_operation_->tile_changes.size());
  for (const auto& [coords, old_tile_id] :
       current_paint_operation_->tile_changes) {
    auto [x, y] = coords;
    int new_tile_id = world_tiles[x][y];
    changes.push_back({x, y, old_tile_id, new_tile_id});
  }
  auto action = std::make_unique<OverworldTilePaintAction>(
      current_paint_operation_->map_id, current_paint_operation_->world,
      std::move(changes), &overworld_, std::function<void()>{},
      [this](int map_id) {
        maps_bmp_[map_id].set_modified(true);
        RefreshOverworldMapOnDemand(map_id);
      },
      /*allow_merge=*/false);
  undo_manager_.Push(std::move(action));

  current_paint_operation_.reset();
  MarkTile16UsageDirty();
}

void OverworldEditor::RefreshNativeAreaEditState() {
  is_dragging_entity_ = false;
  dragged_entity_ = nullptr;
  dragged_entity_free_movement_ = false;
  drag_item_snapshot_.reset();
  current_entity_ = nullptr;
  editing_target_.reset();
  pending_entity_insertion_.reset();
  item_insert_target_.reset();
  if (canvas_renderer_)
    canvas_renderer_->CancelEntityDrag();
  if (entity_renderer_)
    entity_renderer_->ResetHoveredEntity();
  for (int i = 0; i < overworld_.materialized_map_count(); ++i)
    maps_bmp_[i].set_modified(true);
  RefreshOverworldMap();
}

absl::Status OverworldEditor::ApplyOverworldPropertyEdit(
    const OverworldPropertyEdit& edit, bool record_undo) {
  if (is_lyra_preview()) {
    return absl::FailedPreconditionError("Lyra preview is read-only");
  }
  if (!map_properties_system_) {
    return absl::FailedPreconditionError("MapPropertiesSystem not initialized");
  }

  if (rom::IsNativeSpecialOverworldLayout(
          overworld_.resolved_layout().lyra_layout) &&
      (edit.field == OverworldPropertyField::kAreaSize ||
       edit.field == OverworldPropertyField::kScreenAppearance ||
       edit.field == OverworldPropertyField::kScreenColor))
    return ApplyOverworldPropertyEdits(
        {edit}, DescribeOverworldPropertyEdit(edit), record_undo);

  if (!record_undo) {
    return map_properties_system_->ApplyPropertyEditDirect(edit);
  }

  FinalizePaintOperation();
  ASSIGN_OR_RETURN(const int before_value,
                   map_properties_system_->ReadPropertyValue(edit));

  OverworldPropertyEdit before = edit;
  before.value = before_value;
  RETURN_IF_ERROR(map_properties_system_->ApplyPropertyEditDirect(edit));

  ASSIGN_OR_RETURN(const int after_value,
                   map_properties_system_->ReadPropertyValue(edit));
  if (after_value == before_value) {
    return absl::OkStatus();
  }

  OverworldPropertyEdit after = edit;
  after.value = after_value;
  undo_manager_.Push(std::make_unique<OverworldMapPropertyEditAction>(
      before, after,
      [this](const OverworldPropertyEdit& replay) {
        return this->ApplyOverworldPropertyEdit(replay, false);
      },
      DescribeOverworldPropertyEdit(after)));
  return absl::OkStatus();
}

absl::Status OverworldEditor::ApplyOverworldPropertyEdits(
    const std::vector<OverworldPropertyEdit>& edits,
    const std::string& description, bool record_undo) {
  if (is_lyra_preview()) {
    return absl::FailedPreconditionError("Lyra preview is read-only");
  }
  if (!map_properties_system_) {
    return absl::FailedPreconditionError("MapPropertiesSystem not initialized");
  }
  if (edits.empty()) {
    return absl::OkStatus();
  }

  if (rom::IsNativeSpecialOverworldLayout(
          overworld_.resolved_layout().lyra_layout)) {
    RETURN_IF_ERROR(overworld_.rom()->CheckLayoutSaveable());
    FinalizePaintOperation();
    if (is_dragging_entity_)
      return absl::FailedPreconditionError(
          "Finish the entity drag before changing map properties");
    ASSIGN_OR_RETURN(auto before, overworld_.CaptureNativeAreaSnapshot());
    const bool dirty_before = overworld_.rom()->dirty();
    for (const auto& edit : edits) {
      if (!map_properties_system_->CheckPropertyEditSupported(edit).ok())
        continue;
      const auto applied =
          map_properties_system_->ApplyPropertyEditDirect(edit);
      if (!applied.ok()) {
        const auto restored = overworld_.RestoreNativeAreaSnapshot(before);
        RefreshNativeAreaEditState();
        if (!restored.ok())
          return absl::InternalError(absl::StrCat(
              applied.message(), "; rollback: ", restored.message()));
        overworld_.rom()->set_dirty(dirty_before);
        return applied;
      }
    }
    ASSIGN_OR_RETURN(auto after, overworld_.CaptureNativeAreaSnapshot());
    if (after == before) {
      overworld_.rom()->set_dirty(dirty_before);
      return absl::OkStatus();
    }
    RefreshNativeAreaEditState();
    if (record_undo) {
      undo_manager_.Push(std::make_unique<OverworldAreaEditAction>(
          std::move(before), std::move(after),
          [this](const zelda3::OverworldAreaSnapshot& snapshot) {
            if (is_dragging_entity_)
              return absl::FailedPreconditionError(
                  "Finish the entity drag before Undo/Redo");
            RETURN_IF_ERROR(overworld_.RestoreNativeAreaSnapshot(snapshot));
            RefreshNativeAreaEditState();
            return absl::OkStatus();
          },
          description.empty() ? "Edit overworld area" : description));
    }
    return absl::OkStatus();
  }

  if (!record_undo) {
    for (const auto& edit : edits) {
      RETURN_IF_ERROR(map_properties_system_->ApplyPropertyEditDirect(edit));
    }
    return absl::OkStatus();
  }

  FinalizePaintOperation();

  std::vector<OverworldPropertyEdit> before_edits;
  std::vector<OverworldPropertyEdit> after_edits;
  before_edits.reserve(edits.size());
  after_edits.reserve(edits.size());

  for (const auto& edit : edits) {
    if (!map_properties_system_->CheckPropertyEditSupported(edit).ok()) {
      continue;
    }

    auto before_value = map_properties_system_->ReadPropertyValue(edit);
    if (!before_value.ok()) {
      for (auto it = before_edits.rbegin(); it != before_edits.rend(); ++it) {
        (void)map_properties_system_->ApplyPropertyEditDirect(*it);
      }
      return before_value.status();
    }

    OverworldPropertyEdit before = edit;
    before.value = *before_value;
    const absl::Status apply_status =
        map_properties_system_->ApplyPropertyEditDirect(edit);
    if (!apply_status.ok()) {
      for (auto it = before_edits.rbegin(); it != before_edits.rend(); ++it) {
        (void)map_properties_system_->ApplyPropertyEditDirect(*it);
      }
      return apply_status;
    }

    auto after_value = map_properties_system_->ReadPropertyValue(edit);
    if (!after_value.ok()) {
      (void)map_properties_system_->ApplyPropertyEditDirect(before);
      for (auto it = before_edits.rbegin(); it != before_edits.rend(); ++it) {
        (void)map_properties_system_->ApplyPropertyEditDirect(*it);
      }
      return after_value.status();
    }
    if (*after_value == *before_value) {
      continue;
    }

    OverworldPropertyEdit after = edit;
    after.value = *after_value;
    before_edits.push_back(std::move(before));
    after_edits.push_back(std::move(after));
  }

  if (after_edits.empty()) {
    return absl::OkStatus();
  }

  const std::string action_description =
      description.empty()
          ? absl::StrFormat("Edit %d overworld map properties",
                            static_cast<int>(after_edits.size()))
          : description;
  undo_manager_.Push(std::make_unique<OverworldMapPropertyBatchEditAction>(
      before_edits, after_edits,
      [this](const OverworldPropertyEdit& replay) {
        return this->ApplyOverworldPropertyEdit(replay, false);
      },
      action_description));
  return absl::OkStatus();
}

absl::Status OverworldEditor::RenameProjectResourceLabelWithUndo(
    const std::string& type, int id, const std::string& label) {
  if (is_lyra_preview()) {
    return absl::FailedPreconditionError("Lyra preview is read-only");
  }
  project::YazeProject* primary = TerrainProject();
  if (!primary) {
    primary = dependencies_.project;
  }
  if (!primary) {
    return absl::FailedPreconditionError("No project is open");
  }

  FinalizePaintOperation();
  const std::string before = GetProjectResourceLabel(primary, type, id);
  auto apply_rename = [this, type,
                       id](const std::string& value) -> absl::Status {
    project::YazeProject* target = TerrainProject();
    if (!target) {
      target = dependencies_.project;
    }
    if (!target) {
      return absl::FailedPreconditionError("No project is open");
    }
    RETURN_IF_ERROR(RenameProjectResourceLabel(target, type, id, value));
    if (dependencies_.project && dependencies_.project != target) {
      dependencies_.project->resource_labels = target->resource_labels;
      dependencies_.project->InitializeResourceLabelProvider();
    }
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(apply_rename(label));
  const std::string after = GetProjectResourceLabel(primary, type, id);
  if (after == before) {
    return absl::OkStatus();
  }

  undo_manager_.Push(std::make_unique<OverworldProjectLabelEditAction>(
      before, after, apply_rename,
      absl::StrFormat("Rename %s 0x%02X", type, id)));
  return absl::OkStatus();
}

absl::Status OverworldEditor::SetZSCustomTileGfxGroupsEnabled(
    bool enabled, bool record_undo) {
  if (is_lyra_preview()) {
    return absl::FailedPreconditionError("Lyra preview is read-only");
  }
  if (!rom_ || !rom_->is_loaded() ||
      (!overworld_.is_loaded() && overworld_.overworld_maps().empty())) {
    return absl::FailedPreconditionError("Overworld ROM is not loaded");
  }
  const auto version = zelda3::OverworldVersionHelper::GetVersion(*rom_);
  if (!zelda3::OverworldVersionHelper::SupportsCustomTileGFX(version)) {
    return absl::FailedPreconditionError(
        "Custom tile GFX groups require ZSCustomOverworld v3");
  }
  if (rom_->size() <= zelda3::OverworldCustomTileGFXGroupEnabled) {
    return absl::OutOfRangeError("ROM too small for ZSCustom tile GFX flag");
  }
  const bool before = (*rom_)[zelda3::OverworldCustomTileGFXGroupEnabled] != 0;
  if (before == enabled) {
    return absl::OkStatus();
  }
  if (record_undo) {
    FinalizePaintOperation();
  }

  RETURN_IF_ERROR(rom_->WriteByte(zelda3::OverworldCustomTileGFXGroupEnabled,
                                  enabled ? 1 : 0));
  current_graphics_set_.clear();
  for (int id = 0; id < overworld_.materialized_map_count(); ++id) {
    if (auto* map = overworld_.mutable_overworld_map(id)) {
      map->LoadAreaGraphics();
      ForceRefreshGraphics(id);
    }
  }
  if (all_gfx_loaded_) {
    RefreshOverworldMap();
    RETURN_IF_ERROR(RefreshTile16Blockset());
  }

  if (record_undo) {
    undo_manager_.Push(std::make_unique<OverworldBoolSettingAction>(
        before, enabled,
        [this](bool val) {
          return SetZSCustomTileGfxGroupsEnabled(val, /*record_undo=*/false);
        },
        enabled ? "Enable ZSCustom tile GFX groups"
                : "Disable ZSCustom tile GFX groups"));
  }
  return absl::OkStatus();
}

absl::Status OverworldEditor::SetZSCustomMainPaletteEnabled(bool enabled,
                                                            bool record_undo) {
  if (is_lyra_preview()) {
    return absl::FailedPreconditionError("Lyra preview is read-only");
  }
  if (!rom_ || !rom_->is_loaded() ||
      (!overworld_.is_loaded() && overworld_.overworld_maps().empty())) {
    return absl::FailedPreconditionError("Overworld ROM is not loaded");
  }
  const auto version = zelda3::OverworldVersionHelper::GetVersion(*rom_);
  if (!zelda3::OverworldVersionHelper::SupportsCustomBGColors(version)) {
    return absl::FailedPreconditionError(
        "Custom main palette requires ZSCustomOverworld v2 or v3");
  }
  if (rom_->size() <= zelda3::OverworldCustomMainPaletteEnabled) {
    return absl::OutOfRangeError(
        "ROM too small for ZSCustom main palette flag");
  }
  const bool before = (*rom_)[zelda3::OverworldCustomMainPaletteEnabled] != 0;
  if (before == enabled) {
    return absl::OkStatus();
  }
  if (record_undo) {
    FinalizePaintOperation();
  }

  RETURN_IF_ERROR(rom_->WriteByte(zelda3::OverworldCustomMainPaletteEnabled,
                                  enabled ? 1 : 0));
  current_graphics_set_.clear();
  const bool can_reload_palette =
      game_data_ != nullptr && !game_data_->palette_groups.empty();
  for (int id = 0; id < overworld_.materialized_map_count(); ++id) {
    if (auto* map = overworld_.mutable_overworld_map(id)) {
      if (can_reload_palette) {
        RETURN_IF_ERROR(map->LoadPalette());
        if (maps_bmp_[id].is_active() && maps_bmp_[id].surface()) {
          maps_bmp_[id].SetPalette(map->current_palette());
        }
      }
      ForceRefreshGraphics(id);
    }
  }
  if (all_gfx_loaded_) {
    RETURN_IF_ERROR(RefreshMapPalette(current_map_));
    RefreshOverworldMap();
  }

  if (record_undo) {
    undo_manager_.Push(std::make_unique<OverworldBoolSettingAction>(
        before, enabled,
        [this](bool val) {
          return SetZSCustomMainPaletteEnabled(val, /*record_undo=*/false);
        },
        enabled ? "Enable ZSCustom main palette"
                : "Disable ZSCustom main palette"));
  }
  return absl::OkStatus();
}

absl::Status OverworldEditor::EditVanillaAreaGfxGroupSlot(int area_gfx_id,
                                                          int slot_0_to_3,
                                                          uint8_t sheet_id,
                                                          bool record_undo) {
  if (is_lyra_preview()) {
    return absl::FailedPreconditionError("Lyra preview is read-only");
  }
  if (!rom_ || !rom_->is_loaded() ||
      (!overworld_.is_loaded() && overworld_.overworld_maps().empty()) ||
      !game_data_ || !game_data_->gfx_groups_loaded) {
    return absl::FailedPreconditionError("Graphics groups are not loaded");
  }
  if (area_gfx_id < 0 ||
      area_gfx_id >= static_cast<int>(game_data_->room_blockset_ids.size()) ||
      slot_0_to_3 < 0 || slot_0_to_3 >= 4 ||
      sheet_id >= zelda3::kNumGfxSheets) {
    return absl::InvalidArgumentError(
        "Invalid area graphics group, slot, or sheet ID");
  }
  if (sheet_id != 0) {
    if (zelda3::GetGfxSheetStorageKind(sheet_id) ==
        zelda3::GfxSheetStorageKind::kCompressed2bpp) {
      return absl::InvalidArgumentError(
          "Area graphics slots require a 3bpp sheet (or $00 to inherit)");
    }
    if (!game_data_->sheet_store.HasSheet(sheet_id)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Graphics sheet $%02X is not loaded in this ROM", sheet_id));
    }
  }

  const uint8_t before =
      game_data_->room_blockset_ids[area_gfx_id][slot_0_to_3];
  if (before == sheet_id) {
    return absl::OkStatus();
  }
  if (record_undo) {
    FinalizePaintOperation();
  }

  game_data_->room_blockset_ids[area_gfx_id][slot_0_to_3] = sheet_id;
  rom_->set_dirty(true);
  current_graphics_set_.clear();
  if (all_gfx_loaded_ && map_refresh_) {
    map_refresh_->RefreshOverworldVisualEdit(
        current_map_, OverworldVisualDirtyKind::kSharedGraphicsGroup,
        area_gfx_id, /*reload_graphics=*/true, /*reload_palette=*/false);
    RETURN_IF_ERROR(RefreshTile16Blockset());
  }

  if (record_undo) {
    undo_manager_.Push(std::make_unique<OverworldAreaGfxSlotAction>(
        before, sheet_id,
        [this, area_gfx_id, slot_0_to_3](uint8_t value) {
          return EditVanillaAreaGfxGroupSlot(area_gfx_id, slot_0_to_3, value,
                                             /*record_undo=*/false);
        },
        absl::StrFormat("Edit GFX group $%02X slot %d", area_gfx_id,
                        slot_0_to_3 + 3)));
  }
  return absl::OkStatus();
}

absl::Status OverworldEditor::Undo() {
  if (MinishActive() && minish_)
    return minish_->Undo();
  // While the Annotate tool is on, Undo steps through annotation changes.
  // They have their own history and never touch map data.
  if (canvas_renderer_ && canvas_renderer_->annotation_tool().active())
    return canvas_renderer_->annotation_tool().Undo();
  FinishScratchEdit("Edit scratch layout");
  lyra_canvas_.FinishStroke(undo_manager_);
  if (is_lyra_preview() && !lyra_a0_terrain_writable()) {
    return absl::FailedPreconditionError("Lyra preview is read-only");
  }
  // Finalize any pending paint operation first
  FinalizePaintOperation();
  RETURN_IF_ERROR(undo_manager_.Undo());
  // Invalidate the focused marker before a same-frame edit reuses its depth.
  if (palette_history_link_)
    palette_history_link_->Observe();
  SyncLiveProposalsAfterHistory();
  MarkTile16UsageDirty();
  return absl::OkStatus();
}

absl::Status OverworldEditor::Redo() {
  if (MinishActive() && minish_)
    return minish_->Redo();
  if (canvas_renderer_ && canvas_renderer_->annotation_tool().active())
    return canvas_renderer_->annotation_tool().Redo();
  FinishScratchEdit("Edit scratch layout");
  lyra_canvas_.FinishStroke(undo_manager_);
  if (is_lyra_preview() && !lyra_a0_terrain_writable()) {
    return absl::FailedPreconditionError("Lyra preview is read-only");
  }
  FinalizePaintOperation();
  RETURN_IF_ERROR(undo_manager_.Redo());
  if (palette_history_link_)
    palette_history_link_->Observe();
  SyncLiveProposalsAfterHistory();
  MarkTile16UsageDirty();
  return absl::OkStatus();
}

// ============================================================================

absl::Status OverworldEditor::SyncProjectGraphicsPreview(bool force) {
  const std::string path = ProjectGraphicsPath();
  if (!force && path == graphics_preview_config_path_) {
    if (path.empty()) {
      return absl::OkStatus();
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - last_graphics_preview_poll_ < std::chrono::milliseconds(250)) {
      return absl::OkStatus();
    }
    last_graphics_preview_poll_ = now;
    bool changed = graphics_preview_file_mtimes_.empty();
    std::error_code ec;
    for (const auto& [file_path, recorded_time] :
         graphics_preview_file_mtimes_) {
      const auto current_time = std::filesystem::last_write_time(file_path, ec);
      if (ec || current_time != recorded_time) {
        changed = true;
        break;
      }
    }
    if (!changed) {
      return absl::OkStatus();
    }
  }
  if (path != graphics_preview_config_path_) {
    graphics_preview_baseline_.clear();
    graphics_display_overrides_.clear();
    graphics_preview_file_mtimes_.clear();
    overworld_.SetGraphicsPreview({});
    RETURN_IF_ERROR(overworld_.SetGraphicsDisplayOverrides({}));
  }
  std::vector<std::filesystem::path> files;
  zelda3::OverworldGraphicsDisplayOverrides display_overrides;
  auto preview_or =
      core::LoadOverworldGraphicsPreview(path, &files, &display_overrides);
  if (!preview_or.ok()) {
    if (!force && path == graphics_preview_config_path_) {
      return absl::OkStatus();
    }
    return preview_or.status();
  }
  std::map<std::filesystem::path, std::filesystem::file_time_type> mtimes;
  std::error_code ec;
  for (const auto& file_path : files) {
    const auto ftime = std::filesystem::last_write_time(file_path, ec);
    if (!ec) {
      mtimes[file_path] = ftime;
    }
  }
  graphics_preview_baseline_ = std::move(*preview_or);
  graphics_display_overrides_ = std::move(display_overrides);
  graphics_preview_config_path_ = path;
  graphics_preview_file_mtimes_ = std::move(mtimes);
  last_graphics_preview_poll_ = std::chrono::steady_clock::now();
  return RefreshPendingProjectGraphics();
}

absl::Status OverworldEditor::LoadGraphics() {
  gfx::ScopedTimer timer("LoadGraphics");

  LOG_DEBUG("OverworldEditor", "Loading overworld.");
  const auto layout = rom_->InspectLyraLayout();
  if (layout.presence == rom::LyraLayoutPresence::kValid &&
      layout.revision < 3) {
    // The model can inspect legacy overlays, but the read-only canvas does not
    // yet qualify their final compositing for this descriptor format.
    show_bg_subscreen_layer_ = false;
    show_fg_subscreen_layer_ = false;
    show_event_overlay_preview_ = false;
    event_overlay_edit_mode_ = false;
    event_overlay_erase_tool_ = false;
    overworld_.set_game_state(game_state_);
    RETURN_IF_ERROR(overworld_.LoadLyraTerrainPreview(rom_));
    current_map_ = 0xA0;
    current_world_ = 2;
    overworld_.set_current_map(current_map_);
    overworld_.set_current_world(current_world_);
    RETURN_IF_ERROR(overworld_.EnsureMapBuilt(current_map_));
    current_parent_ = overworld_.overworld_map(current_map_)->parent();
    palette_ = overworld_.current_area_palette();
    if (map_texture_) {
      map_texture_->ResetMapBitmaps();
    }
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(SyncProjectGraphicsPreview(true));
  // Load the Link to the Past overworld.
  {
    gfx::ScopedTimer load_timer("Overworld::Load");
    overworld_.set_game_state(game_state_);
    RETURN_IF_ERROR(overworld_.Load(rom_));
  }
  palette_ = overworld_.current_area_palette();

  // Fix: Set transparency for the first color of each 16-color subpalette
  // This ensures the background color (backdrop) shows through
  for (size_t i = 0; i < palette_.size(); i += 16) {
    if (i < palette_.size()) {
      palette_[i].set_transparent(true);
    }
  }

  LOG_DEBUG("OverworldEditor", "Loading overworld graphics (optimized).");

  // Phase 1: Create bitmaps without textures for faster loading
  // This avoids blocking the main thread with GPU texture creation
  {
    gfx::ScopedTimer gfx_timer("CreateBitmapWithoutTexture_Graphics");
    current_gfx_bmp_.Create(0x80, kOverworldMapSize, 0x08,
                            overworld_.current_graphics());
    current_gfx_bmp_.SetPalette(palette_);
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, &current_gfx_bmp_);
  }

  LOG_DEBUG("OverworldEditor",
            "Loading overworld tileset (deferred textures).");
  {
    gfx::ScopedTimer tileset_timer("CreateBitmapWithoutTexture_Tileset");
    tile16_blockset_bmp_.Create(0x80, 0x2000, 0x08,
                                overworld_.tile16_blockset_data());
    tile16_blockset_bmp_.SetPalette(palette_);
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, &tile16_blockset_bmp_);
  }
  map_blockset_loaded_ = true;

  // Copy the tile16 data into individual tiles.
  const auto& tile16_blockset_data = overworld_.tile16_blockset_data();
  LOG_DEBUG("OverworldEditor", "Loading overworld tile16 graphics.");

  {
    gfx::ScopedTimer tilemap_timer("CreateTilemap");
    tile16_blockset_ =
        gfx::CreateTilemap(renderer_, tile16_blockset_data, 0x80, 0x2000,
                           kTile16Size, zelda3::kNumTile16Individual, palette_);

    // Queue texture creation for the tile16 blockset atlas
    if (tile16_blockset_.atlas.is_active() &&
        tile16_blockset_.atlas.surface()) {
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::CREATE, &tile16_blockset_.atlas);
    }
  }

  // Phase 2: reset map bitmaps and leave them fully on-demand.
  // The canvas/navigation path will materialize only the visible/current maps.
  if (map_texture_) {
    map_texture_->ResetMapBitmaps();
  }

  // Sprite overlays read the active map when drawn. The same sprite ID
  // can use different OBJ tiles and colors on every map and phase.
  return absl::OkStatus();
}

void OverworldEditor::ProcessDeferredTextures() {
  if (map_texture_)
    map_texture_->ProcessDeferredTextures();
}

const gfx::Bitmap* OverworldEditor::AreaScreenBitmap(int map_id) {
  if (map_id < 0 || map_id >= overworld_.materialized_map_count()) {
    return nullptr;
  }
  EnsureMapTexture(map_id);
  const gfx::Bitmap& bitmap = maps_bmp_[map_id];
  return bitmap.is_active() && bitmap.texture() ? &bitmap : nullptr;
}

void OverworldEditor::EnsureMapTexture(int map_index) {
  if (map_texture_ && !IsProjectTerrainMap(map_index))
    map_texture_->EnsureMapTexture(map_index);
}

void OverworldEditor::InitMapTextureCoordinator() {
  MapTextureContext ctx;
  ctx.overworld = &overworld_;
  ctx.maps_bmp = &maps_bmp_;
  ctx.renderer = renderer_;
  ctx.current_world = &current_world_;
  ctx.current_map = &current_map_;
  ctx.refresh_map_on_demand = [this](int map_index) {
    this->RefreshOverworldMapOnDemand(map_index);
  };
  ctx.canvas_layout = [this]() {
    return GetCanvasLayout();
  };
  map_texture_ = std::make_unique<OverworldMapTextureCoordinator>(ctx);
}

void OverworldEditor::InitMapRefreshCoordinator() {
  MapRefreshContext ctx;
  ctx.rom = rom_;
  ctx.overworld = &overworld_;
  ctx.maps_bmp = &maps_bmp_;
  ctx.tile16_blockset = &tile16_blockset_;
  ctx.current_gfx_bmp = &current_gfx_bmp_;
  ctx.current_graphics_set = &current_graphics_set_;
  ctx.palette = &palette_;
  ctx.renderer = renderer_;
  ctx.tile16_editor = &tile16_editor_;
  ctx.current_world = &current_world_;
  ctx.current_map = &current_map_;
  ctx.current_blockset = &current_blockset_;
  ctx.game_state = &game_state_;
  ctx.map_blockset_loaded = &map_blockset_loaded_;
  ctx.status = &status_;
  ctx.ensure_map_texture = [this](int map_index) {
    this->EnsureMapTexture(map_index);
  };
  ctx.invalidate_overlay_layers = [this]() {
    if (canvas_renderer_) {
      canvas_renderer_->InvalidateOverlayLayers();
    }
  };
  map_refresh_ = std::make_unique<MapRefreshCoordinator>(ctx);
}

void OverworldEditor::HandleMapInteraction() {
  if (auto* nav = ActiveCanvasNav())
    nav->HandleMapInteraction();
}

void OverworldEditor::ScrollBlocksetCanvasToCurrentTile() {
  if (canvas_nav_)
    canvas_nav_->ScrollBlocksetCanvasToCurrentTile();
}

namespace {

void PresentOverworldGraphicsTarget(WorkspaceWindowManager* window_manager,
                                    EditorManager* manager, size_t session_id,
                                    bool was_open, bool stay_in_overworld) {
  if (!stay_in_overworld) {
    manager->SwitchToEditor(EditorType::kGraphics, true);
    return;
  }
  if (window_manager == nullptr) {
    return;
  }
  window_manager->SetWindowPinned(session_id, "graphics.pixel_editor", true);
  if (!was_open) {
    if (!window_manager->OpenWindowFloating(session_id,
                                            "graphics.pixel_editor")) {
      window_manager->OpenWindow(session_id, "graphics.pixel_editor");
    }
  } else {
    window_manager->OpenWindow(session_id, "graphics.pixel_editor");
  }
}

}  // namespace

absl::Status OverworldEditor::CommitGraphicsPreviewTile(
    int parent_map_id, uint16_t char_id,
    const std::array<uint8_t, 64>& pixels) {
  if (!overworld_.is_loaded()) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }
  graphics_preview_baseline_[parent_map_id][char_id] = pixels;
  auto preview = graphics_preview_baseline_;
  if (graphics_source_) {
    const auto* owner = TerrainProject();
    if (graphics_source_project_ == owner && owner &&
        graphics_source_->portable_catalog() == ProjectGraphicsPath() &&
        graphics_source_->source_root() ==
            owner->GetAbsolutePath(owner->git_repository)) {
      ASSIGN_OR_RETURN(const auto pending,
                       graphics_source_->PendingGraphicsPreview());
      for (const auto& [parent, characters] : pending) {
        for (const auto& [id, pending_pixels] : characters) {
          preview[parent][id] = pending_pixels;
        }
      }
    }
  }
  overworld_.SetGraphicsPreview(std::move(preview));
  current_graphics_set_.clear();
  for (int i = 0; i < zelda3::kNumOverworldMaps; ++i) {
    const auto* map = overworld_.overworld_map(i);
    if (map != nullptr && map->parent() == parent_map_id) {
      ForceRefreshGraphics(i);
      maps_bmp_[i].set_modified(true);
    }
  }
  RETURN_IF_ERROR(RefreshTile16Blockset());
  RefreshOverworldMapOnDemand(current_map_);
  return absl::OkStatus();
}

absl::Status OverworldEditor::OpenGraphicsForTile16Quadrant(
    int tile16_id, int quadrant, bool stay_in_overworld) {
  return OpenGraphicsForTile16QuadrantOnMap(current_map_, tile16_id, quadrant,
                                            stay_in_overworld,
                                            /*navigating=*/false);
}

absl::Status OverworldEditor::OpenGraphicsForTile16QuadrantOnMap(
    int source_map_id, int tile16_id, int quadrant, bool stay_in_overworld,
    bool navigating, std::optional<int> palette_preview) {
  if (rom_ == nullptr || !rom_->is_loaded() || game_data_ == nullptr ||
      !overworld_.is_loaded()) {
    return absl::FailedPreconditionError("Overworld ROM session is not loaded");
  }
  if (tile16_id < 0 ||
      tile16_id >= static_cast<int>(overworld_.tiles16().size())) {
    return absl::InvalidArgumentError("Selected Tile16 is unavailable");
  }
  auto* manager = static_cast<EditorManager*>(dependencies_.custom_data);
  if (manager == nullptr) {
    return absl::FailedPreconditionError("Graphics editor is unavailable");
  }
  if (source_map_id < 0 || source_map_id >= zelda3::kNumOverworldMaps ||
      quadrant < 0 || quadrant > 3) {
    return absl::InvalidArgumentError("Selected map or quadrant is invalid");
  }
  FinalizePaintOperation();
  RefreshMapsForSheetEdits();
  RETURN_IF_ERROR(overworld_.EnsureMapBuilt(source_map_id));
  const auto* map = overworld_.overworld_map(source_map_id);
  if (map == nullptr || !map->is_built()) {
    return absl::FailedPreconditionError("Selected overworld map is not built");
  }
  const auto source_definitions = overworld_.Tiles16ForMap(source_map_id);
  if (tile16_id >= static_cast<int>(source_definitions.size())) {
    return absl::OutOfRangeError("Tile16 id is outside the map definitions");
  }
  // A palette-row preview is display state for this context only. The saved
  // tile stays untouched; every renderer below draws `with_preview` instead.
  const gfx::Tile16 saved_tile = source_definitions[tile16_id];
  std::optional<int> preview_row = palette_preview;
  if (preview_row &&
      (*preview_row < 0 || *preview_row > 7 ||
       *preview_row ==
           (zelda3::Tile16QuadrantInfo(saved_tile, quadrant).palette_ & 7))) {
    preview_row.reset();
  }
  const auto with_preview = [preview_row, quadrant](gfx::Tile16 tile) {
    return preview_row ? WithOverworldQuadrantPalette(std::move(tile), quadrant,
                                                      *preview_row)
                       : tile;
  };
  auto context = MakeOverworldGraphicsEditContext(
      *map, with_preview(saved_tile), tile16_id, quadrant, game_data_);
  if (!context.ok()) {
    return context.status();
  }
  const auto* owner = game_data_;
  const auto attach_preview_commits = [this, owner](GraphicsEditContext& ctx,
                                                    int parent_map_id) {
    for (auto& target : ctx.targets) {
      if (!target.is_4bpp_preview) {
        continue;
      }
      const uint16_t char_id = target.preview_character_id;
      target.commit_preview_pixels =
          [this, owner, parent_map_id,
           char_id](const std::array<uint8_t, 64>& pixels) {
            if (game_data_ != owner || !overworld_.is_loaded()) {
              return absl::FailedPreconditionError(
                  "Overworld source session changed");
            }
            return CommitGraphicsPreviewTile(parent_map_id, char_id, pixels);
          };
    }
  };
  attach_preview_commits(*context, map->parent());
  // Keep the source map's resolved assignments, palette, parent, and special
  // area state. The copied renderer reads live tile/map definitions and every
  // watched sheet from this ROM session on each preview refresh.
  auto preview_map = std::make_shared<zelda3::OverworldMap>(*map);
  context->resolve_live_source = [this, owner, source_map_id, tile16_id,
                                  quadrant, attach_preview_commits,
                                  with_preview](GraphicsEditContext& fresh) {
    if (game_data_ != owner || !overworld_.is_loaded()) {
      return absl::FailedPreconditionError("Overworld source session changed");
    }
    const auto live_definitions = overworld_.Tiles16ForMap(source_map_id);
    if (tile16_id >= static_cast<int>(live_definitions.size())) {
      return absl::FailedPreconditionError("Overworld source session changed");
    }
    RETURN_IF_ERROR(SyncProjectGraphicsPreview());
    overworld_.SyncAreaProperties(source_map_id);
    auto* live = overworld_.mutable_overworld_map(source_map_id);
    if (!live) {
      return absl::FailedPreconditionError("Overworld map is not loaded");
    }
    live->LoadAreaGraphics();
    RETURN_IF_ERROR(live->LoadPalette());
    auto resolved = MakeOverworldGraphicsEditContext(
        *live, with_preview(live_definitions[tile16_id]), tile16_id, quadrant,
        owner);
    if (!resolved.ok())
      return resolved.status();
    attach_preview_commits(*resolved, live->parent());
    fresh = std::move(*resolved);
    return absl::OkStatus();
  };
  context->limitation += " Palette colors follow live edits.";
  context->refresh_palettes =
      [this, preview_map, owner, source_map_id, tile16_id, quadrant,
       with_preview](GraphicsEditContext& source) -> absl::Status {
    if (game_data_ != owner || !overworld_.is_loaded()) {
      return absl::FailedPreconditionError("Overworld source session changed");
    }
    const auto live_definitions = overworld_.Tiles16ForMap(source_map_id);
    if (tile16_id >= static_cast<int>(live_definitions.size())) {
      return absl::FailedPreconditionError("Overworld source session changed");
    }
    RETURN_IF_ERROR(preview_map->LoadPalette());
    auto refreshed = MakeOverworldGraphicsEditContext(
        *preview_map, with_preview(live_definitions[tile16_id]), tile16_id,
        quadrant, owner);
    if (!refreshed.ok())
      return refreshed.status();
    return UpdateGraphicsContextPalettes(source, std::move(*refreshed));
  };
  context->preview_revision = [this, owner, source_map_id,
                               preview_row]() -> absl::StatusOr<uint64_t> {
    if (game_data_ != owner || !overworld_.is_loaded())
      return absl::FailedPreconditionError("Overworld source session changed");
    constexpr uint64_t kPrime = 1099511628211ULL;
    uint64_t hash = 1469598103934665603ULL;
    auto add = [&](uint64_t value) {
      hash = (hash ^ value) * kPrime;
    };
    add(preview_row ? static_cast<uint64_t>(*preview_row) + 1 : 0);
    add(palette_history_link_ ? palette_history_link_->epoch : 0);
    for (const auto& tile : overworld_.Tiles16ForMap(source_map_id))
      for (const auto& quadrant : tile.tiles_info)
        add(gfx::TileInfoToWord(quadrant));
    const auto& placements =
        overworld_.GetMapTiles(zelda3::WorldForOverworldMap(source_map_id));
    const int local =
        source_map_id - zelda3::WorldForOverworldMap(source_map_id) * 0x40;
    const int x0 = (local % 8) * 32;
    const int y0 = (local / 8) * 32;
    for (int x = x0; x < x0 + 32; ++x) {
      if (x >= static_cast<int>(placements.size()) ||
          y0 + 32 > static_cast<int>(placements[x].size()))
        return absl::FailedPreconditionError("Overworld source grid changed");
      for (int y = y0; y < y0 + 32; ++y)
        add(placements[x][y]);
    }
    return hash;
  };
  context->render_preview =
      [this, preview_map, owner, source_map_id, tile16_id,
       with_preview]() -> absl::StatusOr<usage_preview::PreviewImage> {
    if (game_data_ != owner || !overworld_.is_loaded()) {
      return absl::FailedPreconditionError(
          "Overworld graphics source session has changed");
    }
    std::set<uint16_t> ids;
    for (int slot = 0; slot < 8; ++slot) {
      ids.insert(preview_map->static_graphics(slot));
    }
    ids.insert(preview_map->animated_sheet());
    preview_map->SetGraphicsSheetOverrides(
        usage_preview::SnapshotSessionSheets(ids, owner));
    if (const auto* live_map = overworld_.overworld_map(source_map_id)) {
      preview_map->SetGraphicsPreview(live_map->graphics_preview());
      preview_map->SetGraphicsDisplayOverride(
          live_map->graphics_display_override());
    }
    RETURN_IF_ERROR(preview_map->BuildTileset());
    auto definitions = overworld_.Tiles16ForMap(source_map_id);
    // The preview row reaches every placement on the map: the Tile16 is shared.
    if (tile16_id >= 0 && tile16_id < static_cast<int>(definitions.size())) {
      definitions[tile16_id] = with_preview(definitions[tile16_id]);
    }
    RETURN_IF_ERROR(preview_map->BuildTiles16Gfx(
        definitions, static_cast<int>(definitions.size())));
    const int world = zelda3::WorldForOverworldMap(source_map_id);
    RETURN_IF_ERROR(preview_map->BuildBitmap(overworld_.GetMapTiles(world)));
    usage_preview::PreviewImage image;
    image.width = 512;
    image.height = 512;
    image.pixels = preview_map->bitmap_data();
    image.index0_transparent = false;
    const auto& palette = preview_map->current_palette();
    for (size_t i = 0; i < palette.size() && i < image.colors.size(); ++i) {
      const auto rgb = palette[i].rgb();
      image.colors[i] =
          SDL_Color{static_cast<uint8_t>(rgb.x), static_cast<uint8_t>(rgb.y),
                    static_cast<uint8_t>(rgb.z), 255};
    }
    return image;
  };
  context->return_to_source = [this, manager, source_map_id, tile16_id]() {
    manager->SwitchToEditor(EditorType::kOverworld, true);
    SelectMapForEditing(source_map_id, false);
    RequestTile16Selection(tile16_id);
    if (dependencies_.window_manager) {
      dependencies_.window_manager->OpenWindow(
          OverworldPanelIds::kTile16Editor);
    }
  };
  context->nav_summary = FormatOverworldNavSummary(
      OverworldNavState{source_map_id, tile16_id, quadrant});
  const auto target = PaletteTargetForMap(overworld_, source_map_id, tile16_id);
  const auto uses =
      CountPalettePlacements(overworld_, source_map_id, tile16_id, target);
  context->palette_nav =
      BuildOverworldPaletteView(*map, saved_tile, tile16_id, quadrant,
                                preview_row, uses.local, game_data_);
  if (context->palette_nav.available) {
    context->palette_nav.scope = absl::StrFormat(
        "Tile16 $%03X · %d placement%s on %d map%s (%d on this map)", tile16_id,
        uses.total, uses.total == 1 ? "" : "s", uses.maps,
        uses.maps == 1 ? "" : "s", uses.local);
  }

  if (!palette_history_link_) {
    palette_history_link_ = std::make_shared<PaletteHistoryLink>();
  }
  palette_history_link_->history = &undo_manager_;
  {
    const std::weak_ptr<PaletteHistoryLink> weak = palette_history_link_;
    context->history_epoch = [weak]() -> uint64_t {
      const auto link = weak.lock();
      return link ? link->epoch : 0;
    };
    context->history_epoch_at_open = context->history_epoch();
    // Handed out once, right after the Apply that recorded it.
    context->take_applied_history_step =
        [weak, source_map_id, tile16_id,
         quadrant]() -> std::unique_ptr<UndoAction> {
      const auto link = weak.lock();
      if (!link || !link->pending) {
        return nullptr;
      }
      static constexpr const char* kQuadrants[] = {"TL", "TR", "BL", "BR"};
      PaletteHistoryRecord record = std::move(*link->pending);
      link->pending.reset();
      return MakeAppliedPaletteStep(
          weak, std::move(record),
          absl::StrFormat("Tile16 $%03X %s palette (Overworld history)",
                          tile16_id, kQuadrants[quadrant & 3]));
    };
  }
  context->navigate =
      [this, owner, source_map_id, tile16_id, quadrant, stay_in_overworld,
       preview_row, target](const GraphicsNavRequest& request) -> absl::Status {
    if (game_data_ != owner || !overworld_.is_loaded()) {
      return absl::FailedPreconditionError("Overworld source session changed");
    }
    using Kind = GraphicsNavRequest::Kind;
    if (request.kind == Kind::kStepPalette ||
        request.kind == Kind::kSetPalette ||
        request.kind == Kind::kCancelPalette) {
      // Display-only: re-resolve the same target with another row. No write.
      // Read the live row: an Overworld undo may have changed it meanwhile.
      const auto live = overworld_.Tiles16ForMap(source_map_id);
      if (tile16_id >= static_cast<int>(live.size())) {
        return absl::FailedPreconditionError(
            "Overworld source session changed");
      }
      const int saved_row =
          zelda3::Tile16QuadrantInfo(live[tile16_id], quadrant).palette_ & 7;
      const auto next_row =
          ResolveOverworldPalettePreview(saved_row, preview_row, request);
      if (next_row == preview_row) {
        return absl::OkStatus();
      }
      return OpenGraphicsForTile16QuadrantOnMap(source_map_id, tile16_id,
                                                quadrant, stay_in_overworld,
                                                /*navigating=*/true, next_row);
    }
    if (request.kind == Kind::kRefresh) {
      // A history step ran elsewhere (marker Undo/Redo). Re-resolve this same
      // target from the live model and drop any stale preview. No write.
      return OpenGraphicsForTile16QuadrantOnMap(
          source_map_id, tile16_id, quadrant, stay_in_overworld,
          /*navigating=*/true, std::nullopt);
    }
    if (request.kind == Kind::kApplyPalette) {
      if (source_map_id >= overworld_.materialized_map_count() ||
          target != PaletteTargetForMap(overworld_, source_map_id, tile16_id)) {
        return absl::FailedPreconditionError(
            "The Tile16 destination changed. Reopen the tile before applying.");
      }
      return ApplyFocusedQuadrantPalette(source_map_id, tile16_id, quadrant,
                                         preview_row, stay_in_overworld);
    }
    const OverworldNavState current{source_map_id, tile16_id, quadrant};
    const int world = zelda3::WorldForOverworldMap(source_map_id);
    const auto next = ResolveOverworldNavigation(
        current, request, overworld_.GetMapTiles(world),
        zelda3::kNumOverworldMaps,
        static_cast<int>(overworld_.Tiles16ForMap(source_map_id).size()));
    if (!next.ok()) {
      return next.status();
    }
    // Re-resolve map, area, sheet, flip, palette and render_preview from the
    // live session exactly like the first open. Nothing is written.
    return OpenGraphicsForTile16QuadrantOnMap(next->map_id, next->tile16_id,
                                              next->quadrant, stay_in_overworld,
                                              /*navigating=*/true);
  };
  auto* editor_set = manager->GetCurrentEditorSet();
  if (editor_set == nullptr || editor_set->GetGraphicsEditor() == nullptr) {
    return absl::FailedPreconditionError("Graphics editor is unavailable");
  }
  auto* gfx_editor = editor_set->GetGraphicsEditor();
  if (auto world = zelda3::WindowWorldForOverworldMap(source_map_id);
      world.has_value()) {
    gfx_editor->SetOosgEditWorld(*world);
  }
  const bool was_open = dependencies_.window_manager != nullptr &&
                        dependencies_.window_manager->IsWindowOpen(
                            dependencies_.session_id, "graphics.pixel_editor");
  RETURN_IF_ERROR(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  RETURN_IF_ERROR(gfx_editor->OpenInContext(std::move(*context)));
  if (navigating) {
    // Already presenting this focused session: keep docks, visibility, focus.
    return absl::OkStatus();
  }
  PresentOverworldGraphicsTarget(dependencies_.window_manager, manager,
                                 dependencies_.session_id, was_open,
                                 stay_in_overworld);
  // Suppress the inspector without publishing a close or discarding its
  // floating placement. Return to source reopens it in the same session.
  if (!stay_in_overworld && dependencies_.window_manager) {
    auto* windows = dependencies_.window_manager;
    const auto session = dependencies_.session_id;
    windows->RestoreVisibilityState(
        session, {{OverworldPanelIds::kTile16Editor, false}});
    // The first Graphics activation queues its default docks after
    // OpenInContext. Apply the focused visibility after those defaults too.
    const auto revision = gfx_editor->state().source_context_revision;
    manager->QueueDeferredAction([manager, session, revision] {
      if (manager->GetCurrentSessionId() != session)
        return;
      auto* set = manager->GetCurrentEditorSet();
      auto* graphics = set ? set->GetGraphicsEditor() : nullptr;
      if (!graphics || manager->GetCurrentEditor() != graphics)
        return;
      const auto& state = graphics->state();
      if (state.source_context_revision != revision || !state.SourceTarget() ||
          state.SourceTarget()->is_4bpp_preview)
        return;
      auto& windows = manager->window_manager();
      windows.RestoreVisibilityState(
          session, {
                       {OverworldPanelIds::kTile16Editor, false},
                       {"graphics.pixel_editor", true},
                       {"graphics.sheet_browser_v2", false},
                       {"graphics.usage_preview", false},
                       {"graphics.palette_controls", false},
                       {"graphics.scratch", false},
                   });
      if (ImGui::GetCurrentContext()) {
        const auto name =
            windows.GetWorkspaceWindowName(session, "graphics.pixel_editor");
        if (!name.empty())
          ImGui::SetWindowFocus(name.c_str());
      }
    });
  }
  return absl::OkStatus();
}

absl::Status OverworldEditor::ApplyFocusedQuadrantPalette(
    int source_map_id, int tile16_id, int quadrant,
    std::optional<int> preview_row, bool stay_in_overworld) {
  if (!preview_row) {
    return absl::OkStatus();  // Nothing is previewed, so nothing to write.
  }
  if (rom_ == nullptr || !rom_->is_loaded() || !all_gfx_loaded_ ||
      !map_blockset_loaded_) {
    return absl::FailedPreconditionError("The Tile16 editor is not ready");
  }
  if (tile16_id < 0 || tile16_id >= EditableTile16Count()) {
    return absl::OutOfRangeError("Tile16 is outside the editable definitions");
  }
  // Pending map/scratch edits may push history; settle them first so the
  // Apply is measured against a stable stack.
  FinishScratchEdit("Edit scratch layout");
  lyra_canvas_.FinishStroke(undo_manager_);
  FinalizePaintOperation();
  const size_t depth_before = undo_manager_.UndoStackSize();
  const auto definitions = overworld_.Tiles16ForMap(source_map_id);
  if (tile16_id >= static_cast<int>(definitions.size()) || quadrant < 0 ||
      quadrant > 3 || *preview_row < 0 || *preview_row > 7) {
    return absl::InvalidArgumentError("Palette destination is invalid");
  }
  // Bind history to the previewed page or base bank. Graphics navigation
  // leaves the Overworld selection (and its page provider) untouched.
  const auto edit = FocusedPaletteCommit(
      PaletteTargetForMap(overworld_, source_map_id, tile16_id), tile16_id,
      definitions[tile16_id], quadrant, *preview_row);
  ASSIGN_OR_RETURN(auto action,
                   tile16_editor_.PrepareDefinitionImport(
                       {edit}, absl::StrFormat("Edit Tile16 0x%03X", tile16_id),
                       /*route_active_page_overrides=*/false));
  if (action) {
    RETURN_IF_ERROR(action->Redo());
    undo_manager_.Push(std::move(action));
  }
  if (!palette_history_link_) {
    palette_history_link_ = std::make_shared<PaletteHistoryLink>();
  }
  palette_history_link_->history = &undo_manager_;
  palette_history_link_->pending.reset();
  // Offer a chronological Graphics marker only when exactly one new source
  // step landed on top. A merged or evicted step cannot be tracked safely, so
  // the panel keeps the explicit "undo in the Overworld" notice instead.
  if (undo_manager_.UndoStackSize() == depth_before + 1) {
    palette_history_link_->Observe();
    palette_history_link_->pending = palette_history_link_->RecordApply(
        undo_manager_.UndoStackSize(), undo_manager_.GetUndoDescription());
  }
  palette_history_link_->prepare = [this]() -> absl::Status {
    if (canvas_renderer_ && canvas_renderer_->annotation_tool().active()) {
      return absl::FailedPreconditionError(
          "Finish the Overworld annotation first");
    }
    FinishScratchEdit("Edit scratch layout");
    lyra_canvas_.FinishStroke(undo_manager_);
    if (is_lyra_preview() && !lyra_a0_terrain_writable()) {
      return absl::FailedPreconditionError("Lyra preview is read-only");
    }
    FinalizePaintOperation();
    return absl::OkStatus();
  };
  palette_history_link_->finished = [this]() {
    SyncLiveProposalsAfterHistory();
    MarkTile16UsageDirty();
  };
  current_tile16_ = tile16_editor_.current_tile16();
  // Re-resolve from the now-saved row and drop the preview.
  return OpenGraphicsForTile16QuadrantOnMap(source_map_id, tile16_id, quadrant,
                                            stay_in_overworld,
                                            /*navigating=*/true, std::nullopt);
}

absl::Status OverworldEditor::OpenSheetInGraphicsEditor(
    int sheet_id, bool stay_in_overworld) {
  if (sheet_id < 0 || sheet_id >= static_cast<int>(zelda3::kNumGfxSheets)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid graphics sheet 0x%02X", sheet_id));
  }
  auto* manager = static_cast<EditorManager*>(dependencies_.custom_data);
  if (manager == nullptr) {
    return absl::FailedPreconditionError("Editor manager is unavailable");
  }
  auto* editor_set = manager->GetCurrentEditorSet();
  if (editor_set == nullptr || editor_set->GetGraphicsEditor() == nullptr) {
    return absl::FailedPreconditionError("Graphics editor is unavailable");
  }
  auto* gfx_editor = editor_set->GetGraphicsEditor();
  if (auto world = zelda3::WindowWorldForOverworldMap(current_map_);
      world.has_value()) {
    gfx_editor->SetOosgEditWorld(*world);
  }
  const bool was_open = dependencies_.window_manager != nullptr &&
                        dependencies_.window_manager->IsWindowOpen(
                            dependencies_.session_id, "graphics.pixel_editor");
  RETURN_IF_ERROR(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  gfx_editor->SelectSheet(static_cast<uint16_t>(sheet_id));
  PresentOverworldGraphicsTarget(dependencies_.window_manager, manager,
                                 dependencies_.session_id, was_open,
                                 stay_in_overworld);
  return absl::OkStatus();
}

void OverworldEditor::RequestTile16Selection(int tile_id) {
  if (tile_id < 0 || tile_id >= EditableTile16Count()) {
    return;
  }

  // An explicit pick (even the same tile) replaces the transient brush.
  // The copied payload and saved scratch pages remain available.
  if (selection_brush() || scratch_select_active_) {
    ClearSelectionBrush();
    scratch_select_active_ = scratch_selecting_ = false;
    SetEditingMode(EditingMode::DRAW_TILE);
  }

  if (!rom_ || !rom_->is_loaded() || !all_gfx_loaded_ ||
      !map_blockset_loaded_) {
    current_tile16_ = tile_id;
    pending_tile16_selection_after_gfx_ = tile_id;
    return;
  }

  pending_tile16_selection_after_gfx_.reset();

  if (tile_id == tile16_editor_.current_tile16()) {
    current_tile16_ = tile_id;
    auto status = tile16_editor_.SetCurrentTile(tile_id);
    if (!status.ok()) {
      LOG_WARN("OverworldEditor", "Failed to refresh selected Tile16 %d: %s",
               tile_id, status.message().data());
    }
    return;
  }

  tile16_editor_.RequestTileSwitch(tile_id);
  current_tile16_ = tile16_editor_.current_tile16();
}

absl::Status OverworldEditor::Clear() {
  GetPencilLink().revoke(this);
  ResetMinish();
  CancelScreenColorEdit();
  pending_entity_insertion_.reset();
  current_entity_ = nullptr;
  dragged_entity_ = nullptr;
  is_dragging_entity_ = false;
  dragged_entity_free_movement_ = false;
  editing_target_.reset();
  item_placement_armed_ = false;
  if (canvas_renderer_) {
    canvas_renderer_->CancelEntityDrag();
    canvas_renderer_->InvalidateOverlayLayers();
    canvas_renderer_->InvalidateEventOverlayLayers();
  }
  pending_event_overlay_map_id_.reset();
  event_overlay_edit_mode_ = false;
  event_overlay_erase_tool_ = false;
  RetireShapePresetThumbnails();
  shape_presets_.ClearScope(ShapePresetScope::kProject);
  shape_presets_project_path_.clear();
  shape_presets_initialized_ = false;
  active_shape_preset_.reset();
  if (sidebar_)
    sidebar_->InvalidateTile16ReferenceContext();
  graphics_source_.reset();
  graphics_source_project_ = nullptr;
  graphics_source_open_ = false;
  graphics_import_applied_ = false;
  graphics_import_asset_.reset();
  graphics_import_plan_.reset();
  graphics_import_pack_.clear();
  graphics_preview_baseline_.clear();
  graphics_display_overrides_.clear();
  graphics_preview_file_mtimes_.clear();
  graphics_preview_config_path_.clear();
  lyra_canvas_.Reset();
  if (flight_path_overlay_) {
    flight_path_overlay_->Reset();
  }
  if (collision_overlay_) {
    collision_overlay_->InvalidateCache();
  }
  if (diagnostics_overlay_) {
    diagnostics_overlay_->InvalidateAll();
    diagnostics_overlay_->ClearHighlight();
  }
  pending_tile16_selection_after_gfx_.reset();
  lyra_loaded_rom_sha1_.clear();
  if (is_lyra_preview()) {
    show_bg_subscreen_layer_ = true;
    show_fg_subscreen_layer_ = true;
  }
  live_proposals_.Clear();

  // Unregister palette listener
  if (palette_listener_id_ >= 0) {
    gfx::Arena::Get().UnregisterPaletteListener(palette_listener_id_);
    palette_listener_id_ = -1;
  }

  tile16_editor_.BindPageOverrides(nullptr, {});
  overworld_.Destroy();
  current_graphics_set_.clear();
  all_gfx_loaded_ = false;
  map_blockset_loaded_ = false;
  tile16_usage_maps_dirty_ = true;
  tile16_usage_asm_dirty_ = true;
  tile16_gfx_baseline_set_ = false;
  tile16_usage_snapshot_ = {};
  return absl::OkStatus();
}

void OverworldEditor::UpdateBlocksetSelectorState() {
  if (canvas_nav_)
    canvas_nav_->UpdateBlocksetSelectorState();
}

void OverworldEditor::CycleTileSelection(int delta) {
  const int next =
      std::clamp(current_tile16_ + delta, 0, EditableTile16Count() - 1);
  RequestTile16Selection(next);
}

void OverworldEditor::ToggleMapLock() {
  current_map_lock_ = !current_map_lock_;
}

void OverworldEditor::CancelScreenColorEdit() {
  if (sidebar_) {
    sidebar_->CancelScreenColorEdit();
  }
}

void OverworldEditor::ToggleCanvasFullscreen() {
  overworld_canvas_fullscreen_ = !overworld_canvas_fullscreen_;
}

void OverworldEditor::ToggleTile16EditorWindow() {
  if (!dependencies_.window_manager) {
    return;
  }
  dependencies_.window_manager->ToggleWindow(
      dependencies_.window_manager->GetActiveSessionId(),
      OverworldPanelIds::kTile16Editor);
}

void OverworldEditor::ToggleItemListWindow() {
  if (!dependencies_.window_manager) {
    return;
  }
  dependencies_.window_manager->ToggleWindow(
      dependencies_.window_manager->GetActiveSessionId(),
      OverworldPanelIds::kItemList);
}

void OverworldEditor::SelectAdjacentMap(int dx, int dy) {
  const int world = std::clamp(current_world_, 0, 2);
  const int world_start = OverworldCanvasLayout::WorldStartMap(world);
  const int local = current_map_ - world_start;
  const int rows = std::min(64, DisplayedMapCount() - world_start) / 8;
  const int x = local % 8 + dx;
  const int y = local / 8 + dy;
  if (x < 0 || x >= 8 || y < 0 || y >= rows) {
    return;
  }
  const int target = OverworldCanvasLayout::MapIdFromLocal(world, x, y);
  if (target >= DisplayedMapCount()) {
    return;
  }
  SelectMapForEditing(target, /*respect_pin=*/false);
  if (auto* nav = ActiveCanvasNav()) {
    // Hover does not replace this choice. Suspension still guards it if a
    // caller later opts back into follow.
    nav->SuspendHoverFollowUntilMouseMoves();
    nav->CenterOnMap(target);
  }
}

void OverworldEditor::JumpToMap(int map_id) {
  if (map_id < 0 || map_id >= DisplayedMapCount()) {
    return;
  }
  EnsureUnifiedWorldVisible(OverworldCanvasLayout::WorldForMap(map_id));
  const int world = OverworldCanvasLayout::ClampedWorldForMap(map_id);
  if (IsSplitView()) {
    auto target_pane = split_view_.FindPaneForWorld(world);
    const auto pane = target_pane.value_or(split_view_.active_pane());
    ActivateSplitPane(pane);
    if (split_view_.PaneWorld(pane) != world) {
      SwitchSplitPaneWorld(pane, world, /*center=*/false);
    }
    SelectSplitPaneMap(pane, map_id);
    if (auto* nav = ActiveCanvasNav()) {
      nav->SuspendHoverFollowUntilMouseMoves();
      nav->CenterOnMap(map_id);
    }
    return;
  }
  if (!overworld_.is_loaded()) {
    set_current_map(map_id);
    return;
  }
  if (world != current_world_) {
    SwitchToWorld(world);
  }
  SelectMapForEditing(map_id, /*respect_pin=*/false);
  if (canvas_nav_) {
    // Same as keyboard navigation: hover does not replace this choice.
    canvas_nav_->SuspendHoverFollowUntilMouseMoves();
    canvas_nav_->CenterOnMap(map_id);
  }
}

void OverworldEditor::LocateOverworldTile(int map_id, int world_x,
                                          int world_y) {
  JumpToMap(map_id);
  if (auto* nav = ActiveCanvasNav()) {
    nav->CenterOnWorldTile(world_x, world_y);
  }
}

void OverworldEditor::SetEditingMode(EditingMode mode) {
  if (is_lyra_preview()) {
    return;
  }
  if (mode != current_mode) {
    lyra_canvas_.FinishStroke(undo_manager_);
  }
  current_mode = mode;
  entity_edit_mode_ = EntityEditMode::NONE;
  ow_map_canvas_.SetUsageMode(mode == EditingMode::MOUSE
                                  ? gui::CanvasUsage::kEntityManipulation
                                  : gui::CanvasUsage::kTilePainting);
  SyncSplitCanvasSettings();
}

void OverworldEditor::ToggleFlyLocations() {
  if (!entity_renderer_) {
    return;
  }
  entity_renderer_->set_show_fly_locations(
      !entity_renderer_->show_fly_locations());
}

bool OverworldEditor::fly_locations_visible() const {
  return entity_renderer_ && entity_renderer_->show_fly_locations();
}

void OverworldEditor::SetEntityEditMode(EntityEditMode mode) {
  if (is_lyra_preview() || IsProjectTerrainMap(current_map_)) {
    return;
  }
  entity_edit_mode_ = mode;
  if (mode != EntityEditMode::NONE) {
    // Entity work happens with the select tool.
    current_mode = EditingMode::MOUSE;
    ow_map_canvas_.SetUsageMode(gui::CanvasUsage::kEntityManipulation);
    SyncSplitCanvasSettings();
  }
}

void OverworldEditor::ToggleGrid() {
  auto config = ow_map_canvas_.GetConfig();
  config.enable_grid = !config.enable_grid;
  ow_map_canvas_.ApplyConfigSnapshot(config);
  SyncSplitCanvasSettings();
}

bool OverworldEditor::grid_visible() const {
  return ow_map_canvas_.GetConfig().enable_grid;
}

void OverworldEditor::OpenMapPropertiesWindow() {
  auto* window_manager = dependencies_.window_manager;
  if (!window_manager) {
    return;
  }
  const size_t session_id = window_manager->GetActiveSessionId();
  window_manager->OpenWindowFloating(session_id,
                                     OverworldPanelIds::kMapProperties);
  window_manager->MarkWindowRecentlyUsed(OverworldPanelIds::kMapProperties);
  const std::string window_name = window_manager->GetWorkspaceWindowName(
      session_id, OverworldPanelIds::kMapProperties);
  if (!window_name.empty()) {
    ImGui::SetWindowFocus(window_name.c_str());
  }
}

void OverworldEditor::DrawEditorMenu() {
  auto* window_manager = dependencies_.window_manager;
  const size_t session_id =
      window_manager ? window_manager->GetActiveSessionId() : 0;
  // The labels must outlive every MenuItem call below; a deque keeps the
  // returned pointers valid while more labels are added.
  std::deque<std::string> shortcut_labels;
  const auto shortcut = [this,
                         &shortcut_labels](const char* id) -> const char* {
    shortcut_labels.push_back(
        ShortcutLabelForAction(dependencies_.shortcut_manager, id));
    const std::string& label = shortcut_labels.back();
    return label.empty() ? nullptr : label.c_str();
  };

  {
    auto& link = GetPencilLink();
    const bool active = link.editor == this && link.active();
    const bool available = !MinishActive() && GetCanvasLayout().IsUnified() &&
                           unified_world_visibility().Mask() == 5 &&
                           ActiveCanvasNav() &&
                           ReadLiveMapCell(current_map_, 0, 0).ok();
    if (ImGui::MenuItem(
            active ? "Stop Live Pencil" : "Enable Live Pencil (1 hour)",
            nullptr, active, active || available)) {
      link = {};
      if (!active) {
        link.editor = this;
        link.nav = ActiveCanvasNav();
        link.expires = PencilLink::Clock::now() + std::chrono::hours(1);
      }
    }
    ImGui::SetItemTooltip(
        "Share this Light + Special canvas with paired Yaze Remote. Pencil "
        "strokes change the unsaved map.");
  }
  const bool properties_open =
      window_manager && window_manager->IsWindowOpen(
                            session_id, OverworldPanelIds::kMapProperties);
  const char* map_props_key = shortcut("overworld.toggle_map_properties");
  if (ImGui::MenuItem("Map Properties...", map_props_key ? map_props_key : "M",
                      properties_open)) {
    OpenMapPropertiesWindow();
  }

  ImGui::Separator();

  if (ImGui::BeginMenu("Scratch Workspace")) {
    const auto& pages = scratch_workspace_.state().pages;
    const auto& page = scratch_workspace_.current();
    int current_page_idx = 0;
    for (size_t i = 0; i < pages.size(); ++i) {
      if (pages[i].id == scratch_workspace_.state().selected_id) {
        current_page_idx = static_cast<int>(i);
        break;
      }
    }
    if (ImGui::MenuItem("Previous Layout", nullptr, false,
                        current_page_idx > 0)) {
      FinishScratchEdit("Switch scratch layout");
      scratch_workspace_.Select(pages[current_page_idx - 1].id);
      MarkScratchSpaceDirty();
      (void)RebuildScratchBitmapFromTileData();
    }
    if (ImGui::MenuItem(
            "Next Layout", nullptr, false,
            current_page_idx < static_cast<int>(pages.size()) - 1)) {
      FinishScratchEdit("Switch scratch layout");
      scratch_workspace_.Select(pages[current_page_idx + 1].id);
      MarkScratchSpaceDirty();
      (void)RebuildScratchBitmapFromTileData();
    }
    if (ImGui::MenuItem("New Layout", nullptr, false,
                        pages.size() < ScratchWorkspace::kMaxPages)) {
      BeginScratchEdit();
      (void)scratch_workspace_.AddPage();
      FinishScratchEdit("New scratch layout");
      (void)RebuildScratchBitmapFromTileData();
    }
    if (ImGui::MenuItem("Duplicate Layout", nullptr, false,
                        pages.size() < ScratchWorkspace::kMaxPages)) {
      BeginScratchEdit();
      (void)scratch_workspace_.AddPage(true);
      FinishScratchEdit("Duplicate scratch layout");
      (void)RebuildScratchBitmapFromTileData();
    }
    if (ImGui::MenuItem("Clear Layout")) {
      (void)ClearScratchSpace();
    }
    if (ImGui::MenuItem("Delete Layout", nullptr, false, pages.size() > 1)) {
      BeginScratchEdit();
      (void)scratch_workspace_.DeletePage();
      FinishScratchEdit("Delete scratch layout");
      (void)RebuildScratchBitmapFromTileData();
    }
    ImGui::Separator();
    const auto* active_brush = selection_brush();
    const bool can_capture = (active_brush && active_brush->valid());
    if (ImGui::MenuItem(
            "Capture Selection to Scratch", nullptr, false,
            can_capture && pages.size() < ScratchWorkspace::kMaxPages)) {
      (void)SaveCurrentSelectionToScratch();
    }
    if (ImGui::MenuItem("Copy Layout as Brush", nullptr, false, page.in_use)) {
      (void)LoadScratchToSelection();
    }
    if (ImGui::MenuItem("Refresh Preview")) {
      (void)RebuildScratchBitmapFromTileData();
    }
    ImGui::EndMenu();
  }

  ImGui::Separator();

  if (ImGui::BeginMenu("Entities")) {
    ImGui::MenuItem("Show Entities", shortcut("overworld.toggle_entities"),
                    &show_entities_);
    if (ImGui::MenuItem(tr("Show Fly Locations"), nullptr,
                        fly_locations_visible())) {
      ToggleFlyLocations();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Bird and flute destinations. Read only."));
    }
    ImGui::Separator();
    if (ImGui::MenuItem("All Entities (Select Mode)", "1",
                        entity_edit_mode_ == EntityEditMode::NONE)) {
      SetEntityEditMode(EntityEditMode::NONE);
    }
    if (ImGui::MenuItem("Entrances Mode", "3",
                        entity_edit_mode_ == EntityEditMode::ENTRANCES)) {
      SetEntityEditMode(EntityEditMode::ENTRANCES);
    }
    if (ImGui::MenuItem("Exits Mode", "4",
                        entity_edit_mode_ == EntityEditMode::EXITS)) {
      SetEntityEditMode(EntityEditMode::EXITS);
    }
    if (ImGui::MenuItem("Items Mode", "5",
                        entity_edit_mode_ == EntityEditMode::ITEMS)) {
      SetEntityEditMode(EntityEditMode::ITEMS);
    }
    if (ImGui::MenuItem("Sprites Mode", "6",
                        entity_edit_mode_ == EntityEditMode::SPRITES)) {
      SetEntityEditMode(EntityEditMode::SPRITES);
    }
    ImGui::EndMenu();
  }

  if (ImGui::BeginMenu("Tiles & Graphics")) {
    if (ImGui::MenuItem("Tile16 Editor",
                        shortcut("overworld.toggle_tile16_editor"), false)) {
      ToggleTile16EditorWindow();
    }
    if (ImGui::MenuItem("Shape Presets", nullptr, false)) {
      OpenShapePresetsWindow();
    }
    if (ImGui::MenuItem("Item List", shortcut("overworld.toggle_item_list"),
                        false)) {
      ToggleItemListWindow();
    }
    ImGui::EndMenu();
  }

  if (ImGui::BeginMenu("Tile16", Tile16MenuEnabled())) {
    tile16_editor_.DrawOverworldMenuItems();
    ImGui::EndMenu();
  }

  ImGui::Separator();

  if (ImGui::BeginMenu("Diagnostics")) {
    const bool overlay_on =
        diagnostics_overlay_ && diagnostics_overlay_->visible();
    if (ImGui::MenuItem("Diagnostics Overlay", nullptr, overlay_on)) {
      if (diagnostics_overlay_) {
        diagnostics_overlay_->Toggle();
      }
    }
    if (ImGui::MenuItem("Overworld Diagnostics Inspector", nullptr, false)) {
      if (window_manager) {
        window_manager->OpenWindow(session_id, OverworldPanelIds::kDiagnostics);
        window_manager->MarkWindowRecentlyUsed(OverworldPanelIds::kDiagnostics);
      }
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Usage Statistics", nullptr, false)) {
      if (window_manager) {
        window_manager->OpenWindow(session_id, OverworldPanelIds::kUsageStats);
      }
    }
    if (ImGui::MenuItem("Debug Window", nullptr, false)) {
      if (window_manager) {
        window_manager->OpenWindow(session_id, OverworldPanelIds::kDebugWindow);
      }
    }
    ImGui::EndMenu();
  }
}

void OverworldEditor::DrawFocusedMapCanvas(
    int map_id, const std::function<void()>& open_full_overworld) {
  if (!overworld_.is_loaded()) {
    ImGui::TextDisabled(tr("Overworld is not loaded."));
    return;
  }
  const int count = DisplayedMapCount();
  if (map_id < 0 || map_id >= count) {
    ImGui::TextDisabled(tr("Map 0x%02X is out of range."), map_id);
    return;
  }

  const auto metadata = BuildOverworldMapMetadata(
      overworld_, rom_, dependencies_.project, map_id, game_state_);
  ImGui::AlignTextToFramePadding();
  ImGui::Text(ICON_MD_MAP " [%02X] %s", map_id, metadata.map_title.c_str());
  ImGui::SameLine();
  if (ImGui::SmallButton(focused_map_grid_ ? ICON_MD_GRID_ON " Grid"
                                           : ICON_MD_GRID_OFF " Grid")) {
    focused_map_grid_ = !focused_map_grid_;
  }
  auto& canvas = focused_map_canvases_[map_id];
  if (!canvas) {
    canvas = std::make_unique<gui::Canvas>(
        absl::StrFormat("FocusedOwMap_%d", map_id), ImVec2(512.0f, 512.0f),
        gui::CanvasGridSize::k32x32);
  }
  auto step_map_zoom = [&](int steps) {
    canvas->set_global_scale(NextOverworldZoomStop(
        canvas->global_scale(), steps, 0.25f, kOverworldMaxZoom));
  };
  bool fit_requested = false;
  ImGui::SameLine();
  if (gui::SmallIconButton(ICON_MD_ZOOM_OUT "##FocusedOwZoomOut")) {
    step_map_zoom(-1);
  }
  ImGui::SetItemTooltip("%s", tr("Zoom out (-)"));
  ImGui::SameLine();
  const int zoom_pct =
      static_cast<int>(std::lround(canvas->global_scale() * 100.0f));
  const std::string zoom_label =
      absl::StrFormat("%d%%##FocusedOwZoomReset", zoom_pct);
  if (ImGui::SmallButton(zoom_label.c_str())) {
    canvas->set_global_scale(kOverworldDefaultZoom);
  }
  ImGui::SetItemTooltip("%s", tr("Reset zoom to 100%% (0)"));
  ImGui::SameLine();
  if (gui::SmallIconButton(ICON_MD_ZOOM_IN "##FocusedOwZoomIn")) {
    step_map_zoom(+1);
  }
  ImGui::SetItemTooltip("%s", tr("Zoom in (=)"));
  ImGui::SameLine();
  if (gui::SmallIconButton(ICON_MD_FIT_SCREEN "##FocusedOwZoomFit")) {
    fit_requested = true;
  }
  ImGui::SetItemTooltip("%s", tr("Fit map to view (Shift+0)"));
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW " Full Overworld")) {
    JumpToMap(map_id);
    if (open_full_overworld) {
      open_full_overworld();
    }
  }
  ImGui::Separator();

  const gfx::Bitmap* bmp = AreaScreenBitmap(map_id);
  if (!bmp) {
    RefreshOverworldMapOnDemand(map_id);
    bmp = AreaScreenBitmap(map_id);
  }
  if (!bmp || !bmp->is_active()) {
    ImGui::TextDisabled(tr("Map 0x%02X bitmap unavailable."), map_id);
    return;
  }
  if (ImGui::BeginChild("##FocusedMapCanvas", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_None)) {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    auto apply_fit = [&]() {
      const float side = std::max(1.0f, std::min(avail.x, avail.y));
      canvas->set_global_scale(
          std::clamp(side / static_cast<float>(kOverworldMapSize), 0.25f,
                     kOverworldMaxZoom));
    };
    if (fit_requested) {
      apply_fit();
    }
    auto& io = ImGui::GetIO();
    const bool child_hovered =
        ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    const bool child_focused =
        ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    const bool any_popup =
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    static std::unordered_map<int, float> map_wheel_residual;
    if (child_hovered && (io.KeyCtrl || io.KeySuper) && !io.WantTextInput &&
        !any_popup && std::fabs(io.MouseWheel) > 0.01f) {
      float& res = map_wheel_residual[map_id];
      if ((io.MouseWheel > 0.0f) != (res > 0.0f) && res != 0.0f) {
        res = 0.0f;
      }
      res += io.MouseWheel;
      const int steps =
          static_cast<int>(std::trunc(res / kOverworldWheelZoomUnitsPerStep));
      if (steps != 0) {
        res -= static_cast<float>(steps) * kOverworldWheelZoomUnitsPerStep;
        step_map_zoom(steps);
      }
      io.MouseWheel = 0.0f;
      io.MouseWheelH = 0.0f;
    }
    if (child_focused && !io.WantTextInput && !any_popup && !io.KeyAlt &&
        !io.KeyCtrl && !io.KeySuper) {
      if (ImGui::IsKeyPressed(ImGuiKey_Equal, false) ||
          ImGui::IsKeyPressed(ImGuiKey_KeypadAdd, false)) {
        step_map_zoom(+1);
      } else if (ImGui::IsKeyPressed(ImGuiKey_Minus, false) ||
                 ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract, false)) {
        step_map_zoom(-1);
      } else if (ImGui::IsKeyPressed(ImGuiKey_0, false) ||
                 ImGui::IsKeyPressed(ImGuiKey_Keypad0, false)) {
        if (io.KeyShift) {
          apply_fit();
        } else {
          canvas->set_global_scale(kOverworldDefaultZoom);
        }
      }
    }
    canvas->SetGridEnabled(focused_map_grid_);
    canvas->Begin(avail);
    canvas->DrawBitmap(*const_cast<gfx::Bitmap*>(bmp), 0, 0,
                       canvas->global_scale());
    canvas->End();
  }
  ImGui::EndChild();
}

void OverworldEditor::DrawEditMenuItems() {
  ImGui::Separator();
  gui::DisabledScope disabled(!Tile16MenuEnabled());
  tile16_editor_.DrawEditMenuItems();
}

// Tile16 menu actions act on the Tile16 editor's current tile, so offer them
// only while that window is open and its blockset is loaded.
bool OverworldEditor::Tile16MenuEnabled() const {
  auto* window_manager = dependencies_.window_manager;
  return window_manager && tile16_editor_.blockset_loaded() &&
         window_manager->IsWindowOpen(window_manager->GetActiveSessionId(),
                                      OverworldPanelIds::kTile16Editor);
}

void OverworldEditor::ContributeStatus(StatusBar* status_bar) {
  if (!status_bar)
    return;
  if (MinishActive()) {
    status_bar->SetCustomSegment(
        "Map", absl::StrFormat("Minish $%02X", minish_->map_id()));
    status_bar->SetCustomSegment("Tile16",
                                 absl::StrFormat("0x%03X", current_tile16_));
    status_bar->SetEditorMode("Minish terrain");
    StatusBarSegmentOptions options;
    options.on_click = [this] {
      minish_canvas_.SetGlobalScale(1.f);
    };
    status_bar->SetZoom(minish_canvas_.global_scale(), std::move(options));
    return;
  }
  const auto& active_canvas = HoverOrActiveCanvas();
  int status_map = current_map_;
  int status_hover = hovered_map_;
  if (IsSplitView()) {
    OverworldSplitPane pane = split_view_.active_pane();
    if (split_left_canvas_.IsMouseHovering()) {
      pane = OverworldSplitPane::kLeft;
    } else if (split_right_canvas_.IsMouseHovering()) {
      pane = OverworldSplitPane::kRight;
    }
    status_map = split_view_.PaneMap(pane);
    status_hover = split_pane_hovered_map(pane);
  }
  status_bar->SetCustomSegment(
      "Map",
      FormatOverworldMapStatusSegment(
          status_map, EffectiveOverworldHoverMap(
                          status_hover, active_canvas.IsMouseHovering())));
  status_bar->SetCustomSegment("Tile16",
                               absl::StrFormat("0x%03X", current_tile16_));
  StatusBarSegmentOptions zoom_options;
  zoom_options.tooltip =
      "Canvas zoom (100% = 1:1 true size). Click or press 0 / Cmd+0 to reset.";
  zoom_options.on_click = [this]() {
    SetZoomScale(kOverworldDefaultZoom);
  };
  status_bar->SetZoom(active_canvas.global_scale(), std::move(zoom_options));
  (void)ContributeHoverPosToStatusBar(status_bar);

  const char* mode_label;
  switch (entity_edit_mode_) {
    case EntityEditMode::ENTRANCES:
      mode_label = "Entrances";
      break;
    case EntityEditMode::EXITS:
      mode_label = "Exits";
      break;
    case EntityEditMode::ITEMS:
      mode_label = "Items";
      break;
    case EntityEditMode::SPRITES:
      mode_label = "Sprites";
      break;
    case EntityEditMode::TRANSPORTS:
      mode_label = "Transports";
      break;
    case EntityEditMode::MUSIC:
      mode_label = "Music";
      break;
    case EntityEditMode::NONE:
      switch (current_mode) {
        case EditingMode::MOUSE:
          mode_label = "Mouse";
          break;
        case EditingMode::DRAW_TILE:
          mode_label = "Draw";
          break;
        case EditingMode::FILL_TILE:
          mode_label = "Fill";
          break;
        default:
          mode_label = "Draw";
          break;
      }
      break;
    default:
      mode_label = "Draw";
      break;
  }
  status_bar->SetEditorMode(mode_label);
}

EditorContextSnapshot OverworldEditor::BuildContextSnapshot() const {
  EditorContextSnapshot snapshot;
  snapshot.category = "Overworld";
  snapshot.semantic_owner = absl::StrFormat("overworld.map.%03X", current_map_);

  if (!overworld_.is_loaded() || current_map_ < 0) {
    snapshot.title = "Overworld";
    snapshot.subtitle = "Load a ROM to inspect map context";
    return snapshot;
  }

  const OverworldMapMetadata map = BuildOverworldMapMetadata(
      overworld_, rom_, dependencies_.project, current_map_, game_state_);
  snapshot.title = map.map_title;
  snapshot.subtitle =
      absl::StrFormat("%s · %s", map.world_label, map.area_size_label);
  snapshot.metadata = {
      {.id = "map", .label = "Map", .value = map.map_id_label},
      {.id = "parent", .label = "Parent", .value = map.parent_label},
      {.id = "tile16",
       .label = "Tile16",
       .value = absl::StrFormat("0x%03X", current_tile16_)},
      {.id = "graphics", .label = "Graphics", .value = map.area_gfx_label},
      {.id = "palette", .label = "Palette", .value = map.area_palette_label},
  };

  const int owner_map = current_parent_;
  const auto belongs_to_area = [owner_map](const auto& entity) {
    return static_cast<int>(entity.map_id_) == owner_map;
  };
  const auto sprites = overworld_.sprites(game_state_);
  const auto& items = overworld_.all_items();
  const auto* exits = overworld_.exits();
  snapshot.counts = {
      {.id = "sprites",
       .label = "Sprites",
       .value = std::to_string(std::count_if(
           sprites.begin(), sprites.end(),
           [owner_map](const zelda3::Sprite& sprite) {
             return static_cast<int>(sprite.map_id()) == owner_map;
           }))},
      {.id = "items",
       .label = "Items",
       .value = std::to_string(
           std::count_if(items.begin(), items.end(), belongs_to_area))},
      {.id = "entrances",
       .label = "Entrances",
       .value = std::to_string(std::count_if(overworld_.entrances().begin(),
                                             overworld_.entrances().end(),
                                             belongs_to_area))},
      {.id = "exits",
       .label = "Exits",
       .value = exits ? std::to_string(std::count_if(
                            exits->begin(), exits->end(), belongs_to_area))
                      : "0"},
  };

  snapshot.has_pending_changes = rom_ != nullptr && rom_->dirty();
  snapshot.pending_label =
      snapshot.has_pending_changes ? "ROM buffer has pending changes" : "";
  if (current_map_lock_) {
    snapshot.diagnostics.push_back({
        .id = "map_pinned",
        .severity = EditorContextDiagnosticSeverity::kInfo,
        .message = "Map context is pinned. World changes and other automatic "
                   "switches stay on this map.",
    });
  }
  if (!selected_tile16_ids_.empty()) {
    snapshot.diagnostics.push_back({
        .id = "tile_selection",
        .severity = EditorContextDiagnosticSeverity::kInfo,
        .message = absl::StrFormat("%zu Tile16 cells selected",
                                   selected_tile16_ids_.size()),
    });
  }

  snapshot.capabilities = {
      "overworld.properties",
      "overworld.entities",
      "overworld.tile16",
  };
  snapshot.actions = {
      {.id = "open_properties",
       .label = "Map Properties",
       .target = "overworld.properties"},
      {.id = "open_entities",
       .label = "Entity Workbench",
       .target = "overworld.entity_workbench"},
      {.id = "open_tile16",
       .label = "Tile16",
       .target = "overworld.tile16_selector"},
  };
  if (const auto* map = overworld_.overworld_map(current_map_)) {
    zelda3::GraphicsContextIdentity identity;
    if (dependencies_.project != nullptr) {
      identity.project_name = dependencies_.project->name;
    }
    AppendResolvedGraphicsContext(
        snapshot, zelda3::DescribeOverworldGraphicsContext(*map, identity));
  }
  return snapshot;
}

void OverworldEditor::SetSelectionBrush(TileBrush brush) {
  active_shape_preset_.reset();
  if (tile_painting_) {
    tile_painting_->SetSelectionBrush(brush);
  }
  if (dependencies_.shared_clipboard) {
    dependencies_.shared_clipboard->overworld_tile16_ids = brush.tile_ids;
    dependencies_.shared_clipboard->overworld_width = brush.width;
    dependencies_.shared_clipboard->overworld_height = brush.height;
    dependencies_.shared_clipboard->has_overworld_tile16 = brush.valid();
  }
}

bool OverworldEditor::SetVerifiedFormationBrush(const TileBrush& brush,
                                                int source_screen,
                                                int dest_screen,
                                                std::string* error) {
  const auto fail = [&](const char* why) {
    if (error)
      *error = why;
    return false;
  };
  if (!tile_painting_)
    return fail("Tile painting is unavailable.");
  if (!brush.valid())
    return fail("Formation has no opaque Tile16 cells.");
  if (source_screen < 0 || dest_screen < 0) {
    return fail("Bind a donor screen and a destination screen first.");
  }
  auto cache = std::make_shared<formation::ConfigCache>();
  auto evaluator = [this, source_screen, dest_screen, cache](
                       int world, TilePaintingManager::TilePosition anchor,
                       const TileBrush& b, int width, int height,
                       bool fresh) -> TilePaintingManager::VerifiedVerdict {
    formation::PlacementRequest req;
    req.overworld = &overworld_;
    req.graphics_source = graphics_source_.get();
    req.preview_config_path = graphics_preview_config_path_;
    req.source_screen = source_screen;
    req.dest_screen = dest_screen;
    req.brush = &b;
    req.anchor_x = anchor.x;
    req.anchor_y = anchor.y;
    req.width = width;
    req.height = height;
    req.graphics_dirty = graphics_source_ && graphics_source_->any_dirty();
    req.config_cache = cache.get();
    req.fresh = fresh;
    req.screen_of = [this, world](int gx, int gy) {
      return tile_painting_->MapIdAtGrid(world, gx, gy);
    };
    req.tile_at = [this, world](int gx, int gy) {
      return tile_painting_->TileAtGrid(world, gx, gy);
    };
    const auto pv = formation::EvaluatePlacement(req);
    TilePaintingManager::VerifiedVerdict out;
    out.allowed = pv.allowed;
    out.headline = pv.headline;
    out.first_failure = pv.first_failure;
    out.first_dx = pv.first_dx;
    out.first_dy = pv.first_dy;
    out.has_first = pv.has_first;
    out.fingerprint = pv.fingerprint;
    for (const auto& c : pv.cells) {
      out.cells.push_back(
          {c.dx, c.dy,
           static_cast<TilePaintingManager::VerifiedCellState>(c.state)});
    }
    return out;
  };
  active_shape_preset_.reset();
  tile_painting_->SetVerifiedBrush(brush, std::move(evaluator));
  if (!tile_painting_->verified_brush_active()) {
    return fail("Could not arm the verified brush.");
  }
  if (current_mode == EditingMode::MOUSE) {
    current_mode = EditingMode::DRAW_TILE;
    ow_map_canvas_.SetUsageMode(gui::CanvasUsage::kTilePainting);
  }
  return true;
}

bool OverworldEditor::verified_formation_active() const {
  return tile_painting_ && tile_painting_->verified_brush_active();
}

std::string OverworldEditor::verified_formation_status() const {
  if (!tile_painting_ || !tile_painting_->verified_brush_active())
    return {};
  if (!tile_painting_->verified_last_denial().empty()) {
    return "Last paste refused: " + tile_painting_->verified_last_denial();
  }
  return tile_painting_->verified_last_headline();
}

void OverworldEditor::ClearSelectionBrush() {
  active_shape_preset_.reset();
  if (tile_painting_) {
    tile_painting_->ClearSelectionBrush();
  }
}

const TileBrush* OverworldEditor::selection_brush() const {
  return tile_painting_ ? tile_painting_->selection_brush() : nullptr;
}

int OverworldEditor::GetTile16UsageCount(int tile_id) const {
  return canvas_renderer_ ? canvas_renderer_->tile16_usage_count(tile_id) : 0;
}

std::string OverworldEditor::GetTile16ScopeLabel() const {
  return canvas_renderer_ ? canvas_renderer_->Tile16ScopeLabel()
                          : std::string();
}

void OverworldEditor::MarkTile16UsageDirty() {
  tile16_usage_maps_dirty_ = true;
  tile16_usage_scope_dirty_ = true;
  tile16_usage_duplicates_dirty_ = true;
  // The selector draw may rebuild the snapshot before it checks the
  // generation, so the grid order has to be marked dirty here.
  if (canvas_renderer_) {
    canvas_renderer_->MarkTile16SelectorOrderDirty();
  }
  InvalidateDiagnosticsCache(-1);
}

const Tile16UsageSnapshot& OverworldEditor::tile16_usage_snapshot() {
  if (tile16_usage_snapshot_.current_map_id != current_map_ ||
      tile16_usage_snapshot_.current_parent_id != current_parent_ ||
      tile16_usage_snapshot_.current_world != current_world_) {
    tile16_usage_scope_dirty_ = true;
  }
  const auto* active_map =
      overworld_.is_loaded() ? overworld_.overworld_map(current_map_) : nullptr;
  const bool dup_ready = active_map != nullptr &&
                         !active_map->current_graphics().empty() &&
                         !active_map->current_palette().empty();
  const uint64_t gfx_rev = Tile16GraphicsRevision();
  if (dup_ready != last_dup_ready_ ||
      (dup_ready &&
       (current_map_ != last_dup_map_ || gfx_rev != last_dup_gfx_revision_))) {
    tile16_usage_duplicates_dirty_ = true;
  }
  if ((tile16_usage_maps_dirty_ || tile16_usage_asm_dirty_ ||
       tile16_usage_scope_dirty_ || tile16_usage_duplicates_dirty_) &&
      (!tile16_usage_snapshot_.ready() || !ImGui::IsAnyMouseDown())) {
    RebuildTile16UsageSnapshot();
  }
  return tile16_usage_snapshot_;
}

void OverworldEditor::SetTile16UsageFilter(Tile16UsageFilter filter) {
  const bool changed = (tile16_usage_filter_ != filter);
  tile16_usage_filter_ = filter;
  if (canvas_renderer_) {
    // Choosing any top-level usage filter (including re-selecting All) clears
    // View popup unused-visibility overrides so the dropdown is authoritative.
    canvas_renderer_->ClearTile16UnusedVisibilityFilter();
    if (changed) {
      canvas_renderer_->MarkTile16SelectorOrderDirty();
    }
  }
}

void OverworldEditor::PrepareTile16UsageForSelector() {
  const uint64_t before = tile16_usage_snapshot_.generation;
  (void)tile16_usage_snapshot();
  if (tile16_usage_snapshot_.generation != before && canvas_renderer_) {
    canvas_renderer_->MarkTile16SelectorOrderDirty();
  }
}

void OverworldEditor::ApplyTile16UsageFilter() {
  if (blockset_selector_ == nullptr) {
    return;
  }
  const std::vector<int> preferred = blockset_selector_->has_display_order()
                                         ? blockset_selector_->display_order()
                                         : std::vector<int>{};
  auto filtered = FilterTile16DisplayOrder(tile16_usage_snapshot_,
                                           tile16_usage_filter_, preferred);
  if (filtered.replace_order) {
    blockset_selector_->SetDisplayOrder(std::move(filtered.order));
  }
}

namespace {
// Allocation must see both sides of an unsaved edit. Never reload a library
// into the editor just to inspect a newer version on disk.
struct FormationReferences {
  std::unordered_set<int> ids;

  absl::Status ReadConfiguredBooks(const project::YazeProject& project) {
    const auto bad = absl::FailedPreconditionError(
        "Cannot verify the project's Tile16 reference books");
    auto book = [&](const std::string& path) -> absl::Status {
      if (path.empty() || path.find_first_of("\r\n") != std::string::npos ||
          path.find('\0') != std::string::npos)
        return bad;
      return ReadScratch(project.GetAbsolutePath(path), true);
    };
    auto list = [&](const std::string& value) -> absl::Status {
      if (value.empty())
        return bad;
      for (auto part : absl::StrSplit(value, ',')) {
        RETURN_IF_ERROR(book(std::string(absl::StripAsciiWhitespace(part))));
      }
      return absl::OkStatus();
    };
    // Read both the active descriptor (including unsaved passthrough keys)
    // and the current file. A newer disk edit must not unprotect old IDs.
    for (const auto& section : project.file_passthrough.sections) {
      if (section.name != "files")
        continue;
      for (const auto& line : section.lines) {
        if (line.key != "overworld_reference_books")
          continue;
        const auto eq = line.text.find('=');
        if (eq == std::string::npos)
          return bad;
        RETURN_IF_ERROR(list(line.text.substr(eq + 1)));
      }
    }
    std::filesystem::path path(project.filepath);
    if (path.extension() == ".yazeproj")
      path /= "project.yaze";
    std::error_code ec;
    if (std::filesystem::symlink_status(path, ec).type() !=
            std::filesystem::file_type::regular ||
        ec || std::filesystem::file_size(path, ec) > 16 * 1024 * 1024 || ec)
      return bad;
    std::ifstream input(path, std::ios::binary);
    if (!input)
      return bad;
    input >> std::ws;
    if (input.peek() == '{') {
      const auto j = nlohmann::json::parse(input, nullptr, false);
      if (!j.is_object() || !j.contains("yaze_project") ||
          !j.at("yaze_project").is_object())
        return bad;
      const auto& p = j.at("yaze_project");
      if (p.contains("overworld_reference_books")) {
        const auto& books = p.at("overworld_reference_books");
        if (!books.is_array())
          return bad;
        for (const auto& entry : books) {
          if (!entry.is_string())
            return bad;
          RETURN_IF_ERROR(book(entry.get<std::string>()));
        }
      }
    } else {
      std::string line;
      bool files = false;
      bool found = false;
      while (std::getline(input, line)) {
        const auto s = absl::StripAsciiWhitespace(line);
        if (s.empty() || s.front() == '#')
          continue;
        if (s.front() == '[') {
          files = s == "[files]";
          found |= files;
        } else if (files) {
          const auto eq = s.find('=');
          if (absl::StripAsciiWhitespace(s.substr(0, eq)) ==
              "overworld_reference_books") {
            if (eq == absl::string_view::npos)
              return bad;
            RETURN_IF_ERROR(list(std::string(s.substr(eq + 1))));
          }
        }
      }
      if (!found)
        return bad;
    }
    if (input.bad())
      return bad;
    return absl::OkStatus();
  }

  void Add(const std::vector<int>& cells) {
    for (int id : cells) {
      if (id >= 0)
        ids.insert(id);
    }
  }

  void Add(const ScratchWorkspace& book) {
    for (const auto& page : book.state().pages) {
      for (const auto& column : page.tile_data)
        for (int id : column)
          if (id >= 0)
            ids.insert(id);
    }
    for (const auto& [id, label] : book.state().tile_labels)
      ids.insert(id);
  }

  void Add(const ShapePresetLibrary& library) {
    for (auto scope : {ShapePresetScope::kProject, ShapePresetScope::kGlobal}) {
      for (const auto& preset : library.presets(scope))
        Add(preset.tiles);
    }
  }

  absl::Status ReadPresets(const std::filesystem::path& path, bool required) {
    std::error_code ec;
    const auto kind = std::filesystem::symlink_status(path, ec).type();
    if (!required && kind == std::filesystem::file_type::not_found)
      return absl::OkStatus();
    if (kind != std::filesystem::file_type::regular || ec) {
      return absl::FailedPreconditionError(
          absl::StrCat("Cannot verify presets at ", path.string()));
    }
    std::ifstream input(path, std::ios::binary);
    if (!input || std::filesystem::file_size(path, ec) > 1024 * 1024 || ec)
      return absl::DataLossError("Cannot read Tile16 preset library");
    const std::string bytes((std::istreambuf_iterator<char>(input)), {});
    if (input.bad())
      return absl::DataLossError("Incomplete preset library");
    const auto parsed = ShapePresetLibrary::ParseList(bytes);
    if (!parsed.ok())
      return parsed.status();
    for (const auto& preset : *parsed)
      Add(preset.tiles);
    return absl::OkStatus();
  }

  absl::Status ReadScratch(const std::filesystem::path& path,
                           bool required = false) {
    std::error_code ec;
    const auto kind = std::filesystem::symlink_status(path, ec).type();
    if (!required && kind == std::filesystem::file_type::not_found)
      return absl::OkStatus();
    if (kind != std::filesystem::file_type::regular || ec)
      return absl::FailedPreconditionError(
          absl::StrCat("Cannot verify scratch book at ", path.string()));
    auto refs = zelda3::ReadAllocationPatternBookReferences(path);
    if (!refs.ok())
      return refs.status();
    Add(*refs);
    return absl::OkStatus();
  }
};

using Tile16Words = std::array<uint32_t, 4>;
uint32_t PackTileInfo(const gfx::TileInfo& info) {
  return static_cast<uint32_t>(info.id_) |
         (static_cast<uint32_t>(info.palette_) << 16) |
         (static_cast<uint32_t>(info.vertical_mirror_) << 24) |
         (static_cast<uint32_t>(info.horizontal_mirror_) << 25) |
         (static_cast<uint32_t>(info.over_) << 26);
}

// The four quadrants as the native serializers write them (tile0_..tile3_).
Tile16Words Tile16WordsOf(const gfx::Tile16& tile) {
  return {PackTileInfo(tile.tile0_), PackTileInfo(tile.tile1_),
          PackTileInfo(tile.tile2_), PackTileInfo(tile.tile3_)};
}

// The editor mutates `tiles_info`, the serializer writes `tile0_..tile3_`; a
// definition where they differ is mid-edit and never a clean inherited copy.
bool Tile16QuadrantsAgree(const gfx::Tile16& tile) {
  const Tile16Words words = Tile16WordsOf(tile);
  for (int i = 0; i < 4; ++i) {
    if (PackTileInfo(tile.tiles_info[i]) != words[i]) {
      return false;
    }
  }
  return true;
}
}  // namespace

void OverworldEditor::LoadTile16Protection() {
  protected_tile16_.clear();
  tile16_protection_status_ = absl::OkStatus();
  tile16_usage_snapshot_ = {};
  tile16_editor_.SetWriteGuard([this](int id) {
    if (!tile16_protection_status_.ok()) {
      return tile16_protection_status_;
    }
    const auto it = protected_tile16_.find(id);
    if (it != protected_tile16_.end()) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Tile16 $%03X is protected (%s)", id, it->second));
    }
    return absl::OkStatus();
  });

  const auto* owner = TerrainProject();
  if (!owner) {
    owner = dependencies_.project;
  }
  if (!owner) {
    return;
  }
  const auto pins = cli::overworld::LoadProjectTile16Protection(*owner, *rom_);
  if (!pins.ok()) {
    tile16_protection_status_ = absl::FailedPreconditionError(absl::StrFormat(
        "Tile16 edits are locked: %s", pins.status().message()));
    LOG_WARN("OverworldEditor", "%s",
             tile16_protection_status_.ToString().c_str());
    return;
  }
  for (const auto& [id, users] : *pins) {
    protected_tile16_.emplace(id, absl::StrJoin(users, ", "));
  }
}

void OverworldEditor::RebuildTile16UsageSnapshot() {
  const int tile_count = std::max(1, EditableTile16Count());
  auto& snapshot = tile16_usage_snapshot_;
  if (snapshot.tile_count != tile_count) {
    snapshot = {};
    snapshot.tile_count = tile_count;
    for (const auto& entry : protected_tile16_) {
      if (entry.first < tile_count) {
        snapshot.protected_ids.insert(entry.first);
      }
    }
    snapshot.map_counts.assign(tile_count, 0);
    snapshot.asm_hit.assign(tile_count, 0);
    snapshot.current_map_counts.assign(tile_count, 0);
    snapshot.current_area_counts.assign(tile_count, 0);
    snapshot.current_world_counts.assign(tile_count, 0);
    snapshot.duplicate_hit.assign(tile_count, 0);
    snapshot.duplicate_group_sizes.assign(tile_count, 0);
    tile16_usage_maps_dirty_ = true;
    tile16_usage_asm_dirty_ = true;
    tile16_usage_scope_dirty_ = true;
    tile16_usage_duplicates_dirty_ = true;
  }
  bool changed = false;
  bool counts_changed = false;
  if (tile16_usage_maps_dirty_ || tile16_usage_scope_dirty_ ||
      snapshot.current_world != current_world_) {
    std::vector<int> counts(tile_count, 0);
    std::vector<int> map_counts(tile_count, 0);
    std::vector<int> area_counts(tile_count, 0);
    std::vector<int> world_counts(tile_count, 0);
    if (overworld_.is_loaded()) {
      const int active_bank = overworld_.HasDedicatedWorldTile16(current_world_)
                                  ? current_world_
                                  : 0;
      const int rom_map_count = overworld_.materialized_map_count();
      const int total_maps =
          (lyra_canvas_.loaded() && lyra_canvas_.document() != nullptr)
              ? std::max(rom_map_count,
                         core::LyraTerrainDocument::kFirstMap +
                             core::LyraTerrainDocument::kMapCount)
              : rom_map_count;
      for (int map_id = 0; map_id < total_maps; ++map_id) {
        const auto* map_obj =
            map_id < rom_map_count ? overworld_.overworld_map(map_id) : nullptr;
        const int map_parent = map_obj != nullptr ? map_obj->parent() : map_id;
        const int map_world = zelda3::WorldForOverworldMap(map_id);
        const int map_bank =
            overworld_.HasDedicatedWorldTile16(map_world) ? map_world : 0;
        if (map_bank != active_bank) {
          continue;
        }
        const bool in_map = (map_id == current_map_);
        const bool in_area =
            (current_parent_ >= 0 && map_parent == current_parent_);
        const bool in_world = (map_world == current_world_);

        if (IsProjectTerrainMap(map_id) && lyra_canvas_.document() != nullptr) {
          const int index = map_id - core::LyraTerrainDocument::kFirstMap;
          if (index >= 0 && index < core::LyraTerrainDocument::kMapCount) {
            for (uint16_t tile : lyra_canvas_.document()->maps()[index]) {
              if (tile < counts.size()) {
                ++counts[tile];
                if (in_map)
                  ++map_counts[tile];
                if (in_area)
                  ++area_counts[tile];
                if (in_world)
                  ++world_counts[tile];
              }
            }
          }
          continue;
        }
        if (map_id < rom_map_count) {
          const auto& world_tiles = overworld_.GetMapTiles(map_world);
          const int local_map = map_id % 0x40;
          zelda3::AccumulateTile16MapUsage(world_tiles, local_map, &counts);
          if (in_map) {
            zelda3::AccumulateTile16MapUsage(world_tiles, local_map,
                                             &map_counts);
          }
          if (in_area) {
            zelda3::AccumulateTile16MapUsage(world_tiles, local_map,
                                             &area_counts);
          }
          if (in_world) {
            zelda3::AccumulateTile16MapUsage(world_tiles, local_map,
                                             &world_counts);
          }
        }
      }
    }
    if (counts != snapshot.map_counts) {
      snapshot.map_counts = std::move(counts);
      changed = true;
      counts_changed = true;
      tile16_usage_duplicates_dirty_ = true;
    }
    if (map_counts != snapshot.current_map_counts) {
      snapshot.current_map_counts = std::move(map_counts);
      changed = true;
    }
    if (area_counts != snapshot.current_area_counts) {
      snapshot.current_area_counts = std::move(area_counts);
      changed = true;
    }
    if (world_counts != snapshot.current_world_counts) {
      snapshot.current_world_counts = std::move(world_counts);
      changed = true;
    }
    if (snapshot.current_map_id != current_map_ ||
        snapshot.current_parent_id != current_parent_ ||
        snapshot.current_world != current_world_) {
      snapshot.current_map_id = current_map_;
      snapshot.current_parent_id = current_parent_;
      snapshot.current_world = current_world_;
      changed = true;
    }
    tile16_usage_maps_dirty_ = false;
    tile16_usage_scope_dirty_ = false;
    tile16_listed_id_ = -1;
  }
  if (tile16_usage_asm_dirty_) {
    std::vector<uint8_t> hits(tile_count, 0);
    std::unordered_map<int, std::string> users;
    bool available = false;
    std::string note;
    if (rom_ == nullptr || !rom_->is_loaded()) {
      note = "ROM is not loaded";
    } else {
      auto refs = cli::overworld::CollectOverlayStreamTile16Refs(*rom_);
      if (!refs.ok()) {
        note = std::string(refs.status().message());
      } else {
        available = true;
        note = "overlay streams";
        const auto* project = TerrainProject();
        if (!project)
          project = dependencies_.project;
        if (project && !project->code_folder.empty()) {
          const auto root = std::filesystem::path(
              project->GetAbsolutePath(project->code_folder));
          int scanned = 0;
          auto allocation =
              cli::overworld::LoadTile16AllocationRefs(root, &scanned);
          std::error_code ec;
          available = allocation.ok() &&
                      (!project->IsOracleCompatible() ||
                       (scanned > 0 &&
                        std::filesystem::is_regular_file(
                            root / "Data" / "tile16_pins.json", ec) &&
                        !ec));
          if (available) {
            note = "project ASM, pin ledgers and overlay streams";
            for (const auto& [id, reasons] : *allocation) {
              (*refs)[id].insert(reasons.begin(), reasons.end());
            }
          } else {
            note = allocation.ok() ? "Missing ASM sources or Tile16 pin ledger"
                                   : std::string(allocation.status().message());
          }
        }
        for (const auto& [id, names] : *refs) {
          if (id >= tile_count) {
            continue;
          }
          hits[id] = 1;
          std::string joined;
          for (const auto& name : names) {
            if (!joined.empty()) {
              joined += ", ";
            }
            joined += name;
          }
          users.emplace(id, std::move(joined));
        }
      }
    }
    if (available != snapshot.asm_data_available || hits != snapshot.asm_hit ||
        note != snapshot.asm_note) {
      changed = true;
    }
    snapshot.asm_data_available = available;
    snapshot.asm_hit = std::move(hits);
    snapshot.asm_users = std::move(users);
    snapshot.asm_note = std::move(note);
    tile16_usage_asm_dirty_ = false;
  }
  if (tile16_usage_duplicates_dirty_ || counts_changed) {
    const auto* active_map = overworld_.is_loaded()
                                 ? overworld_.overworld_map(current_map_)
                                 : nullptr;
    const bool dup_ready = active_map != nullptr &&
                           !active_map->current_graphics().empty() &&
                           !active_map->current_palette().empty();
    const auto definitions = dup_ready ? overworld_.Tiles16ForMap(current_map_)
                                       : std::vector<gfx::Tile16>{};
    uint64_t tiles16_fp = 0;
    if (dup_ready) {
      uint64_t h = 1469598103934665603ULL;
      constexpr uint64_t kPrime = 1099511628211ULL;
      h ^= static_cast<uint64_t>(definitions.size());
      h *= kPrime;
      for (const auto& tile : definitions) {
        for (const auto& info : tile.tiles_info) {
          h ^= static_cast<uint64_t>(info.id_) |
               (uint64_t{info.palette_} << 16) |
               (uint64_t{info.vertical_mirror_} << 24) |
               (uint64_t{info.horizontal_mirror_} << 25) |
               (uint64_t{info.over_} << 26);
          h *= kPrime;
        }
      }
      tiles16_fp = h;
    }
    const uint64_t gfx_rev = Tile16GraphicsRevision();
    uint64_t pal_hash = 0;
    if (dup_ready) {
      uint64_t h = 1469598103934665603ULL;
      constexpr uint64_t kPrime = 1099511628211ULL;
      const auto& pal = active_map->current_palette();
      h ^= static_cast<uint64_t>(pal.size());
      h *= kPrime;
      for (size_t i = 0; i < pal.size(); ++i) {
        h ^= static_cast<uint64_t>(pal[i].snes());
        h *= kPrime;
      }
      pal_hash = h;
    }
    const bool key_changed =
        tile16_usage_duplicates_dirty_ || counts_changed ||
        dup_ready != last_dup_ready_ ||
        (dup_ready && (current_map_ != last_dup_map_ ||
                       tiles16_fp != last_dup_tiles16_revision_ ||
                       gfx_rev != last_dup_gfx_revision_ ||
                       pal_hash != last_dup_palette_hash_));
    if (key_changed) {
      std::vector<uint8_t> dup_hit(tile_count, 0);
      std::vector<int> dup_sizes(tile_count, 0);
      if (dup_ready) {
        const int limit =
            std::min(tile_count, static_cast<int>(definitions.size()));
        std::unordered_map<uint64_t, std::vector<int>> groups;
        groups.reserve(limit);
        for (int id = 0; id < limit; ++id) {
          const gfx::Tile16& tile = definitions[id];
          const bool unplaced =
              snapshot.map_counts[id] == 0 &&
              (!snapshot.asm_data_available || snapshot.asm_hit[id] == 0);
          bool all_zero_def = true;
          for (const auto& info : tile.tiles_info) {
            if (info.id_ != 0 || info.palette_ != 0 ||
                info.horizontal_mirror_ || info.vertical_mirror_ ||
                info.over_) {
              all_zero_def = false;
              break;
            }
          }
          if (unplaced && all_zero_def) {
            continue;
          }
          const auto pixels =
              zelda3::RenderTile16Bgr555(tile, active_map->current_graphics(),
                                         active_map->current_palette());
          if (unplaced && std::all_of(pixels.begin(), pixels.end(),
                                      [](uint16_t px) { return px == 0; })) {
            continue;
          }
          groups[zelda3::HashBgr555Tile(pixels)].push_back(id);
        }
        for (const auto& [hash, ids] : groups) {
          (void)hash;
          if (ids.size() < 2) {
            continue;
          }
          const int group_size = static_cast<int>(ids.size());
          for (int id : ids) {
            dup_hit[id] = 1;
            dup_sizes[id] = group_size;
          }
        }
      }
      if (dup_hit != snapshot.duplicate_hit ||
          dup_sizes != snapshot.duplicate_group_sizes) {
        snapshot.duplicate_hit = std::move(dup_hit);
        snapshot.duplicate_group_sizes = std::move(dup_sizes);
        changed = true;
      }
      last_dup_ready_ = dup_ready;
      last_dup_map_ = current_map_;
      last_dup_tiles16_revision_ = tiles16_fp;
      last_dup_gfx_revision_ = gfx_rev;
      last_dup_palette_hash_ = pal_hash;
    }
    tile16_usage_duplicates_dirty_ = false;
  }
  const int previous_unused = snapshot.unused_count;
  const int previous_single = snapshot.single_use_count;
  const int previous_dup = snapshot.duplicate_count;
  FinalizeTile16UsageSnapshot(&snapshot);
  if (changed || snapshot.unused_count != previous_unused ||
      snapshot.single_use_count != previous_single ||
      snapshot.duplicate_count != previous_dup) {
    ++snapshot.generation;
  }
}

std::vector<std::pair<int, int>> OverworldEditor::Tile16MapsUsing(int tile_id) {
  const auto& snapshot = tile16_usage_snapshot();
  if (tile16_listed_id_ == tile_id &&
      tile16_listed_generation_ == snapshot.generation) {
    return tile16_listed_maps_;
  }
  tile16_listed_maps_.clear();
  tile16_listed_id_ = tile_id;
  tile16_listed_generation_ = snapshot.generation;
  if (!overworld_.is_loaded() || tile_id < 0) {
    return tile16_listed_maps_;
  }
  const auto add_runs = [this](int map_id, const auto& runs) {
    int placements = 0;
    for (const auto& run : runs) {
      placements += run.length;
    }
    if (placements > 0) {
      tile16_listed_maps_.emplace_back(map_id, placements);
    }
  };
  const int rom_map_count = overworld_.materialized_map_count();
  const int total_maps =
      (lyra_canvas_.loaded() && lyra_canvas_.document() != nullptr)
          ? std::max(rom_map_count, core::LyraTerrainDocument::kFirstMap +
                                        core::LyraTerrainDocument::kMapCount)
          : rom_map_count;
  const int active_bank =
      overworld_.HasDedicatedWorldTile16(current_world_) ? current_world_ : 0;
  for (int map_id = 0; map_id < total_maps; ++map_id) {
    const int map_world = zelda3::WorldForOverworldMap(map_id);
    const int map_bank =
        overworld_.HasDedicatedWorldTile16(map_world) ? map_world : 0;
    if (map_bank != active_bank) {
      continue;
    }
    if (IsProjectTerrainMap(map_id) && lyra_canvas_.document() != nullptr) {
      const int index = map_id - core::LyraTerrainDocument::kFirstMap;
      if (index >= 0 && index < core::LyraTerrainDocument::kMapCount) {
        add_runs(map_id, zelda3::FindTile16MapPlacements(
                             lyra_canvas_.document()->maps()[index], tile_id));
      }
      continue;
    }
    if (map_id < rom_map_count) {
      add_runs(map_id,
               zelda3::FindTile16MapPlacements(
                   overworld_.GetMapTiles(map_world), map_id % 0x40, tile_id));
    }
  }
  return tile16_listed_maps_;
}

absl::Status OverworldEditor::SelectNextUnusedTile16() {
  const auto next =
      FindNextUnusedTile16(tile16_usage_snapshot(), current_tile16_);
  if (!next.has_value()) {
    const auto status = absl::NotFoundError("No unused Tile16 slot available");
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(std::string(status.message()),
                                        ToastType::kInfo);
    }
    return status;
  }
  RequestTile16Selection(*next);
  return absl::OkStatus();
}

absl::Status OverworldEditor::CloneTile16ToSlot(int dest_id) {
  const int source = current_tile16_;
  const absl::Status status = tile16_editor_.CloneTile16To(source, dest_id);
  if (!status.ok()) {
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(std::string(status.message()),
                                        ToastType::kError);
    }
    return status;
  }
  RequestTile16Selection(tile16_editor_.current_tile16());
  if (dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(
        absl::StrFormat("Cloned Tile16 0x%03X to 0x%03X", source, dest_id),
        ToastType::kSuccess);
  }
  return absl::OkStatus();
}

absl::Status OverworldEditor::CloneTile16ToFirstUnused() {
  const int world = current_world_id();
  const bool shared_special =
      world == 2 && !overworld_.HasDedicatedWorldTile16(2);
  const auto& usage = tile16_usage_snapshot();
  int unused_unpinned = 0;
  for (int id = 0; id < static_cast<int>(usage.map_counts.size()); ++id) {
    if (usage.map_counts[id] == 0 &&
        protected_tile16_.find(id) == protected_tile16_.end()) {
      ++unused_unpinned;
    }
  }
  if (shared_special && unused_unpinned <= 8 && dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(
        absl::StrFormat(
            "Special World shares LW Tile16 bank — only %d free IDs left. "
            "Prefer reuse/remap before cloning.",
            unused_unpinned),
        ToastType::kWarning);
  }

  // Surface sheet-compatible reuse candidates before allocating a new ID.
  zelda3::Tile16ReuseAuditOptions reuse_opts;
  reuse_opts.map_id = current_map_;
  reuse_opts.find_for_map = true;
  reuse_opts.role = zelda3::Tile16Role::kCliff;
  reuse_opts.max_candidates = 6;
  for (const auto& [id, reason] : protected_tile16_) {
    (void)reason;
    if (id >= 0 && id < zelda3::kNumTile16Individual) {
      reuse_opts.protected_ids.insert(static_cast<uint16_t>(id));
    }
  }
  if (auto reuse =
          zelda3::AnalyzeOverworldMapTile16Reuse(overworld_, reuse_opts);
      reuse.ok() && !reuse->role_candidates.empty() &&
      dependencies_.toast_manager) {
    std::vector<std::string> ids;
    for (size_t i = 0; i < std::min<size_t>(3, reuse->role_candidates.size());
         ++i) {
      ids.push_back(
          absl::StrFormat("0x%03X", reuse->role_candidates[i].tile_id));
    }
    dependencies_.toast_manager->Show(
        absl::StrFormat("Reuse candidates before clone: %s",
                        absl::StrJoin(ids, ", ")),
        ToastType::kInfo);
  }

  const auto* project = TerrainProject();
  if (!project)
    project = dependencies_.project;
  const bool oracle = project && project->IsOracleCompatible();
  const int bank = overworld_.HasDedicatedWorldTile16(world) ? world : 0;
  if (oracle && bank == 1)
    return absl::FailedPreconditionError(
        "Automatic W1 allocation needs verified Abyss reservations.");
  tile16_usage_maps_dirty_ = true;
  tile16_usage_asm_dirty_ = true;
  tile16_usage_scope_dirty_ = true;
  RebuildTile16UsageSnapshot();
  const auto& fresh_usage = tile16_usage_snapshot_;
  std::optional<int> dest;
  {
    if (!rom_ || !rom_->is_loaded() || !fresh_usage.ready() ||
        !fresh_usage.asm_data_available || bank != tile16_bound_world_bank_ ||
        fresh_usage.current_world != world ||
        current_tile16_ != tile16_editor_.current_tile16())
      return absl::FailedPreconditionError(
          "Select the source again after Tile16 references finish loading.");
    RETURN_IF_ERROR(tile16_protection_status_);
    FormationReferences keep;
    if (oracle) {
      if (project->code_folder.empty())
        return absl::FailedPreconditionError("Missing project code folder");
      RETURN_IF_ERROR(scratch_load_status_);
      const auto root = std::filesystem::path(
                            project->GetAbsolutePath(project->code_folder)) /
                        "Overworld";
      RETURN_IF_ERROR(keep.ReadPresets(root / "shape_presets.json", true));
      RETURN_IF_ERROR(
          keep.ReadPresets(project->OverworldShapePresetsPath(), false));
      RETURN_IF_ERROR(keep.ReadScratch(project->OverworldScratchPath()));
      RETURN_IF_ERROR(keep.ReadScratch(root / "scratch_sets.json"));
      RETURN_IF_ERROR(keep.ReadConfiguredBooks(*project));
      ASSIGN_OR_RETURN(auto config, util::PlatformPaths::GetConfigDirectory());
      RETURN_IF_ERROR(
          keep.ReadPresets(config / "overworld_shape_presets.json", false));
    }
    keep.Add(shape_presets_);
    keep.Add(scratch_workspace_);
    if (shape_preset_draft_.open || shape_preset_draft_.open_requested) {
      keep.Add(shape_preset_draft_.tiles);
      keep.Add(shape_preset_draft_.original_tiles);
    }
    if (const auto* brush = selection_brush())
      keep.Add(brush->tile_ids);
    for (const auto& row : overworld_.page_tile16())
      keep.ids.insert(row.tile_id);
    if (tile16_catalog_)
      for (const auto& entry : tile16_catalog_->tiles)
        keep.ids.insert(entry.first);
    if (terrain_catalog_)
      for (const auto& entry : terrain_catalog_->IndexByTileId())
        keep.ids.insert(entry.first);
    const auto read_bank =
        [&](int index) -> absl::StatusOr<std::vector<gfx::Tile16>> {
      if (index == 0) {
        bool expanded = false;
        return zelda3::ReadMap16Tiles(
            *rom_, overworld_.layout_inspect_options(), &expanded);
      }
      const auto& header = overworld_.oost_header();
      if (!header)
        return absl::FailedPreconditionError("Missing Tile16 bank");
      return index == 1 ? zelda3::ReadOostWorld1Table(*rom_, *header)
                        : zelda3::ReadOostWorld2Table(*rom_, *header);
    };
    const auto original = read_bank(bank);
    if (!original.ok())
      return original.status();
    const auto& live = overworld_.tiles16_for_world(world);
    // On reopening, saved but unplaced artwork matches its own ROM bytes.
    // Preserve divergent definitions in either independent Oracle bank.
    // Never use a shared W0 alias as the second copy.
    const bool compare_banks = project && project->IsOracleCompatible() &&
                               (bank == 0 || bank == 2) &&
                               overworld_.HasDedicatedWorldTile16(2);
    const int other_bank = bank == 0 ? 2 : 0;
    std::vector<gfx::Tile16> saved_other;
    if (compare_banks) {
      ASSIGN_OR_RETURN(saved_other, read_bank(other_bank));
    }
    // An identical import has no Undo action or saved allocation marker.
    const auto source_words =
        Tile16WordsOf(tile16_editor_.current_tile16_data());
    const int limit = std::min(
        {fresh_usage.tile_count, tile16_editor_.editable_tile16_count(),
         static_cast<int>(original->size()), static_cast<int>(live.size())});
    for (int id = 0; id < limit; ++id) {
      if (id == current_tile16_ || fresh_usage.protected_ids.contains(id) ||
          fresh_usage.map_counts[id] || fresh_usage.asm_hit[id] ||
          keep.ids.contains(id) || tile16_editor_.is_tile_modified(id) ||
          !Tile16QuadrantsAgree(live[id]) ||
          Tile16WordsOf(live[id]) == source_words ||
          Tile16WordsOf(live[id]) != Tile16WordsOf((*original)[id]) ||
          !tile16_editor_.CheckWritable(id).ok())
        continue;
      if (compare_banks) {
        const auto& other = overworld_.tiles16_for_world(other_bank);
        const auto slot = static_cast<size_t>(id);
        if (slot >= other.size() || slot >= saved_other.size() ||
            !Tile16QuadrantsAgree(other[id]) ||
            Tile16WordsOf(live[id]) == Tile16Words{} ||
            Tile16WordsOf(live[id]) != Tile16WordsOf(other[id]) ||
            Tile16WordsOf(other[id]) != Tile16WordsOf(saved_other[id]))
          continue;
      }
      dest = id;
      break;
    }
  }
  if (!dest.has_value()) {
    const auto status = absl::FailedPreconditionError("No unused Tile16 slot");
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(std::string(status.message()),
                                        ToastType::kError);
    }
    return status;
  }
  return CloneTile16ToSlot(*dest);
}

Tile8SheetSource OverworldEditor::DescribeTile8Source(int tile8_id) const {
  Tile8SheetSource source;
  if (tile8_id < 0) {
    return source;
  }
  source.slot = tile8_id / 64;
  source.index_in_sheet = tile8_id % 64;
  const auto* map =
      overworld_.is_loaded() ? overworld_.overworld_map(current_map_) : nullptr;
  const auto accept = [&source](int sheet, bool animated) {
    source.sheet_id = sheet;
    source.animated_sheet = animated;
    source.available =
        sheet >= 0 && sheet < static_cast<int>(zelda3::kNumGfxSheets);
  };
  if (map == nullptr) {
    if (source.slot >= 0 && source.slot < 8) {
      accept(tile16_editor_.GetSlotSheetId(source.slot), false);
    }
    return source;
  }
  if (tile8_id >= 0 &&
      map->graphics_preview().contains(static_cast<uint16_t>(tile8_id))) {
    source.is_4bpp_preview = true;
    if (source.slot >= 0 && source.slot < 8 &&
        map->GraphicsSlotHasSource(source.slot)) {
      source.sheet_id = map->static_graphics(source.slot);
    }
    source.available = true;
    return source;
  }
  if (source.slot == 7 && source.index_in_sheet < 32 &&
      map->animated_sheet() != 0) {
    accept(map->animated_sheet(), true);
    return source;
  }
  if (source.slot >= 0 && source.slot < 16) {
    accept(map->static_graphics(source.slot), false);
  }
  return source;
}

absl::Status OverworldEditor::OpenTile8InGraphicsEditor(
    int tile8_id, bool stay_in_overworld) {
  const Tile8SheetSource source = DescribeTile8Source(tile8_id);
  if (!source.available) {
    return absl::FailedPreconditionError(
        "This Tile8 has no graphics sheet on the current map");
  }
  auto* manager = static_cast<EditorManager*>(dependencies_.custom_data);
  auto* editor_set =
      manager != nullptr ? manager->GetCurrentEditorSet() : nullptr;
  auto* graphics =
      editor_set != nullptr ? editor_set->GetGraphicsEditor() : nullptr;

  // Prefer live source-context editing (map palette + live Overworld preview +
  // Return to source) whenever this Tile8 resolves to an editable 3bpp sheet
  // or a 4bpp project preview override.
  if (rom_ != nullptr && rom_->is_loaded() && game_data_ != nullptr &&
      overworld_.is_loaded() && manager != nullptr && graphics != nullptr) {
    FinalizePaintOperation();
    const int source_map_id = current_map_;
    const int palette_row = std::clamp(tile16_editor_.current_palette(), 0, 7);
    RefreshMapsForSheetEdits();
    if (overworld_.EnsureMapBuilt(source_map_id).ok()) {
      const auto* map = overworld_.overworld_map(source_map_id);
      if (map != nullptr && map->is_built()) {
        auto context = MakeOverworldTile8GraphicsEditContext(
            *map, tile8_id, palette_row, game_data_);
        if (context.ok()) {
          auto preview_map = std::make_shared<zelda3::OverworldMap>(*map);
          const auto* owner = game_data_;
          const auto attach_preview_commits =
              [this, owner](GraphicsEditContext& ctx, int parent_map_id) {
                for (auto& target : ctx.targets) {
                  if (!target.is_4bpp_preview) {
                    continue;
                  }
                  const uint16_t char_id = target.preview_character_id;
                  target.commit_preview_pixels =
                      [this, owner, parent_map_id,
                       char_id](const std::array<uint8_t, 64>& pixels) {
                        if (game_data_ != owner || !overworld_.is_loaded()) {
                          return absl::FailedPreconditionError(
                              "Overworld source session changed");
                        }
                        return CommitGraphicsPreviewTile(parent_map_id, char_id,
                                                         pixels);
                      };
                }
              };
          attach_preview_commits(*context, map->parent());
          context->resolve_live_source =
              [this, owner, source_map_id, tile8_id, palette_row,
               attach_preview_commits](GraphicsEditContext& fresh) {
                if (game_data_ != owner || !overworld_.is_loaded()) {
                  return absl::FailedPreconditionError(
                      "Overworld source session changed");
                }
                RETURN_IF_ERROR(SyncProjectGraphicsPreview());
                overworld_.SyncAreaProperties(source_map_id);
                auto* live = overworld_.mutable_overworld_map(source_map_id);
                if (!live) {
                  return absl::FailedPreconditionError(
                      "Overworld map is not loaded");
                }
                live->LoadAreaGraphics();
                RETURN_IF_ERROR(live->LoadPalette());
                auto resolved = MakeOverworldTile8GraphicsEditContext(
                    *live, tile8_id, palette_row, owner);
                if (!resolved.ok()) {
                  return resolved.status();
                }
                attach_preview_commits(*resolved, live->parent());
                fresh = std::move(*resolved);
                return absl::OkStatus();
              };
          context->limitation += " Palette colors follow live edits.";
          context->refresh_palettes =
              [this, preview_map, owner, source_map_id, tile8_id,
               palette_row](GraphicsEditContext& src) -> absl::Status {
            if (game_data_ != owner || !overworld_.is_loaded()) {
              return absl::FailedPreconditionError(
                  "Overworld source session changed");
            }
            RETURN_IF_ERROR(preview_map->LoadPalette());
            auto refreshed = MakeOverworldTile8GraphicsEditContext(
                *preview_map, tile8_id, palette_row, owner);
            if (!refreshed.ok()) {
              return refreshed.status();
            }
            return UpdateGraphicsContextPalettes(src, std::move(*refreshed));
          };
          context->preview_revision =
              [this, owner, source_map_id]() -> absl::StatusOr<uint64_t> {
            if (game_data_ != owner || !overworld_.is_loaded()) {
              return absl::FailedPreconditionError(
                  "Overworld source session changed");
            }
            constexpr uint64_t kPrime = 1099511628211ULL;
            uint64_t hash = 1469598103934665603ULL;
            auto add = [&](uint64_t value) {
              hash = (hash ^ value) * kPrime;
            };
            for (const auto& tile : overworld_.Tiles16ForMap(source_map_id)) {
              for (const auto& quad : tile.tiles_info) {
                add(gfx::TileInfoToWord(quad));
              }
            }
            const auto& placements = overworld_.GetMapTiles(
                zelda3::WorldForOverworldMap(source_map_id));
            const int local =
                source_map_id -
                zelda3::WorldForOverworldMap(source_map_id) * 0x40;
            const int x0 = (local % 8) * 32;
            const int y0 = (local / 8) * 32;
            for (int x = x0; x < x0 + 32; ++x) {
              if (x >= static_cast<int>(placements.size()) ||
                  y0 + 32 > static_cast<int>(placements[x].size())) {
                return absl::FailedPreconditionError(
                    "Overworld source grid changed");
              }
              for (int y = y0; y < y0 + 32; ++y) {
                add(placements[x][y]);
              }
            }
            return hash;
          };
          context->render_preview =
              [this, preview_map, owner,
               source_map_id]() -> absl::StatusOr<usage_preview::PreviewImage> {
            if (game_data_ != owner || !overworld_.is_loaded()) {
              return absl::FailedPreconditionError(
                  "Overworld graphics source session has changed");
            }
            std::set<uint16_t> ids;
            for (int slot = 0; slot < 8; ++slot) {
              ids.insert(preview_map->static_graphics(slot));
            }
            ids.insert(preview_map->animated_sheet());
            preview_map->SetGraphicsSheetOverrides(
                usage_preview::SnapshotSessionSheets(ids, owner));
            if (const auto* live_map =
                    overworld_.overworld_map(source_map_id)) {
              preview_map->SetGraphicsPreview(live_map->graphics_preview());
              preview_map->SetGraphicsDisplayOverride(
                  live_map->graphics_display_override());
            }
            RETURN_IF_ERROR(preview_map->BuildTileset());
            auto definitions = overworld_.Tiles16ForMap(source_map_id);
            RETURN_IF_ERROR(preview_map->BuildTiles16Gfx(
                definitions, static_cast<int>(definitions.size())));
            const int world = zelda3::WorldForOverworldMap(source_map_id);
            RETURN_IF_ERROR(
                preview_map->BuildBitmap(overworld_.GetMapTiles(world)));
            usage_preview::PreviewImage image;
            image.width = 512;
            image.height = 512;
            image.pixels = preview_map->bitmap_data();
            image.index0_transparent = false;
            const auto& palette = preview_map->current_palette();
            for (size_t i = 0; i < palette.size() && i < image.colors.size();
                 ++i) {
              const auto rgb = palette[i].rgb();
              image.colors[i] = SDL_Color{static_cast<uint8_t>(rgb.x),
                                          static_cast<uint8_t>(rgb.y),
                                          static_cast<uint8_t>(rgb.z), 255};
            }
            return image;
          };
          context->return_to_source = [this, manager, source_map_id,
                                       tile8_id]() {
            manager->SwitchToEditor(EditorType::kOverworld, true);
            SelectMapForEditing(source_map_id, false);
            (void)tile16_editor_.SelectTile8(tile8_id);
            if (dependencies_.window_manager) {
              dependencies_.window_manager->OpenWindow(
                  OverworldPanelIds::kTile16Editor);
            }
          };
          const bool was_open =
              dependencies_.window_manager != nullptr &&
              dependencies_.window_manager->IsWindowOpen(
                  dependencies_.session_id, "graphics.pixel_editor");
          RETURN_IF_ERROR(
              manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
          if (const auto world =
                  zelda3::WindowWorldForOverworldMap(source_map_id);
              world.has_value()) {
            graphics->SetOosgEditWorld(*world);
          }
          RETURN_IF_ERROR(graphics->OpenInContext(std::move(*context)));
          PresentOverworldGraphicsTarget(dependencies_.window_manager, manager,
                                         dependencies_.session_id, was_open,
                                         stay_in_overworld);
          return absl::OkStatus();
        }
      }
    }
  }

  if (source.is_4bpp_preview) {
    return absl::FailedPreconditionError(
        "4bpp project preview Tile8 requires Graphics Editor context");
  }
  RETURN_IF_ERROR(
      OpenSheetInGraphicsEditor(source.sheet_id, stay_in_overworld));
  if (graphics != nullptr) {
    graphics->HighlightTile(static_cast<uint16_t>(source.sheet_id),
                            static_cast<uint16_t>(source.index_in_sheet),
                            absl::StrFormat("Tile8 0x%03X", tile8_id));
  }
  return absl::OkStatus();
}

uint64_t OverworldEditor::Tile16GraphicsRevision() const {
  if (game_data_ == nullptr) {
    return 0;
  }
  const auto window_world = zelda3::WindowWorldForOverworldMap(current_map_);
  uint64_t hash = 1469598103934665603ULL;
  constexpr uint64_t kPrime = 1099511628211ULL;
  const auto add = [&](unsigned sheet) {
    hash ^= static_cast<uint64_t>(sheet) + 0x9e3779b97f4a7c15ULL;
    hash *= kPrime;
    if (sheet < zelda3::kNumGfxSheets) {
      const auto sid = static_cast<uint16_t>(sheet);
      hash ^= game_data_->sheet_store.Revision(sid);
      hash *= kPrime;
      hash ^= game_data_->GraphicsSheetRevision(sid, window_world);
      hash *= kPrime;
    }
  };
  for (int slot = 0; slot < 8; ++slot) {
    add(tile16_editor_.GetSlotSheetId(slot));
  }
  if (const auto* map = overworld_.overworld_map(current_map_)) {
    add(map->animated_sheet());
  }
  return hash;
}

void OverworldEditor::NoteTile16GraphicsBaseline() {
  tile16_gfx_baseline_ = Tile16GraphicsRevision();
  tile16_gfx_baseline_set_ = true;
}

absl::Status OverworldEditor::SyncTile16PreviewWithGraphics() {
  const uint64_t revision = Tile16GraphicsRevision();
  if (!tile16_gfx_baseline_set_) {
    tile16_gfx_baseline_ = revision;
    tile16_gfx_baseline_set_ = true;
    return absl::OkStatus();
  }
  if (revision == tile16_gfx_baseline_) {
    return absl::OkStatus();
  }
  const absl::Status status = RefreshTile16PreviewAfterGraphicsEdit();
  tile16_gfx_baseline_ = Tile16GraphicsRevision();
  tile16_gfx_baseline_set_ = true;
  return status;
}

absl::Status OverworldEditor::RefreshTile16PreviewAfterGraphicsEdit() {
  if (!overworld_.is_loaded()) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }
  auto* map = overworld_.mutable_overworld_map(current_map_);
  if (map == nullptr) {
    return absl::FailedPreconditionError("Current overworld map is not loaded");
  }
  RETURN_IF_ERROR(map->BuildTileset());
  auto definitions = overworld_.Tiles16ForMap(current_map_);
  const int count = std::min(static_cast<int>(definitions.size()),
                             tile16_editor_.editable_tile16_count());
  RETURN_IF_ERROR(map->BuildTiles16Gfx(definitions, count));
  RETURN_IF_ERROR(RefreshTile16Blockset());
  return tile16_editor_.RebuildPreviewFromCurrentGraphics();
}

void OverworldEditor::SyncTile16EditorWorldBinding() {
  if (!overworld_.is_loaded() || overworld_.is_lyra_preview()) {
    return;
  }
  const int target_bank =
      overworld_.HasDedicatedWorldTile16(current_world_) ? current_world_ : 0;
  if (target_bank == tile16_bound_world_bank_) {
    return;
  }
  tile16_editor_.BindDocument(
      overworld_.mutable_tiles16_for_world(current_world_), &undo_manager_,
      [this]() {
        FinishScratchEdit("Edit scratch layout");
        lyra_canvas_.FinishStroke(undo_manager_);
        FinalizePaintOperation();
      });
  tile16_bound_world_bank_ = target_bank;
  tile16_usage_duplicates_dirty_ = true;
}

void OverworldEditor::LoadDefaultTile16Catalog() {
  tile16_catalog_.reset();
  if (!dependencies_.project || dependencies_.project->code_folder.empty()) {
    return;
  }
  const auto path =
      std::filesystem::path(dependencies_.project->GetAbsolutePath(
          dependencies_.project->code_folder)) /
      "Data" / "overworld" / "abyss_tile16_catalog.json";
  std::error_code ec;
  if (!std::filesystem::exists(path, ec) || ec) {
    return;
  }
  auto loaded = zelda3::LoadTile16CatalogFromFile(path.string());
  if (loaded.ok()) {
    tile16_catalog_ = std::move(*loaded);
  }
}

absl::Status OverworldEditor::LoadTile16Catalog(const std::string& path) {
  ASSIGN_OR_RETURN(auto loaded, zelda3::LoadTile16CatalogFromFile(path));
  tile16_catalog_ = std::move(loaded);
  return absl::OkStatus();
}

void OverworldEditor::LoadDefaultTerrainCatalog() {
  terrain_catalog_.reset();
  terrain_catalog_path_.clear();
  auto* project = TerrainProject();
  if (project == nullptr || project->terrain_catalog_file.empty()) {
    return;
  }
  const std::string path =
      project->GetAbsolutePath(project->terrain_catalog_file);
  std::error_code ec;
  if (!std::filesystem::exists(path, ec) || ec) {
    terrain_catalog_path_ = path;
    return;
  }
  auto loaded = core::TerrainCatalog::LoadFromFile(path);
  if (loaded.ok()) {
    terrain_catalog_ = std::move(*loaded);
    terrain_catalog_path_ = path;
  }
}

absl::Status OverworldEditor::LoadTerrainCatalog(const std::string& path) {
  ASSIGN_OR_RETURN(auto loaded, core::TerrainCatalog::LoadFromFile(path));
  terrain_catalog_ = std::move(loaded);
  terrain_catalog_path_ = path;
  return absl::OkStatus();
}

absl::Status OverworldEditor::EnsureTerrainCatalogForEdit() {
  if (terrain_catalog_.has_value()) {
    if (terrain_catalog_path_.empty()) {
      auto* project = TerrainProject();
      if (project != nullptr && !project->terrain_catalog_file.empty()) {
        terrain_catalog_path_ =
            project->GetAbsolutePath(project->terrain_catalog_file);
      }
    }
    if (terrain_catalog_path_.empty()) {
      return absl::FailedPreconditionError(
          "Terrain catalog has no save path; set terrain_catalog_file in the "
          "project");
    }
    return absl::OkStatus();
  }
  auto* project = TerrainProject();
  if (project == nullptr || project->terrain_catalog_file.empty()) {
    return absl::FailedPreconditionError(
        "Set [files] terrain_catalog_file in the project to author material "
        "tags");
  }
  terrain_catalog_path_ =
      project->GetAbsolutePath(project->terrain_catalog_file);
  std::error_code ec;
  if (std::filesystem::exists(terrain_catalog_path_, ec) && !ec) {
    return LoadTerrainCatalog(terrain_catalog_path_);
  }
  const std::string game_id = project->name.empty() ? "project" : project->name;
  terrain_catalog_ = core::TerrainCatalog();
  terrain_catalog_->mutable_document() = {{"schema_version", 1},
                                          {"game_id", game_id},
                                          {"entries", nlohmann::json::array()}};
  return absl::OkStatus();
}

absl::Status OverworldEditor::SaveTerrainCatalog() {
  RETURN_IF_ERROR(EnsureTerrainCatalogForEdit());
  if (!terrain_catalog_.has_value()) {
    return absl::FailedPreconditionError("No terrain catalog loaded");
  }
  return terrain_catalog_->SaveToFile(terrain_catalog_path_);
}

std::map<uint16_t, std::set<std::string>>
OverworldEditor::CollectTile16PinSources() const {
  std::map<uint16_t, std::set<std::string>> pins;
  for (const auto& [id, reason] : protected_tile16_) {
    if (id >= 0 && id < zelda3::kNumTile16Individual) {
      pins[static_cast<uint16_t>(id)].insert(reason.empty() ? "pinned"
                                                            : reason);
    }
  }
  for (const auto& [id, users] : tile16_usage_snapshot_.asm_users) {
    if (id >= 0 && id < zelda3::kNumTile16Individual) {
      pins[static_cast<uint16_t>(id)].insert(users.empty() ? "overlay" : users);
    }
  }
  return pins;
}

void OverworldEditor::OpenTile16InventoryManager(
    std::optional<int> prefill_tile_a) {
  if (prefill_tile_a.has_value()) {
    tile16_inventory_prefill_a_ = *prefill_tile_a;
  }
  if (dependencies_.window_manager) {
    const size_t session_id =
        dependencies_.window_manager->GetActiveSessionId();
    dependencies_.window_manager->OpenWindow(
        session_id, OverworldPanelIds::kTile16Inventory);
    dependencies_.window_manager->MarkWindowRecentlyUsed(
        OverworldPanelIds::kTile16Inventory);
  }
}

std::optional<int> OverworldEditor::ConsumeTile16InventoryPrefillA() {
  auto value = tile16_inventory_prefill_a_;
  tile16_inventory_prefill_a_.reset();
  return value;
}

bool OverworldEditor::ConsumeTile16InventorySearchFocus() {
  const bool value = tile16_inventory_focus_search_;
  tile16_inventory_focus_search_ = false;
  return value;
}

absl::Status OverworldEditor::Find() {
  tile16_inventory_focus_search_ = true;
  OpenTile16InventoryManager();
  if (dependencies_.window_manager && ImGui::GetCurrentContext() != nullptr) {
    const size_t session_id =
        dependencies_.window_manager->GetActiveSessionId();
    const std::string window_name =
        dependencies_.window_manager->GetWorkspaceWindowName(
            session_id, OverworldPanelIds::kTile16Inventory);
    if (!window_name.empty()) {
      ImGui::SetWindowFocus(window_name.c_str());
    }
  }
  return absl::OkStatus();
}

absl::Status OverworldEditor::ApplyUndoableTile16Swap(
    const zelda3::Tile16SwapRequest& request) {
  if (!overworld_.is_loaded() || is_lyra_preview()) {
    return absl::FailedPreconditionError(
        "Tile16 swap requires a loaded editable overworld");
  }
  FinalizePaintOperation();
  lyra_canvas_.FinishStroke(undo_manager_);

  ASSIGN_OR_RETURN(auto undo_record,
                   zelda3::ApplyTile16Swap(&overworld_, request));

  auto refresh = [this](const std::vector<int>& affected_maps,
                        bool defs_changed) {
    if (defs_changed) {
      overworld_.ClearGraphicsConfigCache();
      ForceRefreshGraphics(-1);
      if (all_gfx_loaded_) {
        (void)RefreshTile16Blockset();
        RefreshOverworldMap();
        if (tile16_editor_.blockset_loaded()) {
          tile16_editor_.set_tile8_usage_cache_dirty(true);
          (void)tile16_editor_.SetCurrentTile(tile16_editor_.current_tile16());
        }
      }
    } else {
      for (int map_id : affected_maps) {
        RefreshOverworldMapOnDemand(map_id);
      }
    }
    MarkTile16UsageDirty();
    if (rom_ != nullptr) {
      rom_->set_dirty(true);
    }
  };

  refresh(undo_record.affected_map_ids, undo_record.definitions_changed);
  const std::string desc = undo_record.description;
  undo_manager_.Push(std::make_unique<OverworldTile16SwapAction>(
      &overworld_, std::move(undo_record), std::move(refresh)));
  if (dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(desc + " (Cmd/Ctrl+Z to undo)",
                                      ToastType::kSuccess);
  }
  return absl::OkStatus();
}

void OverworldEditor::SetEventOverlayEditMode(bool enabled) {
  if (event_overlay_edit_mode_ == enabled) {
    return;
  }
  FinalizePaintOperation();
  FinalizeEventOverlayEdit();
  event_overlay_edit_mode_ = enabled;
  event_overlay_erase_tool_ = false;
  if (enabled) {
    show_event_overlay_preview_ = true;
    if (current_mode == EditingMode::MOUSE) {
      SetEditingMode(EditingMode::DRAW_TILE);
    }
  }
}

int OverworldEditor::ResolveEventOverlayOwnerMap(int map_id) const {
  if (map_id < 0 || map_id >= zelda3::kNumOverworldMaps) {
    return map_id;
  }
  const auto* map = overworld_.overworld_map(map_id);
  if (!map) {
    return map_id;
  }
  const uint8_t parent = map->parent();
  if (parent == 0xFF || parent >= zelda3::kNumOverworldMaps ||
      parent == map_id) {
    return map_id;
  }
  if (map->area_size() == zelda3::AreaSizeEnum::SmallArea) {
    return map_id;
  }
  const int dx = OverworldCanvasLayout::GridX(map_id) -
                 OverworldCanvasLayout::GridX(parent);
  const int dy = OverworldCanvasLayout::GridY(map_id) -
                 OverworldCanvasLayout::GridY(parent);
  if (dx >= 0 && dx <= 1 && dy >= 0 && dy <= 1) {
    return parent;
  }
  return map_id;
}

absl::Status OverworldEditor::PaintEventOverlayTileAtWorld(int world,
                                                           int world_x,
                                                           int world_y,
                                                           uint16_t tile_id) {
  if (!overworld_.is_loaded() || is_lyra_preview()) {
    return absl::FailedPreconditionError(
        "Event overlay editing requires a loaded editable overworld");
  }
  if (world < 0 || world >= kOverworldWorldCount || world_x < 0 ||
      world_y < 0 || world_x >= 256 || world_y >= 256) {
    return absl::OutOfRangeError("Event overlay coordinate out of bounds");
  }
  const int clicked_map =
      OverworldCanvasLayout::MapIdFromLocal(world, world_x / 32, world_y / 32);
  if (clicked_map < 0 || clicked_map >= zelda3::kNumOverworldMaps ||
      IsProjectTerrainMap(clicked_map)) {
    return absl::FailedPreconditionError(
        "Event overlays are supported on maps $00-$9F");
  }
  const int owner_id = ResolveEventOverlayOwnerMap(clicked_map);
  auto* owner = overworld_.mutable_overworld_map(owner_id);
  if (!owner) {
    return absl::NotFoundError("Event overlay owner map not found");
  }
  const int ox = world_x - OverworldCanvasLayout::GridX(owner_id) * 32;
  const int oy = world_y - OverworldCanvasLayout::GridY(owner_id) * 32;
  if (ox < 0 || ox >= zelda3::kEventOverlayGridSize || oy < 0 ||
      oy >= zelda3::kEventOverlayGridSize) {
    return absl::OutOfRangeError(
        "Event overlay local coordinate out of bounds");
  }
  if (pending_event_overlay_map_id_.has_value() &&
      *pending_event_overlay_map_id_ != owner_id) {
    FinalizeEventOverlayEdit();
  }
  if (!pending_event_overlay_map_id_.has_value()) {
    pending_event_overlay_map_id_ = owner_id;
    pending_event_overlay_before_ = owner->event_overlay();
  }
  if (owner->mutable_event_overlay()->SetTile(ox, oy, tile_id, true)) {
    owner->SyncEventOverlayCompat();
    if (rom_) {
      rom_->set_dirty(true);
    }
  }
  return absl::OkStatus();
}

absl::Status OverworldEditor::EraseEventOverlayTileAtWorld(int world,
                                                           int world_x,
                                                           int world_y) {
  if (!overworld_.is_loaded() || is_lyra_preview()) {
    return absl::FailedPreconditionError(
        "Event overlay editing requires a loaded editable overworld");
  }
  if (world < 0 || world >= kOverworldWorldCount || world_x < 0 ||
      world_y < 0 || world_x >= 256 || world_y >= 256) {
    return absl::OutOfRangeError("Event overlay coordinate out of bounds");
  }
  const int clicked_map =
      OverworldCanvasLayout::MapIdFromLocal(world, world_x / 32, world_y / 32);
  if (clicked_map < 0 || clicked_map >= zelda3::kNumOverworldMaps ||
      IsProjectTerrainMap(clicked_map)) {
    return absl::FailedPreconditionError(
        "Event overlays are supported on maps $00-$9F");
  }
  const int owner_id = ResolveEventOverlayOwnerMap(clicked_map);
  auto* owner = overworld_.mutable_overworld_map(owner_id);
  if (!owner) {
    return absl::NotFoundError("Event overlay owner map not found");
  }
  const int ox = world_x - OverworldCanvasLayout::GridX(owner_id) * 32;
  const int oy = world_y - OverworldCanvasLayout::GridY(owner_id) * 32;
  if (ox < 0 || ox >= zelda3::kEventOverlayGridSize || oy < 0 ||
      oy >= zelda3::kEventOverlayGridSize) {
    return absl::OutOfRangeError(
        "Event overlay local coordinate out of bounds");
  }
  if (pending_event_overlay_map_id_.has_value() &&
      *pending_event_overlay_map_id_ != owner_id) {
    FinalizeEventOverlayEdit();
  }
  if (!pending_event_overlay_map_id_.has_value()) {
    pending_event_overlay_map_id_ = owner_id;
    pending_event_overlay_before_ = owner->event_overlay();
  }
  if (owner->mutable_event_overlay()->EraseTile(ox, oy, true)) {
    owner->SyncEventOverlayCompat();
    if (rom_) {
      rom_->set_dirty(true);
    }
  }
  return absl::OkStatus();
}

void OverworldEditor::FinalizeEventOverlayEdit() {
  if (!pending_event_overlay_map_id_.has_value()) {
    return;
  }
  const int map_id = *pending_event_overlay_map_id_;
  pending_event_overlay_map_id_.reset();
  const auto* owner = overworld_.overworld_map(map_id);
  if (!owner || owner->event_overlay() == pending_event_overlay_before_) {
    return;
  }
  auto before = std::move(pending_event_overlay_before_);
  auto after = owner->event_overlay();
  auto apply_fn = [this](int id, const zelda3::MapEventOverlay& state) {
    if (auto* map = overworld_.mutable_overworld_map(id)) {
      map->set_event_overlay(state);
    }
    if (canvas_renderer_) {
      canvas_renderer_->InvalidateEventOverlayLayers();
    }
    if (rom_ && state.dirty) {
      rom_->set_dirty(true);
    }
  };
  undo_manager_.Push(std::make_unique<OverworldEventOverlayAction>(
      map_id, std::move(before), std::move(after), std::move(apply_fn)));
}

void OverworldEditor::ClearEventOverlayForMap(int map_id) {
  if (!overworld_.is_loaded() || is_lyra_preview()) {
    return;
  }
  FinalizeEventOverlayEdit();
  const int owner_id = ResolveEventOverlayOwnerMap(map_id);
  if (owner_id < 0 || owner_id >= zelda3::kNumOverworldMaps) {
    return;
  }
  auto* owner = overworld_.mutable_overworld_map(owner_id);
  if (!owner || owner->event_overlay().empty()) {
    return;
  }
  auto before = owner->event_overlay();
  owner->mutable_event_overlay()->Clear(true);
  owner->SyncEventOverlayCompat();
  if (rom_) {
    rom_->set_dirty(true);
  }
  auto after = owner->event_overlay();
  auto apply_fn = [this](int id, const zelda3::MapEventOverlay& state) {
    if (auto* map = overworld_.mutable_overworld_map(id)) {
      map->set_event_overlay(state);
    }
    if (canvas_renderer_) {
      canvas_renderer_->InvalidateEventOverlayLayers();
    }
    if (rom_ && state.dirty) {
      rom_->set_dirty(true);
    }
  };
  undo_manager_.Push(std::make_unique<OverworldEventOverlayAction>(
      owner_id, std::move(before), std::move(after), std::move(apply_fn),
      absl::StrFormat("Clear event overlay on map $%02X", owner_id)));
}

std::optional<uint16_t> OverworldEditor::LookupEventOverlayTileAtWorld(
    int world, int world_x, int world_y) const {
  if (!overworld_.is_loaded() || world < 0 || world >= kOverworldWorldCount ||
      world_x < 0 || world_y < 0 || world_x >= 256 || world_y >= 256) {
    return std::nullopt;
  }
  const int clicked_map =
      OverworldCanvasLayout::MapIdFromLocal(world, world_x / 32, world_y / 32);
  if (clicked_map < 0 || clicked_map >= zelda3::kNumOverworldMaps) {
    return std::nullopt;
  }
  const int owner_id = ResolveEventOverlayOwnerMap(clicked_map);
  const auto* owner = overworld_.overworld_map(owner_id);
  if (owner) {
    const int ox = world_x - OverworldCanvasLayout::GridX(owner_id) * 32;
    const int oy = world_y - OverworldCanvasLayout::GridY(owner_id) * 32;
    if (const auto* found = owner->event_overlay().FindTile(ox, oy)) {
      return found->tile_id;
    }
  }
  if (owner_id != clicked_map) {
    if (const auto* map = overworld_.overworld_map(clicked_map)) {
      const int ox = world_x - OverworldCanvasLayout::GridX(owner_id) * 32;
      const int oy = world_y - OverworldCanvasLayout::GridY(owner_id) * 32;
      if (const auto* found = map->event_overlay().FindTile(ox, oy)) {
        return found->tile_id;
      }
    }
  }
  return std::nullopt;
}

bool OverworldEditor::HasEventOverlayTileAtContext(
    const OverworldContextTarget& target) const {
  if (!target.valid(DisplayedMapCount()) ||
      IsProjectTerrainMap(target.map_id)) {
    return false;
  }
  const int wx = static_cast<int>(target.world_position.x) / 16;
  const int wy = static_cast<int>(target.world_position.y) / 16;
  return LookupEventOverlayTileAtWorld(target.world, wx, wy).has_value();
}

absl::Status OverworldEditor::EraseEventOverlayTileFromContext(
    const OverworldContextTarget& target) {
  if (!target.valid(DisplayedMapCount()) ||
      IsProjectTerrainMap(target.map_id)) {
    return absl::FailedPreconditionError("Invalid event overlay target");
  }
  FinalizeEventOverlayEdit();
  const int wx = static_cast<int>(target.world_position.x) / 16;
  const int wy = static_cast<int>(target.world_position.y) / 16;
  const absl::Status status =
      EraseEventOverlayTileAtWorld(target.world, wx, wy);
  FinalizeEventOverlayEdit();
  return status;
}

OverworldEditor::ViewportSnapshot OverworldEditor::CaptureViewportSnapshot()
    const {
  return ViewportSnapshot{
      .current_map = current_map_,
      .current_world = current_world_,
      .map_pinned = current_map_lock_,
      .scrolling = ow_map_canvas_.scrolling(),
      .global_scale = ow_map_canvas_.global_scale(),
  };
}

void OverworldEditor::RestoreViewportSnapshot(
    const ViewportSnapshot& snapshot) {
  current_world_ =
      std::clamp(snapshot.current_world, 0, kOverworldWorldCount - 1);
  const int map_cap = DisplayedMapCount();
  current_map_ =
      map_cap > 0 ? std::clamp(snapshot.current_map, 0, map_cap - 1) : 0;
  current_map_lock_ = snapshot.map_pinned;
  if (overworld_.is_loaded()) {
    if (const auto* map = overworld_.overworld_map(current_map_)) {
      current_parent_ = map->parent();
    } else {
      current_parent_ = current_map_;
    }
    if (!IsProjectTerrainMap(current_map_)) {
      overworld_.set_current_world(current_world_);
      overworld_.set_current_map(current_map_);
    }
  }
  if (snapshot.global_scale > 0.0f) {
    ow_map_canvas_.set_global_scale(snapshot.global_scale);
  }
  ow_map_canvas_.set_scrolling(snapshot.scrolling);
}

}  // namespace yaze::editor
