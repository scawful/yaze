#include "tile16_editor.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <array>
#include <memory>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/editor/overworld/tile16/tile16_editor_action_state.h"
#include "app/editor/overworld/tile16/tile16_editor_shortcuts.h"
#include "app/editor/overworld/tile16/tile8_source_interaction.h"
#include "app/gfx/backend/irenderer.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/debug/performance/performance_profiler.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/hex.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/tile16_metadata.h"
#include "zelda3/overworld/tile16_renderer.h"
#include "zelda3/overworld/tile16_stamp.h"
#include "zelda3/overworld/tile16_usage_index.h"
#include "zelda3/overworld/zscream_custom_layout.h"

namespace yaze {
namespace editor {

using namespace ImGui;

absl::Status Tile16Editor::Initialize(
    gfx::Bitmap& tile16_blockset_bmp, gfx::Bitmap& current_gfx_bmp,
    std::array<uint8_t, 0x200>& all_tiles_types) {
  session_.set_on_tile_selection_changed(
      [this](int tile_id) { blockset_selector_.SetSelectedTile(tile_id); });
  session_.set_on_tile8_sheet_resized([this](float width, float height) {
    tile8_source_canvas_.SetCanvasSize(ImVec2(width, height));
  });

  RETURN_IF_ERROR(session_.InitializeBitmaps(tile16_blockset_bmp,
                                             current_gfx_bmp, all_tiles_types));

  tile16_edit_canvas_.InitializeDefaults();
  tile8_source_canvas_.InitializeDefaults();

  blockset_selector_.AttachCanvas(&blockset_canvas_);
  blockset_selector_.SetTileCount(session_.editable_tile16_count());

  tile16_edit_canvas_.SetAutoResize(false);
  tile8_source_canvas_.SetAutoResize(false);

  if (session_.rom()) {
    tile16_edit_canvas_.InitializePaletteEditor(session_.rom());
    tile8_source_canvas_.InitializePaletteEditor(session_.rom());
  }

  SetCollisionTypes(all_tiles_types);
  *tile8_source_canvas_.custom_labels_enabled() =
      session_.mutable_show_tile_collision_ids();

  gui::AddTableColumn(tile_edit_table_, "##tile16ID", [&]() {
    Text(tr("Tile16: %02X"), session_.current_tile16());
  });
  gui::AddTableColumn(tile_edit_table_, "##tile8ID", [&]() {
    Text(tr("Tile8: %02X"), session_.current_tile8());
  });
  gui::AddTableColumn(tile_edit_table_, "##tile16Flip", [&]() {
    Checkbox(tr("X Flip"), session_.mutable_x_flip());
    Checkbox(tr("Y Flip"), session_.mutable_y_flip());
    Checkbox(tr("Priority"), session_.mutable_priority_tile());
  });

  return absl::OkStatus();
}

void Tile16Editor::SetCollisionTypes(const std::array<uint8_t, 0x200>& types) {
  session_.SetCollisionTypes(types);
  ImVector<std::string> labels;
  labels.reserve(static_cast<int>(types.size()));
  for (size_t i = 0; i < types.size(); ++i) {
    collision_label_storage_[i] = util::HexByte(types[i]);
    labels.push_back(collision_label_storage_[i]);
  }
  *tile8_source_canvas_.mutable_labels(0) = labels;
}

void Tile16Editor::ClearCollisionTypes() {
  session_.ClearCollisionTypes();
  ImVector<std::string> labels;
  labels.reserve(0x200);
  for (auto& label : collision_label_storage_) {
    label = "??";
    labels.push_back(label);
  }
  *tile8_source_canvas_.mutable_labels(0) = labels;
}

absl::Status Tile16Editor::Update() {
  // Legacy MenuBar shell removed — single chrome path is UpdateAsPanel().
  return UpdateAsPanel();
}

void Tile16Editor::DrawTile16Editor() {
  status_ = UpdateTile16Edit();
}

absl::Status Tile16Editor::UpdateAsPanel() {
  if (!session_.map_blockset_loaded()) {
    return absl::InvalidArgumentError("Blockset not initialized, open a ROM.");
  }
  if (services_.sync_graphics_preview) {
    graphics_refresh_status_ = services_.sync_graphics_preview();
  }

  if (session_.show_tile_collision_ids()) {
    if (!session_.collision_types_valid()) {
      TextDisabled("Collision labels unavailable for this map/layout.");
    } else if (session_.rom() &&
               zelda3::zscream::DetectLayout(*session_.rom()) ==
                   zelda3::zscream::LayoutDialect::kZScreamV5) {
      TextDisabled("Collision labels: static full-load sheet preview.");
    }
  }

  if (Button(ICON_MD_IMAGE " Edit Graphics")) {
    graphics_open_status_ = OpenGraphicsForActiveQuadrant();
  }
  if (IsItemHovered()) {
    SetTooltip(tr("Edit quadrant %d in Graphics Editor with live map palette & "
                  "preview"),
               session_.active_quadrant() + 1);
  }
  SameLine();
  TextDisabled("Q%d", session_.active_quadrant() + 1);
  SameLine();
  if (gui::ToggleButton(ICON_MD_INFO_OUTLINE " Tips##Tile16EditorTips",
                        show_hover_tooltips_)) {
    SetShowHoverTooltips(!show_hover_tooltips_);
  }
  if (IsItemHovered()) {
    SetTooltip("%s", show_hover_tooltips_
                         ? tr("Hover tooltips: ON (click to hide)")
                         : tr("Hover tooltips: OFF (hold Alt to peek)"));
  }
  SameLine();
  if (gui::ToggleButton(ICON_MD_BRUSH " Preview##Tile16StampPreview",
                        show_stamp_hover_preview_)) {
    show_stamp_hover_preview_ = !show_stamp_hover_preview_;
  }
  if (IsItemHovered()) {
    SetTooltip("%s", show_stamp_hover_preview_
                         ? tr("Brush stamp hover preview: ON")
                         : tr("Brush stamp hover preview: OFF"));
  }
  if (!graphics_open_status_.ok()) {
    ImGui::TextWrapped("Graphics edit unavailable: %s",
                       graphics_open_status_.message().data());
  }

  // Handle keyboard shortcuts (shared implementation)
  HandleKeyboardShortcuts();

  DrawTile16Editor();
  if (!status_.ok()) {
    ImGui::TextWrapped("Tile16 edit failed: %s", status_.message().data());
  }
  RETURN_IF_ERROR(UpdateLivePreview());

  return absl::OkStatus();
}

absl::Status Tile16Editor::UpdateBlockset() {
  if (session_.tile16_blockset_bmp() == nullptr) {
    return absl::FailedPreconditionError(
        "Tile16 blockset bitmap not initialized");
  }

  gui::BeginPadding(2);
  gui::BeginChildWithScrollbar("##Tile16EditorBlocksetScrollRegion");

  // Tile ID search/jump bar
  if (blockset_selector_.DrawFilterBar()) {
    RequestTileSwitch(blockset_selector_.GetSelectedTileID());
  }

  // Configure canvas frame options for blockset view
  gui::CanvasFrameOptions frame_opts;
  // The selector draws its own grid aligned to its tile cells.
  frame_opts.draw_grid = false;
  frame_opts.draw_context_menu = true;
  frame_opts.draw_overlay = true;
  frame_opts.render_popups = true;
  frame_opts.use_child_window = false;

  auto canvas_rt = gui::BeginCanvas(blockset_canvas_, frame_opts);
  gui::EndPadding();

  // Ensure selector is synced with current selection
  if (blockset_selector_.GetSelectedTileID() != session_.current_tile16()) {
    blockset_selector_.SetSelectedTile(session_.current_tile16());
  }

  // Render the selector widget (handles bitmap, grid, highlights, interaction)
  auto result =
      blockset_selector_.Render(*session_.tile16_blockset_bmp(), true);

  if (result.selection_changed) {
    // Selection does not create an edit or interrupt document history.
    RequestTileSwitch(result.selected_tile);
    util::logf("Selected Tile16 from blockset: %d", result.selected_tile);
  }

  gui::EndCanvas(blockset_canvas_, canvas_rt, frame_opts);
  EndChild();

  return absl::OkStatus();
}

void Tile16Editor::HandleKeyboardShortcuts() {
  // Child windows of this panel only. RootAndChildWindows is true whenever
  // the overworld map canvas (a sibling under the same root) is focused, so
  // Command+Z was consumed as a Tile16 undo while hovering the map.
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
      !ImGui::IsAnyItemActive()) {
    const ImGuiIO& io = ImGui::GetIO();
#if defined(__APPLE__)
    const bool platform_primary_held = io.KeyCtrl || io.KeySuper;
#else
    const bool platform_primary_held = io.KeyCtrl;
#endif
    const bool ctrl_held = platform_primary_held ||
                           ImGui::IsKeyDown(ImGuiKey_LeftCtrl) ||
                           ImGui::IsKeyDown(ImGuiKey_RightCtrl);

    // Editing shortcuts (only fire without Ctrl to avoid conflicts)
    if (ImGui::IsKeyPressed(ImGuiKey_Delete)) {
      status_ = ClearTile16();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_H) && !ctrl_held) {
      status_ = FlipTile16Horizontal();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_V) && !ctrl_held) {
      status_ = FlipTile16Vertical();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_R) && !ctrl_held) {
      status_ = RotateTile16();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F) && !ctrl_held) {
      if (session_.current_tile8() >= 0 &&
          session_.current_tile8() <
              static_cast<int>(
                  session_.mutable_current_gfx_individual().size())) {
        status_ = FillTile16WithTile8(session_.current_tile8());
      }
    }

    if (!ctrl_held) {
      if (ImGui::IsKeyPressed(ImGuiKey_P)) {
        session_.set_edit_mode(Tile16EditMode::kPaint);
      }
      if (ImGui::IsKeyPressed(ImGuiKey_I)) {
        session_.set_edit_mode(Tile16EditMode::kPick);
      }
      if (ImGui::IsKeyPressed(ImGuiKey_U)) {
        session_.set_edit_mode(Tile16EditMode::kUsageProbe);
      }
      if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_N)) {
        status_ = SelectNextUnusedTile16();
      }
    }

    // Palette shortcuts
    if (ImGui::IsKeyPressed(ImGuiKey_Q)) {
      status_ = CyclePalette(false);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_E)) {
      status_ = CyclePalette(true);
    }

    // Numeric shortcuts:
    //  - 1..4 focus tile16 quadrants
    //  - Ctrl+1..8 switch brush palette rows
    for (int i = 0; i < 8; ++i) {
      if (!ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_1 + i))) {
        continue;
      }
      const Tile16NumericShortcutResult shortcut =
          ResolveTile16NumericShortcut(ctrl_held, i);
      if (shortcut.quadrant_focus.has_value()) {
        session_.set_active_quadrant(*shortcut.quadrant_focus);
      }
      if (shortcut.palette_id.has_value()) {
        session_.set_current_palette(*shortcut.palette_id);
        status_ = RefreshAllPalettes();
      }
    }

    // Ctrl-modified shortcuts
    if (ctrl_held) {
      if (!session_.has_shared_history() && ImGui::IsKeyPressed(ImGuiKey_Z)) {
        status_ = io.KeyShift ? Redo() : Undo();
      }
      if (!session_.has_shared_history() && ImGui::IsKeyPressed(ImGuiKey_Y)) {
        status_ = Redo();
      }
      if (ImGui::IsKeyPressed(ImGuiKey_C)) {
        status_ = CopyTile16ToClipboard(session_.current_tile16());
      }
      if (ImGui::IsKeyPressed(ImGuiKey_V)) {
        status_ = PasteTile16FromClipboard();
      }
      if (io.KeyShift && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_D)) {
        status_ = CloneCurrentToDestination(-1);
      }
    }
  }
}

