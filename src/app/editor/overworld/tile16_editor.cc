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
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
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
    gui::ScopedTabularFont tabular_font;
    Text(tr("Tile16: %02X"), session_.current_tile16());
  });
  gui::AddTableColumn(tile_edit_table_, "##tile8ID", [&]() {
    gui::ScopedTabularFont tabular_font;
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
  {
    gui::ScopedTabularFont tabular_font;
    TextDisabled("Q%d", session_.active_quadrant() + 1);
  }
  const Tile16UsageSnapshot* usage_snapshot =
      services_.usage_snapshot ? &services_.usage_snapshot() : nullptr;
  const int cur_tile_id = session_.current_tile16();
  const std::optional<int> next_free_safe =
      (usage_snapshot != nullptr && usage_snapshot->ready())
          ? FindFirstUnusedTile16(*usage_snapshot, cur_tile_id)
          : std::nullopt;
  SameLine();
  {
    gui::DisabledScope clone_disabled(!next_free_safe.has_value());
    if (Button(ICON_MD_CONTENT_COPY " Clone Free##Tile16TopClone")) {
      status_ = CloneCurrentToDestination(-1);
    }
    if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (next_free_safe.has_value()) {
        SetTooltip(
            tr("Clone Tile16 0x%03X to next free unpinned slot 0x%03X "
               "(Ctrl+Shift+D; skips ASM pins, overlays, and used slots)"),
            cur_tile_id, *next_free_safe);
      } else {
        SetTooltip("%s", usage_snapshot == nullptr || !usage_snapshot->ready()
                             ? tr("Usage index is not ready.")
                             : tr("No free unpinned Tile16 slot available."));
      }
    }
  }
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

  // Compact OOST bank + live blast-radius strip.
  {
    gui::ScopedTabularFont tabular_font;
    const std::string bank_badge = services_.active_bank_label
                                       ? services_.active_bank_label()
                                       : std::string("Shared W0");
    TextDisabled("%s · 0x%03X ·", bank_badge.c_str(), cur_tile_id);
    SameLine();
    if (usage_snapshot != nullptr && usage_snapshot->ready()) {
      const auto cls = ClassifyTile16Slot(*usage_snapshot, cur_tile_id);
      const bool is_protected =
          usage_snapshot->protected_ids.contains(cur_tile_id);
      if (is_protected) {
        gui::ThemedTextF(gui::SemanticColor::Warning, "%s",
                         tr("Pinned/Protected"));
      } else if (cls.slot_class == Tile16SlotClass::kAsmReferenced) {
        gui::ThemedTextF(gui::SemanticColor::Warning, "%s",
                         tr("Overlay/ASM ref"));
      } else if (cls.map_uses == 0) {
        gui::ThemedTextF(gui::SemanticColor::Success, "%s", tr("Free safe"));
      } else {
        const auto maps = services_.maps_using_current
                              ? services_.maps_using_current()
                              : std::vector<std::pair<int, int>>{};
        const int map_count = static_cast<int>(maps.size());
        gui::ThemedTextF(map_count > 1 ? gui::SemanticColor::Warning
                                       : gui::SemanticColor::Info,
                         tr("%d map%s (%d uses)"), map_count,
                         map_count == 1 ? "" : "s", cls.map_uses);
        if (IsItemHovered() && !maps.empty()) {
          std::string tip =
              absl::StrFormat("Editing 0x%03X in %s affects %d map(s):\n",
                              cur_tile_id, bank_badge, map_count);
          const size_t limit = std::min<size_t>(maps.size(), 10);
          for (size_t i = 0; i < limit; ++i) {
            if (i > 0) {
              tip += ", ";
            }
            tip += absl::StrFormat("$%02X (%d)", maps[i].first, maps[i].second);
          }
          if (maps.size() > limit) {
            tip += absl::StrFormat(" +%zu more", maps.size() - limit);
          }
          SetTooltip("%s", tip.c_str());
        }
      }
      if (next_free_safe.has_value()) {
        SameLine();
        TextDisabled("· %d free", usage_snapshot->unused_count);
      }
    } else {
      TextDisabled("%s", tr("Usage pending"));
    }
  }
  if (!graphics_open_status_.ok()) {
    const std::string err(graphics_open_status_.message());
    {
      gui::StyleColorGuard err_color(ImGuiCol_Text, gui::GetErrorVec4());
      gui::TextWrapScope wrap(0.0f);
      ImGui::Text("%s %s: %s", ICON_MD_ERROR_OUTLINE,
                  tr("Graphics edit unavailable"), err.c_str());
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Dismiss##Tile16GfxErr"))) {
      graphics_open_status_ = absl::OkStatus();
    }
  }

  // Handle keyboard shortcuts (shared implementation)
  HandleKeyboardShortcuts();

  DrawTile16Editor();
  if (!status_.ok()) {
    const std::string err(status_.message());
    {
      gui::StyleColorGuard err_color(ImGuiCol_Text, gui::GetErrorVec4());
      gui::TextWrapScope wrap(0.0f);
      ImGui::Text("%s %s: %s", ICON_MD_ERROR_OUTLINE,
                  tr("Could not update Tile16"), err.c_str());
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Dismiss##Tile16EditErr"))) {
      status_ = absl::OkStatus();
    }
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
  const ImGuiIO& io = ImGui::GetIO();
  Tile16ShortcutGateInput gate;
  gate.window_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
  gate.any_item_active = ImGui::IsAnyItemActive();
  gate.want_text_input = io.WantTextInput;
  gate.any_popup_open = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
  if (!ShouldHandleTile16EditorShortcuts(gate)) {
    return;
  }

  const bool ctrl_held = io.KeyCtrl || io.KeySuper ||
                         ImGui::IsKeyDown(ImGuiKey_LeftCtrl) ||
                         ImGui::IsKeyDown(ImGuiKey_RightCtrl);
  const bool alt_held = io.KeyAlt;
  const bool bare_key = CanFireBareTile16Key(ctrl_held, alt_held, io.KeySuper);

  // Editing shortcuts (only fire without Ctrl/Cmd/Alt to avoid mode errors)
  if (bare_key) {
    if (ImGui::IsKeyPressed(ImGuiKey_Delete) ||
        ImGui::IsKeyPressed(ImGuiKey_Backspace)) {
      status_ = ClearTile16();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_H)) {
      status_ = FlipTile16Horizontal();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_V)) {
      status_ = FlipTile16Vertical();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_R)) {
      status_ = RotateTile16();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F)) {
      if (session_.current_tile8() >= 0 &&
          session_.current_tile8() <
              static_cast<int>(
                  session_.mutable_current_gfx_individual().size())) {
        status_ = FillTile16WithTile8(session_.current_tile8());
      }
    }
    if (ImGui::IsKeyPressed(ImGuiKey_P)) {
      session_.set_edit_mode(Tile16EditMode::kPaint);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_I)) {
      session_.set_edit_mode(Tile16EditMode::kPick);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_U)) {
      session_.set_edit_mode(Tile16EditMode::kUsageProbe);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_N)) {
      status_ = SelectNextUnusedTile16();
    }
    // Palette shortcuts
    if (ImGui::IsKeyPressed(ImGuiKey_Q)) {
      status_ = CyclePalette(false);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_E)) {
      status_ = CyclePalette(true);
    }
  }

  // Numeric shortcuts:
  //  - 1..4 focus tile16 quadrants (bare keys only)
  //  - Ctrl/Cmd+1..8 switch brush palette rows
  if (!alt_held) {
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
  }

  // Ctrl/Cmd-modified shortcuts
  if (ctrl_held && !alt_held) {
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
    if (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_D)) {
      status_ = CloneCurrentToDestination(-1);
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

absl::Status Tile16Editor::ResolveTile8DropForOverworldSheet(
    int source_sheet_id, int pixel_x, int pixel_y,
    const std::array<uint8_t, 8>& blockset_sheets, uint16_t* out_tile8_id) {
  if (out_tile8_id == nullptr) {
    return absl::InvalidArgumentError("out_tile8_id must not be null");
  }
  if (source_sheet_id < 0) {
    return absl::InvalidArgumentError(
        "Scratch/unassigned graphics (source_sheet_id < 0) cannot resolve to "
        "a map blockset Tile8 ID");
  }
  if (source_sheet_id >= static_cast<int>(zelda3::kNumGfxSheets)) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Sheet $%02X is outside valid ROM sheet range ($00-$%02X)",
        source_sheet_id, zelda3::kNumGfxSheets - 1));
  }
  if (pixel_x < 0 || pixel_x >= 128 || pixel_y < 0 || pixel_y >= 32) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Sheet pixel coordinates (%d, %d) out of bounds for 128x32 sheet",
        pixel_x, pixel_y));
  }

  int found_slot = -1;
  for (int slot = 0; slot < 8; ++slot) {
    if (static_cast<int>(blockset_sheets[slot]) == source_sheet_id) {
      found_slot = slot;
      break;
    }
  }
  if (found_slot < 0) {
    return absl::NotFoundError(absl::StrFormat(
        "Sheet $%02X is not in the active Overworld map's blockset "
        "[%02X %02X %02X %02X %02X %02X %02X %02X]",
        source_sheet_id, blockset_sheets[0], blockset_sheets[1],
        blockset_sheets[2], blockset_sheets[3], blockset_sheets[4],
        blockset_sheets[5], blockset_sheets[6], blockset_sheets[7]));
  }

  const int tile_x = pixel_x / 8;
  const int tile_y = pixel_y / 8;
  *out_tile8_id = static_cast<uint16_t>(found_slot * 64 + tile_y * 16 + tile_x);
  return absl::OkStatus();
}

std::array<uint8_t, 8> Tile16Editor::ActiveBlocksetSheets() const {
  std::array<uint8_t, 8> sheets{};
  sheets.fill(0xFF);
  for (int slot = 0; slot < 8; ++slot) {
    const uint16_t slot_sheet = GetSlotSheetId(slot);
    if (slot_sheet < zelda3::kNumGfxSheets) {
      sheets[slot] = static_cast<uint8_t>(slot_sheet);
      continue;
    }
    if (services_.describe_tile8) {
      const Tile8SheetSource described =
          services_.describe_tile8(slot * 64 + 32);
      if (described.available && !described.animated_sheet &&
          described.sheet_id >= 0 &&
          described.sheet_id < static_cast<int>(zelda3::kNumGfxSheets)) {
        sheets[slot] = static_cast<uint8_t>(described.sheet_id);
      }
    }
  }
  return sheets;
}

absl::Status Tile16Editor::ApplyGfxSubsetDrop(
    int target_quadrant, const gui::GfxSubsetDragPayload& subset) {
  auto fail = [this](absl::Status status) {
    drop_feedback_ = std::string(status.message());
    drop_feedback_is_error_ = true;
    return status;
  };

  if (subset.source_sheet_id < 0) {
    return fail(absl::InvalidArgumentError(
        "Cannot assign scratch/unassigned graphics directly to Tile16 "
        "(source_sheet_id < 0); drag from a sheet in the active map's "
        "blockset."));
  }
  if (!((subset.width == 8 && subset.height == 8) ||
        (subset.width == 16 && subset.height == 16))) {
    return fail(absl::InvalidArgumentError(absl::StrFormat(
        "Tile16 drop expects an 8x8 or 16x16 subset (got %dx%d)", subset.width,
        subset.height)));
  }

  const std::array<uint8_t, 8> blockset_sheets = ActiveBlocksetSheets();
  if (subset.width == 8 && subset.height == 8) {
    uint16_t tile8_id = 0;
    const absl::Status resolve_status = ResolveTile8DropForOverworldSheet(
        subset.source_sheet_id, subset.x, subset.y, blockset_sheets, &tile8_id);
    if (!resolve_status.ok()) {
      return fail(resolve_status);
    }
    if (!session_.map_blockset_loaded() || !GetCurrentTile16Data()) {
      return fail(absl::FailedPreconditionError(
          "Open a ROM and Tile16 before dropping graphics"));
    }
    const int clamped_quadrant = std::clamp(target_quadrant, 0, 3);
    gfx::Tile16 edited = session_.current_tile16_data();
    zelda3::MutableTile16QuadrantInfo(edited, clamped_quadrant).id_ = tile8_id;
    zelda3::SyncTile16TilesInfo(&edited);
    const absl::Status apply_status = ReplaceCurrentTile(edited);
    if (!apply_status.ok()) {
      return fail(apply_status);
    }
    session_.set_active_quadrant(clamped_quadrant);
    (void)SelectTile8(tile8_id);
    status_ = absl::OkStatus();
    static constexpr std::array<const char*, 4> kQuadNames = {"TL", "TR", "BL",
                                                              "BR"};
    drop_feedback_ = absl::StrFormat(
        "Assigned Sheet $%02X Tile8 $%03X to %s of Tile16 0x%03X",
        subset.source_sheet_id, tile8_id, kQuadNames[clamped_quadrant],
        session_.current_tile16());
    drop_feedback_is_error_ = false;
    return absl::OkStatus();
  }

  // 16x16 drop: resolve (0,0), (8,0), (0,8), (8,8) into TL, TR, BL, BR.
  static constexpr std::array<std::pair<int, int>, 4> kOffsets = {{
      {0, 0},
      {8, 0},
      {0, 8},
      {8, 8},
  }};
  std::array<uint16_t, 4> resolved_ids{};
  for (int q = 0; q < 4; ++q) {
    const absl::Status resolve_status = ResolveTile8DropForOverworldSheet(
        subset.source_sheet_id, subset.x + kOffsets[q].first,
        subset.y + kOffsets[q].second, blockset_sheets, &resolved_ids[q]);
    if (!resolve_status.ok()) {
      return fail(resolve_status);
    }
  }
  if (!session_.map_blockset_loaded() || !GetCurrentTile16Data()) {
    return fail(absl::FailedPreconditionError(
        "Open a ROM and Tile16 before dropping graphics"));
  }
  gfx::Tile16 edited = session_.current_tile16_data();
  for (int q = 0; q < 4; ++q) {
    zelda3::MutableTile16QuadrantInfo(edited, q).id_ = resolved_ids[q];
  }
  zelda3::SyncTile16TilesInfo(&edited);
  const absl::Status apply_status = ReplaceCurrentTile(edited);
  if (!apply_status.ok()) {
    return fail(apply_status);
  }
  session_.set_active_quadrant(0);
  (void)SelectTile8(resolved_ids[0]);
  status_ = absl::OkStatus();
  drop_feedback_ = absl::StrFormat(
      "Applied Sheet $%02X 16x16 block (Tile8 $%03X/$%03X/$%03X/$%03X) to "
      "Tile16 0x%03X",
      subset.source_sheet_id, resolved_ids[0], resolved_ids[1], resolved_ids[2],
      resolved_ids[3], session_.current_tile16());
  drop_feedback_is_error_ = false;
  return absl::OkStatus();
}

bool Tile16Editor::HandleGfxSubsetDropTarget(int target_quadrant) {
  bool accepted = false;
  if (ImGui::BeginDragDropTarget()) {
    if (gui::GfxSubsetDragPayload subset; gui::AcceptGfxSubsetDrop(&subset)) {
      (void)ApplyGfxSubsetDrop(target_quadrant, subset);
      accepted = true;
    }
    ImGui::EndDragDropTarget();
  }
  return accepted;
}

}  // namespace editor
}  // namespace yaze