absl::Status Tile16Editor::DrawToCurrentTile16(ImVec2 pos,
                                               const gfx::Bitmap* source_tile) {
  return session_.DrawToCurrentTile16({pos.x, pos.y}, source_tile);
}

absl::Status Tile16Editor::HandleTile16CanvasClick(const ImVec2& tile_position,
                                                   bool left_click,
                                                   bool right_click) {
  return session_.HandleTile16CanvasClick({tile_position.x, tile_position.y},
                                          left_click, right_click);
}

ImVec2 Tile16Editor::Tile16PreviewDisplayPixelToTilePosition(
    const ImVec2& display_position) {
  const Tile16LocalPos local =
      Tile16EditSession::Tile16PreviewDisplayPixelToTilePosition(
          {display_position.x, display_position.y});
  return ImVec2(local.x, local.y);
}

absl::Status Tile16Editor::PickTile8FromTile16(const ImVec2& position) {
  return session_.PickTile8FromTile16({position.x, position.y});
}

absl::Status Tile16Editor::LoadLayoutFromScratch(int slot) {
  RETURN_IF_ERROR(session_.LoadLayoutFromScratch(slot));
  blockset_selector_.SetSelectedTile(session_.current_tile16());
  selected_tiles_.clear();
  selected_tiles_.reserve(64);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      const int tile_id = session_.layout_scratch(slot).tile_layout[y][x];
      if (tile_id >= 0) {
        selected_tiles_.push_back(tile_id);
      }
    }
  }
  selection_start_tile_ = session_.current_tile16();
  return absl::OkStatus();
}

absl::Status Tile16Editor::Undo() {
  const std::string step = session_.UndoDescription();
  RETURN_IF_ERROR(session_.Undo());
  last_history_message_ = absl::StrFormat("Undid: %s", step);
  return absl::OkStatus();
}

absl::Status Tile16Editor::Redo() {
  const std::string step = session_.RedoDescription();
  RETURN_IF_ERROR(session_.Redo());
  last_history_message_ = absl::StrFormat("Redid: %s", step);
  return absl::OkStatus();
}

absl::Status Tile16Editor::SelectNextUnusedTile16() {
  if (!services_.usage_snapshot) {
    return absl::FailedPreconditionError("Usage snapshot is unavailable");
  }
  const auto& snapshot = services_.usage_snapshot();
  if (!snapshot.ready()) {
    return absl::FailedPreconditionError("Usage snapshot is not ready");
  }
  const auto next = FindNextUnusedTile16(snapshot, session_.current_tile16());
  if (!next.has_value()) {
    return absl::NotFoundError("No unused Tile16 slot available");
  }
  if (services_.select_tile) {
    return services_.select_tile(*next);
  }
  RequestTileSwitch(*next);
  return absl::OkStatus();
}

absl::Status Tile16Editor::StepFilteredTile16(int step) {
  const Tile16UsageFilter filter = usage_filter();
  if (filter == Tile16UsageFilter::kAll) {
    const int count = std::max(1, session_.editable_tile16_count());
    const int dir = step < 0 ? -1 : 1;
    const int next =
        ((session_.current_tile16() + dir) % count + count) % count;
    if (services_.select_tile) {
      return services_.select_tile(next);
    }
    RequestTileSwitch(next);
    return absl::OkStatus();
  }
  if (!services_.usage_snapshot) {
    return absl::FailedPreconditionError("Usage snapshot is unavailable");
  }
  const auto& snapshot = services_.usage_snapshot();
  if (!snapshot.ready()) {
    return absl::FailedPreconditionError("Usage snapshot is not ready");
  }
  const auto next =
      FindNextMatchingTile16(snapshot, filter, session_.current_tile16(), step);
  if (!next.has_value()) {
    return absl::NotFoundError(absl::StrFormat("No Tile16 matches filter '%s'",
                                               Tile16UsageFilterLabel(filter)));
  }
  if (services_.select_tile) {
    return services_.select_tile(*next);
  }
  RequestTileSwitch(*next);
  return absl::OkStatus();
}

}  // namespace editor
}  // namespace yaze
