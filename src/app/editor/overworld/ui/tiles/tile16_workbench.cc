// Tile16 editor workbench UI (draw/layout). Domain logic: tile16/tile16_edit_session.
#include "app/editor/overworld/tile16_editor.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/editor/overworld/tile16/tile16_editor_action_state.h"
#include "app/editor/overworld/tile16/tile16_editor_shortcuts.h"
#include "app/editor/overworld/tile16/tile8_source_interaction.h"
#include "app/editor/overworld/ui/tiles/tile16_selector_toolbar.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/gfx/backend/irenderer.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/debug/performance/performance_profiler.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/canvas/item_context_menu.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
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
#include "zelda3/resource_labels.h"
#include "zelda3/zelda3_labels.h"

namespace yaze {
namespace editor {

namespace {

const char* EditModeLabel(Tile16EditMode mode) {
  switch (mode) {
    case Tile16EditMode::kPaint:
      return "Paint";
    case Tile16EditMode::kPick:
      return "Pick";
    case Tile16EditMode::kUsageProbe:
      return "Usage Probe";
    default:
      return "Paint";
  }
}

gfx::TileInfo& TileInfoForQuadrant(gfx::Tile16* tile, int quadrant) {
  return zelda3::MutableTile16QuadrantInfo(*tile, quadrant);
}

void SyncTilesInfoArray(gfx::Tile16* tile) {
  zelda3::SyncTile16TilesInfo(tile);
}

}  // namespace

using namespace ImGui;

void Tile16Editor::DrawEditMenuItems() {
  // These keys work only while the Tile16 panel has focus, so they are tooltips
  // instead of menu hints that would read as global (and clash with Copy/Paste).
  if (MenuItem(tr("Copy Current Tile16"))) {
    status_ = CopyTile16ToClipboard(session_.current_tile16());
  }
  SetItemTooltip("%s", tr("Ctrl+C in the Tile16 panel"));
  if (MenuItem(tr("Paste to Current Tile16"))) {
    status_ = PasteTile16FromClipboard();
  }
  SetItemTooltip("%s", tr("Ctrl+V in the Tile16 panel"));
  if (MenuItem(tr("Clone to next unused tile"))) {
    status_ = CloneCurrentToDestination(-1);
  }
  SetItemTooltip("%s", tr("Ctrl+Shift+D in the Tile16 panel"));
  Separator();
  if (MenuItem(tr("Flip Tile16 Horizontal"))) {
    status_ = FlipTile16Horizontal();
  }
  SetItemTooltip("%s", tr("H in the Tile16 panel"));
  if (MenuItem(tr("Flip Tile16 Vertical"))) {
    status_ = FlipTile16Vertical();
  }
  SetItemTooltip("%s", tr("V in the Tile16 panel"));
  if (MenuItem(tr("Rotate Tile16"))) {
    status_ = RotateTile16();
  }
  SetItemTooltip("%s", tr("R in the Tile16 panel"));
  if (MenuItem(tr("Clear Tile16"))) {
    status_ = ClearTile16();
  }
  SetItemTooltip("%s", tr("Delete in the Tile16 panel"));
}

absl::Status Tile16Editor::CloneCurrentToDestination(int dest_id) {
  const int source = session_.current_tile16();
  // Only the host can compare the bound bank with its saved definitions.
  if (dest_id < 0 && services_.clone_checked)
    return services_.clone_checked(source, dest_id);
  if (services_.usage_snapshot &&
      services_.usage_snapshot().allocation_gate.restricted) {
    if (!services_.clone_checked) {
      return absl::FailedPreconditionError(
          "The world-specific clone service is unavailable.");
    }
    return services_.clone_checked(source, dest_id);
  }
  int dest = dest_id;
  if (dest < 0) {
    if (!services_.usage_snapshot) {
      return absl::FailedPreconditionError("Tile16 usage index is not ready");
    }
    const auto& usage = services_.usage_snapshot();
    if (!usage.ready() || !usage.asm_data_available ||
        usage.allocation_gate.restricted) {
      return absl::FailedPreconditionError(
          "Tile16 references changed or unavailable");
    }
    // Skip page overrides and unwritable slots even if no map places them.
    for (int id = 0;
         id < std::min(usage.tile_count, session_.editable_tile16_count());
         ++id) {
      if (id == source || session_.is_tile_modified(id) ||
          usage.protected_ids.contains(id) ||
          ClassifyTile16Slot(usage, id).slot_class !=
              Tile16SlotClass::kUnused ||
          Tile16AllocationRefusal(usage, id).has_value() ||
          session_.ActivePageOverrideMapIdFor(id).has_value() ||
          !session_.CheckWritable(id).ok())
        continue;
      dest = id;
      break;
    }
    if (dest < 0) {
      return absl::FailedPreconditionError("No writable, verified free Tile16");
    }
  }
  RETURN_IF_ERROR(session_.CloneTile16To(source, dest));
  if (services_.notify_cloned) {
    services_.notify_cloned(source, dest);
  }
  return absl::OkStatus();
}

void Tile16Editor::DrawTile16Metadata() {
  const gfx::Tile16& tile = session_.current_tile16_data();
  const Tile16UsageSnapshot* snapshot =
      services_.usage_snapshot ? &services_.usage_snapshot() : nullptr;
  const int tile_id = session_.current_tile16();
  const auto writable = session_.CheckWritable(tile_id);
  if (!writable.ok()) {
    ImGui::TextWrapped("%s", writable.message().data());
  }
  const auto classification = snapshot != nullptr
                                  ? ClassifyTile16Slot(*snapshot, tile_id)
                                  : Tile16SlotClassification{};
  const int dup_group_size =
      (snapshot != nullptr && tile_id >= 0 &&
       tile_id < static_cast<int>(snapshot->duplicate_group_sizes.size()))
          ? snapshot->duplicate_group_sizes[tile_id]
          : 0;
  std::string header_label;
  if (snapshot != nullptr && snapshot->ready()) {
    header_label =
        dup_group_size >= 2
            ? absl::StrFormat("%s (%d uses · Dup x%d)###Tile16Details",
                              tr("Tile16 details & map usage"),
                              classification.map_uses, dup_group_size)
            : absl::StrFormat("%s (%d uses)###Tile16Details",
                              tr("Tile16 details & map usage"),
                              classification.map_uses);
  } else {
    header_label =
        absl::StrFormat("%s###Tile16Details", tr("Tile16 details & map usage"));
  }
  if (!ImGui::CollapsingHeader(header_label.c_str())) {
    return;
  }

  // Clone actions live in More (top action row).
  if (snapshot != nullptr && snapshot->ready()) {
    const char* kind =
        classification.slot_class == Tile16SlotClass::kUnused
            ? (snapshot->asm_data_available ? tr("unplaced") : tr("Unverified"))
        : classification.slot_class == Tile16SlotClass::kAsmReferenced
            ? tr("overlay/ASM only")
            : tr("used");
    ImGui::Text(tr("Placed %d times · %s"), classification.map_uses, kind);
    if (classification.slot_class == Tile16SlotClass::kUnused &&
        ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", Tile16UnusedSourceText(*snapshot).c_str());
    }
    if (dup_group_size >= 2) {
      gui::ThemedTextF(
          gui::SemanticColor::Warning,
          tr("Visual duplicate: shares rendered pixels with %d Tile16 slot(s)"),
          dup_group_size);
    }
    const auto users = snapshot->asm_users.find(tile_id);
    if (classification.asm_referenced && users != snapshot->asm_users.end()) {
      ImGui::TextDisabled("%s %s", tr("Overlay/ASM:"), users->second.c_str());
    } else if (!snapshot->asm_data_available) {
      ImGui::TextDisabled("%s", tr("Overlay/ASM references are not loaded."));
    } else {
      ImGui::TextDisabled("%s", tr("Overlay/ASM: none"));
    }
  } else {
    ImGui::TextDisabled("%s", tr("Usage index is not ready."));
  }
  if (!graphics_refresh_status_.ok()) {
    ImGui::TextWrapped("%s", graphics_refresh_status_.message().data());
  }

  constexpr const char* kQuadrantNames[] = {"TL", "TR", "BL", "BR"};
  if (ImGui::BeginTable("##Tile16Quadrants", 2,
                        ImGuiTableFlags_SizingStretchProp)) {
    for (int quadrant = 0; quadrant < 4; ++quadrant) {
      if (quadrant % 2 == 0) {
        ImGui::TableNextRow();
      }
      ImGui::TableNextColumn();
      const gfx::TileInfo& info = zelda3::Tile16QuadrantInfo(tile, quadrant);
      ImGui::PushID(quadrant);
      auto& preview = session_.current_tile16_bmp();
      if (preview.is_active() && preview.texture() != nullptr) {
        const float u = (quadrant % 2) * 0.5f;
        const float v = (quadrant / 2) * 0.5f;
        ImGui::Image((ImTextureID)(intptr_t)preview.texture(),
                     ImVec2(32.0f, 32.0f), ImVec2(u, v),
                     ImVec2(u + 0.5f, v + 0.5f));
        HandleGfxSubsetDropTarget(quadrant);
        ImGui::SameLine();
      }
      ImGui::BeginGroup();
      ImGui::Text("%s  T8 0x%03X", kQuadrantNames[quadrant], info.id_);
      ImGui::TextDisabled(
          "Pal %d  %s  %s%s", info.palette_, info.over_ ? "Pri" : "—",
          info.horizontal_mirror_ ? "H" : "", info.vertical_mirror_ ? "V" : "");
      Tile8SheetSource sheet;
      if (services_.describe_tile8) {
        sheet = services_.describe_tile8(info.id_);
      } else if (info.id_ >= 0) {
        sheet.slot = GetSheetIndexForTile8(info.id_);
        sheet.index_in_sheet = info.id_ % 64;
        if (sheet.slot >= 0 && sheet.slot < 8) {
          sheet.sheet_id = GetSlotSheetId(sheet.slot);
          sheet.available =
              sheet.sheet_id >= 0 &&
              sheet.sheet_id < static_cast<int>(zelda3::kNumGfxSheets);
        }
      }
      if (sheet.is_4bpp_preview) {
        ImGui::TextColored(gui::GetPrimaryVec4(),
                           "[4BPP · 0-15 · Project Preview]");
      } else if (sheet.available) {
        const bool high_half = sheet.slot == 0 || sheet.slot == 3 ||
                               sheet.slot == 4 || sheet.slot == 5;
        ImGui::TextDisabled("%s %d  [3BPP · 0-7 %s · %s $%02X] #%d", tr("Slot"),
                            sheet.slot, high_half ? "Hi" : "Lo",
                            sheet.animated_sheet ? tr("Anim") : tr("Sheet"),
                            sheet.sheet_id, sheet.index_in_sheet);
      } else {
        ImGui::TextDisabled("%s", tr("No graphics sheet for this Tile8."));
      }
      if (session_.collision_types_valid() && info.id_ >= 0 &&
          info.id_ < 0x200) {
        const uint8_t type = session_.all_tiles_types()[info.id_];
        const auto& names = zelda3::Zelda3Labels::GetTileTypeNames();
        const char* type_name = type < names.size() ? names[type].c_str() : "";
        ImGui::TextDisabled("Type 0x%02X %s", type, type_name);
      } else {
        ImGui::TextDisabled("%s", tr("Collision: n/a"));
      }
      {
        const bool can_open =
            ((sheet.available || sheet.is_4bpp_preview) &&
             (open_graphics_for_quadrant_ || services_.open_tile8_sheet));
        gui::DisabledScope sheet_disabled(!can_open);
        if (ImGui::SmallButton(tr("Edit Graphics"))) {
          absl::Status open_status;
          if (open_graphics_for_quadrant_) {
            open_status = open_graphics_for_quadrant_(session_.current_tile16(),
                                                      quadrant);
          }
          if ((!open_graphics_for_quadrant_ || !open_status.ok()) &&
              services_.open_tile8_sheet) {
            open_status = services_.open_tile8_sheet(info.id_);
          }
          status_ = open_status;
        }
      }
      if ((!sheet.available && !sheet.is_4bpp_preview) ||
          (!open_graphics_for_quadrant_ && !services_.open_tile8_sheet)) {
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
          ImGui::SetTooltip("%s",
                            tr("This Tile8 has no graphics sheet to open."));
        }
      } else if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "%s",
            sheet.is_4bpp_preview
                ? tr("Open this 4bpp project preview tile in Graphics Editor "
                     "with full 0-15 colors.")
                : tr("Open this quadrant's sheet in Graphics Editor with live "
                     "map palette & preview."));
      }
      ImGui::EndGroup();
      HandleGfxSubsetDropTarget(quadrant);
      ImGui::PopID();
    }
    ImGui::EndTable();
  }

  if (services_.maps_using_current) {
    const auto maps = services_.maps_using_current();
    ImGui::TextDisabled("%s", tr("Maps"));
    if (maps.empty()) {
      ImGui::TextDisabled("%s", tr("Not placed on any map."));
    } else {
      ImGui::BeginChild("##Tile16MapUses",
                        ImVec2(0.0f, gui::ScaledSize(0.0f, 96.0f).y),
                        ImGuiChildFlags_Borders);
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(maps.size()));
      while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
          const auto [map_id, placements] = maps[row];
          const std::string label = absl::StrFormat(
              "$%02X %s  (%d)##map%d", map_id,
              zelda3::GetOverworldMapLabel(map_id), placements, map_id);
          if (ImGui::Selectable(label.c_str())) {
            if (services_.jump_to_map) {
              services_.jump_to_map(map_id);
            }
          }
        }
      }
      ImGui::EndChild();
    }
  }
}

void Tile16Editor::DrawOverworldMenuItems() {
  if (MenuItem(tr("Show Grid"), nullptr, session_.show_tile_grid())) {
    *session_.mutable_show_tile_grid() = !session_.show_tile_grid();
    SyncOverlayFlagsWithCanvases();
  }
  if (MenuItem(tr("Show Collision IDs"), nullptr,
               session_.show_tile_collision_ids())) {
    *session_.mutable_show_tile_collision_ids() =
        !session_.show_tile_collision_ids();
    SyncOverlayFlagsWithCanvases();
  }
  Separator();
  if (BeginMenu(tr("Scratch Slots"))) {
    for (int i = 0; i < 4; i++) {
      std::string slot_name = "Slot " + std::to_string(i + 1);
      if (session_.scratch_slot(i).has_data) {
        if (MenuItem((slot_name + " (Load)").c_str())) {
          status_ = LoadTile16FromScratchSpace(i);
        }
        if (MenuItem((slot_name + " (Save)").c_str())) {
          status_ = SaveTile16ToScratchSpace(i);
        }
        if (MenuItem((slot_name + " (Clear)").c_str())) {
          status_ = ClearScratchSpace(i);
        }
      } else {
        if (MenuItem((slot_name + " (Save)").c_str())) {
          status_ = SaveTile16ToScratchSpace(i);
        }
      }
      if (i < 3)
        Separator();
    }
    EndMenu();
  }
}

absl::Status Tile16Editor::UpdateTile16Edit() {
  absl::Status draw_status;

  gui::StyleVarGuard header_var_guard(
      {{ImGuiStyleVar_FramePadding, gui::ScaledSize(8.0f, 4.0f)},
       {ImGuiStyleVar_ItemSpacing, gui::ScaledSize(8.0f, 4.0f)}});

  // Grid / Collision IDs opt-ins: adopt any canvas-menu change, then push the
  // session value to the canvases before either draws this frame.
  SyncOverlayFlagsWithCanvases();

  const int total_tiles =
      std::min(zelda3::ComputeTile16Count(session_.tile16_blockset()),
               session_.editable_tile16_count());
  HandleTile16NavigationShortcuts(total_tiles);

  draw_status.Update(
      DrawCompactActionStatusRow(&show_debug_info_, &show_advanced_controls_));

  ImGui::Separator();

  const float layout_width = ImGui::GetContentRegionAvail().x;
  const bool compact_layout = layout_width < gui::ScaledPx(900.0f);
  const int layout_columns = compact_layout ? 1 : 2;

  if (ImGui::BeginTable(
          "##Tile16EditLayout", layout_columns,
          ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp)) {
    if (compact_layout) {
      ImGui::TableSetupColumn("Tile16 Workbench",
                              ImGuiTableColumnFlags_WidthStretch, 1.0f);
    } else {
      ImGui::TableSetupColumn("Tile8 Source",
                              ImGuiTableColumnFlags_WidthStretch, 0.58f);
      ImGui::TableSetupColumn("Editor", ImGuiTableColumnFlags_WidthStretch,
                              0.42f);
    }

    if (compact_layout) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::BeginGroup();
      draw_status.Update(DrawTile16EditorWorkbenchColumn(
          show_debug_info_, show_advanced_controls_, [this]() {
            gui::LayoutHelpers::SectionHeader(tr("Tile8 Source"));
            return DrawTile8SourcePanel(gui::ScaledPx(320.0f));
          }));
      ImGui::EndGroup();
    } else {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::BeginGroup();
      gui::LayoutHelpers::SectionHeader(tr("Tile8 Source"));
      draw_status.Update(DrawTile8SourcePanel(0.0f));
      ImGui::EndGroup();

      ImGui::TableNextColumn();
      ImGui::BeginGroup();
      draw_status.Update(DrawTile16EditorWorkbenchColumn(
          show_debug_info_, show_advanced_controls_));
      ImGui::EndGroup();
    }

    ImGui::EndTable();
  }

  ImGui::Separator();
  DrawTile16Metadata();
  DrawPaletteSettings();

  return draw_status;
}

absl::Status Tile16Editor::DrawTile16NavigationHeader(int total_tiles) {
  gui::StyleVarGuard nav_spacing_guard(ImGuiStyleVar_ItemSpacing,
                                       gui::ScaledSize(4.0f, 4.0f));
  const Tile16UsageSnapshot* snapshot =
      services_.usage_snapshot ? &services_.usage_snapshot() : nullptr;
  const Tile16UsageFilter filter = usage_filter();
  const bool filtered_stepping = filter != Tile16UsageFilter::kAll &&
                                 snapshot != nullptr && snapshot->ready();

  const bool candidates = filter == Tile16UsageFilter::kAbyssCandidates;
  const char* next_label =
      candidates ? tr("Next candidate") : tr("Next unplaced");
  const float pick_width =
      ImGui::CalcTextSize(next_label).x + 2 * ImGui::GetStyle().FramePadding.x;
  const float filter_width = ImGui::GetContentRegionAvail().x - pick_width -
                             ImGui::GetStyle().ItemSpacing.x;
  const bool same_line = filter_width >= 3 * ImGui::GetFrameHeight();
  ImGui::SetNextItemWidth(same_line ? filter_width : -1.0f);
  if (auto choice =
          DrawTile16UsagePicker("##Tile16WorkbenchFilter",
                                "tile16_workbench_filter", snapshot, filter)) {
    SetUsageFilter(*choice);
    if (*choice != Tile16UsageFilter::kAll && snapshot && snapshot->ready() &&
        !Tile16MatchesUsageFilter(*snapshot, *choice,
                                  session_.current_tile16())) {
      (void)StepFilteredTile16(1);
    }
  }

  const auto switch_tile = [&](int target) {
    if (services_.select_tile) {
      (void)services_.select_tile(target);
    } else {
      RequestTileSwitch(target);
    }
    session_.set_scroll_to_current(true);
  };

  const std::optional<int> next_unused =
      snapshot != nullptr && snapshot->ready()
          ? (candidates
                 ? FindNextMatchingTile16(*snapshot, filter,
                                          session_.current_tile16(), 1)
                 : FindNextUnusedTile16(*snapshot, session_.current_tile16()))
          : std::nullopt;
  if (same_line)
    ImGui::SameLine();
  {
    gui::DisabledScope unused_disabled(!next_unused.has_value());
    const gui::ButtonColorSet pick_colors = gui::GetPrimaryButtonColors();
    gui::StyleColorGuard pick_unused_colors(
        {{ImGuiCol_Button, pick_colors.button},
         {ImGuiCol_ButtonHovered, pick_colors.hovered},
         {ImGuiCol_ButtonActive, pick_colors.active}});
    if (ImGui::Button(next_label)) {
      status_ = SelectNextUnusedTile16();
      session_.set_scroll_to_current(true);
    }
  }
  gui::AutoRegisterLastItem("button", "tile16_pick_next_unused");
  if (candidates) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip("%s", next_unused ? tr("Review next candidate (N)")
                                          : tr("No Abyss candidates found."));
  } else if (!next_unused.has_value()) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "%s", snapshot == nullptr || !snapshot->ready()
                    ? tr("Usage index is not ready.")
                    : tr("No eligible Tile16. Check map and ASM coverage."));
    }
  } else if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Inspect Tile16 (0x%03X) · %d unplaced (N)"),
                      *next_unused, snapshot->unused_count);
  }

  // Row 2: Direct Tile ID jump + sequential/filtered prev & next + page status.
  ImGui::SetNextItemWidth(std::max(gui::ScaledPx(74.0f),
                                   ImGui::CalcTextSize("0x3FF").x +
                                       ImGui::GetStyle().FramePadding.x * 2.0f +
                                       gui::ScaledPx(8.0f)));
  if (ImGui::InputInt("##JumpToTile", session_.mutable_jump_to_tile_id(), 0,
                      0)) {
    *session_.mutable_jump_to_tile_id() =
        std::clamp(session_.jump_to_tile_id(), 0, total_tiles - 1);
    if (session_.jump_to_tile_id() != session_.current_tile16()) {
      if (services_.select_tile) {
        (void)services_.select_tile(session_.jump_to_tile_id());
      } else {
        RequestTileSwitch(session_.jump_to_tile_id());
      }
      session_.set_scroll_to_current(true);
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Tile ID (0x000-0x%03X) - navigates as you type"),
                      std::max(0, total_tiles - 1));
  }

  const int total_pages = (total_tiles + Tile16EditSession::kTilesPerPage - 1) /
                          Tile16EditSession::kTilesPerPage;
  session_.set_current_page(session_.current_tile16() /
                            Tile16EditSession::kTilesPerPage);

  ImGui::SameLine();
  if (ImGui::Button("<<##Tile16First")) {
    switch_tile(0);
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(tr("First tile (0x000)"));

  ImGui::SameLine();
  if (ImGui::Button("<##Tile16Prev")) {
    if (filtered_stepping) {
      status_ = StepFilteredTile16(-1);
      session_.set_scroll_to_current(true);
    } else {
      int new_tile = std::max(
          0, session_.current_tile16() - Tile16EditSession::kTilesPerPage);
      switch_tile(new_tile);
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", filtered_stepping ? tr("Previous matching Tile16")
                                              : tr("Previous page (PageUp)"));
  }

  ImGui::SameLine();
  if (filtered_stepping) {
    ImGui::TextDisabled(tr("%d match"),
                        CountMatchingTile16Slots(*snapshot, filter));
  } else {
    ImGui::TextDisabled(tr("P%d/%d"), session_.current_page() + 1, total_pages);
  }

  ImGui::SameLine();
  if (ImGui::Button(">##Tile16Next")) {
    if (filtered_stepping) {
      status_ = StepFilteredTile16(1);
      session_.set_scroll_to_current(true);
    } else {
      int new_tile =
          std::min(total_tiles - 1, session_.current_tile16() +
                                        Tile16EditSession::kTilesPerPage);
      switch_tile(new_tile);
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", filtered_stepping ? tr("Next matching Tile16")
                                              : tr("Next page (PageDown)"));
  }

  ImGui::SameLine();
  if (ImGui::Button(">>##Tile16Last")) {
    switch_tile(total_tiles - 1);
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(tr("Last tile (0x%03X)"), std::max(0, total_tiles - 1));

  return absl::OkStatus();
}

// Paging keys run every frame, whether or not the More popup is open.
void Tile16Editor::HandleTile16NavigationShortcuts(int total_tiles) {
  const auto switch_tile = [&](int target) {
    if (services_.select_tile) {
      (void)services_.select_tile(target);
    } else {
      RequestTileSwitch(target);
    }
    session_.set_scroll_to_current(true);
  };

  if (gui::EditorKeyGuard::CanProcessShortcuts()) {
    if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) {
      int new_tile = std::max(
          0, session_.current_tile16() - Tile16EditSession::kTilesPerPage);
      switch_tile(new_tile);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) {
      int new_tile =
          std::min(total_tiles - 1, session_.current_tile16() +
                                        Tile16EditSession::kTilesPerPage);
      switch_tile(new_tile);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Home)) {
      switch_tile(0);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_End)) {
      switch_tile(total_tiles - 1);
    }

    if (!gui::EditorKeyGuard::IsModifierHeld()) {
      if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) &&
          session_.current_tile16() > 0) {
        switch_tile(session_.current_tile16() - 1);
      }
      if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) &&
          session_.current_tile16() < total_tiles - 1) {
        switch_tile(session_.current_tile16() + 1);
      }
      if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) &&
          session_.current_tile16() >= Tile16EditSession::kTilesPerRow) {
        switch_tile(session_.current_tile16() -
                    Tile16EditSession::kTilesPerRow);
      }
      if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) &&
          session_.current_tile16() + Tile16EditSession::kTilesPerRow <
              total_tiles) {
        switch_tile(session_.current_tile16() +
                    Tile16EditSession::kTilesPerRow);
      }
    }
  }
}

absl::Status Tile16Editor::DrawTile16EditorWorkbenchColumn(
    bool show_debug_info, bool show_advanced_controls,
    const std::function<absl::Status()>& draw_after_tile) {
  absl::Status draw_status;
  // Large editable tile: whole-pixel scale chosen from the width available so
  // the flip controls still fit beside it. The four-tile stamp covers a 2x2
  // Tile16 footprint, so it gets a smaller scale for the same screen space.
  const bool stamp4 = session_.tile8_stamp_size() == 4;
  const float tile_px = stamp4 ? 32.0f : 16.0f;
  const float side_controls_width = stamp4 ? 0.0f : gui::ScaledPx(150.0f);
  const float frame_pad = gui::ScaledPx(26.0f);
  const float max_scale = stamp4 ? 6.0f : 12.0f;
  const float display_scale =
      std::clamp(std::floor((ImGui::GetContentRegionAvail().x -
                             side_controls_width - frame_pad) /
                            tile_px),
                 4.0f, max_scale);
  const float preview_size = tile_px * display_scale;
  if (ImGui::BeginChild(
          "##Tile16FixedCanvas",
          ImVec2(preview_size + frame_pad, preview_size + frame_pad),
          ImGuiChildFlags_Borders,
          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
    // Configure canvas frame options for tile16 editor
    gui::CanvasFrameOptions tile16_edit_frame_opts;
    tile16_edit_frame_opts.canvas_size = ImVec2(preview_size, preview_size);
    tile16_edit_frame_opts.draw_grid = session_.show_tile_grid();
    // Off until the user opts in; the canvas's own enable_grid follows the
    // same session flag (SyncOverlayFlagsWithCanvases).
    tile16_edit_frame_opts.grid_step =
        kTile8Size * display_scale;  // One 8x8 source tile per cell.
    tile16_edit_frame_opts.draw_context_menu = false;
    tile16_edit_frame_opts.draw_overlay = true;
    tile16_edit_frame_opts.render_popups = false;
    tile16_edit_frame_opts.use_child_window = false;

    auto tile16_edit_rt =
        gui::BeginCanvas(tile16_edit_canvas_, tile16_edit_frame_opts);

    // Draw current tile16 bitmap with dynamic zoom
    if (session_.current_tile16_bmp().is_active()) {
      tile16_edit_canvas_.DrawBitmap(session_.current_tile16_bmp(), 0, 0,
                                     display_scale);
    }

    // Handle tile8 painting with improved hover preview
    if (session_.current_tile8() >= 0 &&
        session_.current_tile8() <
            static_cast<int>(
                session_.mutable_current_gfx_individual().size())) {
      // Create a display tile that shows the current palette selection
      if (!session_.mutable_tile8_preview_bitmap().is_active()) {
        session_.mutable_tile8_preview_bitmap().Create(
            8, 8, 8, std::vector<uint8_t>(kTile8PixelCount, 0));
      }

      // Get the original pixel data (already has sheet offsets from
      // ProcessGraphicsBuffer)
      auto& preview_data =
          session_.mutable_tile8_preview_bitmap().mutable_data();
      std::copy(
          session_.mutable_current_gfx_individual()[session_.current_tile8()]
              .begin(),
          session_.mutable_current_gfx_individual()[session_.current_tile8()]
              .end(),
          preview_data.begin());

      // Apply the correct sheet-aware palette slice for the preview
      const gfx::SnesPalette* display_palette = nullptr;
      if (session_.overworld_palette().size() >= 256) {
        display_palette = &session_.overworld_palette();
      } else if (session_.palette().size() >= 256) {
        display_palette = &session_.palette();
      } else {
        display_palette = session_.current_gfx_bmp()
                              ? &session_.current_gfx_bmp()->palette()
                              : &session_.palette();
      }

      if (display_palette && !display_palette->empty()) {
        session_.mutable_tile8_preview_bitmap().SetPalette(
            CreateRemappedPaletteForViewing(*display_palette,
                                            session_.current_palette()));
      }

      // Apply flips if needed
      if (session_.x_flip() || session_.y_flip()) {
        auto& data = session_.mutable_tile8_preview_bitmap().mutable_data();

        if (session_.x_flip()) {
          for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 4; ++x) {
              std::swap(data[y * 8 + x], data[y * 8 + (7 - x)]);
            }
          }
        }

        if (session_.y_flip()) {
          for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 8; ++x) {
              std::swap(data[y * 8 + x], data[(7 - y) * 8 + x]);
            }
          }
        }
      }

      // Push pixel changes to the existing surface before queuing texture work
      session_.mutable_tile8_preview_bitmap().UpdateSurfacePixels();

      // Queue texture creation/update on the persistent preview bitmap to
      // avoid dangling stack pointers in the arena queue
      const auto preview_command =
          session_.mutable_tile8_preview_bitmap().texture()
              ? gfx::Arena::TextureCommandType::UPDATE
              : gfx::Arena::TextureCommandType::CREATE;
      gfx::Arena::Get().QueueTextureCommand(
          preview_command, &session_.mutable_tile8_preview_bitmap());

      // Preview the same mutations the click will publish. Pick/Usage modes
      // must keep the actual tile visible rather than cover it with a brush.
      if (show_stamp_hover_preview_ && tile16_edit_rt.hovered &&
          session_.edit_mode() == Tile16EditMode::kPaint) {
        const ImVec2 origin = tile16_edit_canvas_.zero_point();
        const auto mouse = ImGui::GetIO().MousePos;
        const auto preview_status =
            session_.BuildStampPreview({(mouse.x - origin.x) / display_scale,
                                        (mouse.y - origin.y) / display_scale},
                                       &stamp_preview_bitmap_);
        draw_status.Update(preview_status);
        if (preview_status.ok()) {
          gfx::Arena::Get().QueueTextureCommand(
              stamp_preview_bitmap_.texture()
                  ? gfx::Arena::TextureCommandType::UPDATE
                  : gfx::Arena::TextureCommandType::CREATE,
              &stamp_preview_bitmap_);
          tile16_edit_canvas_.DrawBitmap(stamp_preview_bitmap_, 0, 0,
                                         display_scale);
        }
      }

      const bool left_clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
      const bool right_clicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);

      if (left_clicked || right_clicked) {
        const ImGuiIO& io = ImGui::GetIO();
        ImVec2 canvas_pos = tile16_edit_canvas_.zero_point();
        ImVec2 mouse_pos =
            ImVec2(io.MousePos.x - canvas_pos.x, io.MousePos.y - canvas_pos.y);

        // The hover tile painter and bitmap share a 0,0 origin, matching
        // ZScream/HMagic's direct preview hit-test behavior.
        const ImVec2 tile_position =
            ImVec2(mouse_pos.x / display_scale, mouse_pos.y / display_scale);
        int tile_x = static_cast<int>(tile_position.x);
        int tile_y = static_cast<int>(tile_position.y);

        // Clamp to valid range (0-15 for 16x16 tile)
        tile_x = std::max(0, std::min(15, tile_x));
        tile_y = std::max(0, std::min(15, tile_y));

        util::logf(
            "Tile16 canvas click: (%.2f, %.2f) -> Tile16: (%d, %d), mode=%s",
            mouse_pos.x, mouse_pos.y, tile_x, tile_y,
            EditModeLabel(session_.edit_mode()));

        draw_status.Update(HandleTile16CanvasClick(
            ImVec2(tile_x, tile_y), left_clicked, right_clicked));
      }
    }

    if (ImGui::BeginDragDropTarget()) {
      const ImGuiIO& io = ImGui::GetIO();
      const ImVec2 canvas_pos = tile16_edit_canvas_.zero_point();
      const ImVec2 mouse_pos(io.MousePos.x - canvas_pos.x,
                             io.MousePos.y - canvas_pos.y);
      const ImVec2 tile_position =
          ImVec2(mouse_pos.x / display_scale, mouse_pos.y / display_scale);
      const int tile_x = std::clamp(static_cast<int>(tile_position.x), 0, 15);
      const int tile_y = std::clamp(static_cast<int>(tile_position.y), 0, 15);
      const int hovered_quad = (tile_x >= 8 ? 1 : 0) + (tile_y >= 8 ? 2 : 0);

      if (const ImGuiPayload* peek = ImGui::GetDragDropPayload();
          peek != nullptr && peek->IsDataType(gui::kDragPayloadGfxSubset) &&
          peek->DataSize == sizeof(gui::GfxSubsetDragPayload) &&
          tile16_edit_rt.draw_list != nullptr) {
        const auto* preview =
            static_cast<const gui::GfxSubsetDragPayload*>(peek->Data);
        const float q_px = kTile8Size * display_scale;
        if (preview->width == 16 && preview->height == 16) {
          tile16_edit_rt.draw_list->AddRect(
              canvas_pos,
              ImVec2(canvas_pos.x + q_px * 2.0f, canvas_pos.y + q_px * 2.0f),
              ImGui::GetColorU32(gui::GetAccentColor()), 0.0f, 2.0f,
              ImDrawFlags_None);
        } else if (preview->width == 8 && preview->height == 8) {
          const ImVec2 q_min(canvas_pos.x + (hovered_quad % 2) * q_px,
                             canvas_pos.y + (hovered_quad / 2) * q_px);
          tile16_edit_rt.draw_list->AddRect(
              q_min, ImVec2(q_min.x + q_px, q_min.y + q_px),
              ImGui::GetColorU32(gui::GetAccentColor()), 0.0f, 2.0f,
              ImDrawFlags_None);
        }
      }

      if (gui::GfxSubsetDragPayload subset; gui::AcceptGfxSubsetDrop(&subset)) {
        (void)ApplyGfxSubsetDrop(hovered_quad, subset);
      }
      ImGui::EndDragDropTarget();
    }

    gui::EndCanvas(tile16_edit_canvas_, tile16_edit_rt, tile16_edit_frame_opts);
  }
  ImGui::EndChild();

  // Put quick Tile16 transforms and Tile8 brush flags beside the preview canvas
  // instead of leaving dead horizontal space on the right.
  if (session_.tile8_stamp_size() != 4) {
    ImGui::SameLine();
    ImGui::BeginGroup();
    if (ImGui::SmallButton("H##FlipTile16H")) {
      draw_status.Update(FlipTile16Horizontal());
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Flip Tile16 Horizontal (H)"));
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("V##FlipTile16V")) {
      draw_status.Update(FlipTile16Vertical());
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Flip Tile16 Vertical (V)"));
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("R##RotateTile16")) {
      draw_status.Update(RotateTile16());
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Rotate Tile16 90 deg (R)"));
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Fill##FillTile16"))) {
      if (session_.current_tile8() >= 0 &&
          session_.current_tile8() <
              static_cast<int>(
                  session_.mutable_current_gfx_individual().size())) {
        draw_status.Update(FillTile16WithTile8(session_.current_tile8()));
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Fill all 4 quadrants with current Tile8 (F)"));
    }

    ImGui::TextDisabled("%s", tr("Brush"));
    Checkbox(tr("X Flip"), session_.mutable_x_flip());
    SameLine();
    Checkbox(tr("Y Flip"), session_.mutable_y_flip());
    Checkbox(tr("Priority"), session_.mutable_priority_tile());
    ImGui::EndGroup();
  }

  if (!drop_feedback_.empty()) {
    gui::StyleColorGuard feedback_col(
        ImGuiCol_Text, drop_feedback_is_error_ ? gui::GetErrorColor()
                                               : gui::GetSuccessColor());
    ImGui::TextWrapped("%s", drop_feedback_.c_str());
  }

  draw_status.Update(DrawPrimaryActionControls());

  // Keep quadrant selection and palette visible above the scrolling source.
  draw_status.Update(DrawBrushAndTilePaletteControls(show_debug_info));
  if (draw_after_tile) {
    Separator();
    draw_status.Update(draw_after_tile());
  }

  Separator();

  // === Compact Controls Section ===

  // Tile8 info, preview, and 1-click jump to native sheet editing
  if (session_.current_tile8() >= 0 &&
      session_.current_tile8() <
          static_cast<int>(session_.mutable_current_gfx_individual().size())) {
    Text(tr("Tile8: %02X"), session_.current_tile8());
    SameLine();
    auto* tile8_texture = session_.mutable_tile8_preview_bitmap().texture();
    if (tile8_texture) {
      ImGui::Image((ImTextureID)(intptr_t)tile8_texture,
                   gui::ScaledSize(24.0f, 24.0f));
    }

    Tile8SheetSource described;
    if (services_.describe_tile8) {
      described = services_.describe_tile8(session_.current_tile8());
    }
    const int sheet_idx = GetSheetIndexForTile8(session_.current_tile8());
    const uint16_t resolved_sheet = GetSlotSheetId(sheet_idx);
    ImGui::SameLine();
    if (described.is_4bpp_preview && services_.open_tile8_sheet) {
      if (ImGui::SmallButton(
              ICON_MD_EDIT " [4BPP · 0-15 · Project Preview]##EditPreviewT8")) {
        draw_status.Update(
            services_.open_tile8_sheet(session_.current_tile8()));
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "%s", tr("Edit this 4bpp project preview tile in Graphics Editor"));
      }
    } else if (sheet_idx >= 0 && sheet_idx < 8 &&
               resolved_sheet < zelda3::kNumGfxSheets) {
      const bool high_half =
          sheet_idx == 0 || sheet_idx == 3 || sheet_idx == 4 || sheet_idx == 5;
      if (services_.open_tile8_sheet) {
        const std::string sheet_btn = absl::StrFormat(
            "%s [3BPP · 0-7 %s · Sheet $%02X]##EditCurrentTile8Sheet",
            ICON_MD_EDIT, high_half ? "Hi" : "Lo", resolved_sheet);
        if (ImGui::SmallButton(sheet_btn.c_str())) {
          draw_status.Update(
              services_.open_tile8_sheet(session_.current_tile8()));
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              tr("Edit Sheet $%02X (slot %d) in Graphics Editor with live map "
                 "palette & preview"),
              resolved_sheet, sheet_idx);
        }
      } else {
        ImGui::TextDisabled("[3BPP · 0-7 %s · Sheet $%02X]",
                            high_half ? "Hi" : "Lo", resolved_sheet);
      }
    } else {
      ImGui::TextDisabled(tr("G%d"), sheet_idx);
    }
  }

  if (session_.tile8_stamp_size() == 4) {
    Checkbox(tr("X Flip"), session_.mutable_x_flip());
    SameLine();
    Checkbox(tr("Y Flip"), session_.mutable_y_flip());
    SameLine();
    Checkbox(tr("Priority"), session_.mutable_priority_tile());
  }

  Text(tr("Stamp:"));
  SameLine();
  if (ImGui::RadioButton(tr("1x"), session_.tile8_stamp_size() == 1)) {
    session_.set_tile8_stamp_size(1);
  }
  SameLine();
  if (ImGui::RadioButton(tr("2x"), session_.tile8_stamp_size() == 2)) {
    session_.set_tile8_stamp_size(2);
  }
  SameLine();
  if (ImGui::RadioButton(tr("4x"), session_.tile8_stamp_size() == 4)) {
    session_.set_tile8_stamp_size(4);
  }
  if (gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_tooltips_,
                                                      ImGui::GetIO().KeyAlt)) {
    HOVER_HINT(
        "1x: paint one quadrant\n2x: fill current tile16 from a 2x2 tile8 "
        "block\n4x: stamp a 2x2 tile16 patch from a 4x4 tile8 block");
  }

  Text(tr("Mode:"));
  SameLine();
  if (ImGui::RadioButton(tr("Paint (P)"),
                         session_.edit_mode() == Tile16EditMode::kPaint)) {
    session_.set_edit_mode(Tile16EditMode::kPaint);
  }
  SameLine();
  if (ImGui::RadioButton(tr("Pick (I)"),
                         session_.edit_mode() == Tile16EditMode::kPick)) {
    session_.set_edit_mode(Tile16EditMode::kPick);
  }
  SameLine();
  if (ImGui::RadioButton(tr("Usage (U)"),
                         session_.edit_mode() == Tile16EditMode::kUsageProbe)) {
    session_.set_edit_mode(Tile16EditMode::kUsageProbe);
    *session_.mutable_highlight_tile8_usage() = true;
  }
  if (gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_tooltips_,
                                                      ImGui::GetIO().KeyAlt)) {
    HOVER_HINT(
        "Paint: left-click places Tile8 into Tile16.\n"
        "Pick: left-click samples Tile8 from Tile16.\n"
        "Usage: keeps usage overlay visible and samples on click.\n"
        "Right-click a quadrant to sample it or a blockset tile to copy it.");
  }

  if (session_.edit_mode() == Tile16EditMode::kUsageProbe ||
      session_.highlight_tile8_usage()) {
    if (ImGui::CollapsingHeader(tr("Usage Navigator"),
                                ImGuiTreeNodeFlags_DefaultOpen)) {
      const float nav_height = 220.0f;
      if (BeginChild("##UsageBlocksetNav", ImVec2(0, nav_height),
                     ImGuiChildFlags_Borders,
                     ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
        if (blockset_selector_.GetSelectedTileID() !=
            session_.current_tile16()) {
          blockset_selector_.SetSelectedTile(session_.current_tile16());
        }
        gui::CanvasFrameOptions opts;
        // The selector draws its own cell grid; a second canvas grid here
        // would double it and ignore the Grid opt-in.
        opts.draw_grid = false;
        opts.draw_context_menu = false;
        opts.render_popups = false;
        opts.grid_step = 32.0f;
        opts.draw_overlay = true;
        opts.use_child_window = false;
        auto rt = gui::BeginCanvas(blockset_canvas_, opts);
        if (session_.tile16_blockset_bmp() != nullptr) {
          auto result = blockset_selector_.Render(
              *session_.tile16_blockset_bmp(),
              session_.tile16_blockset_bmp()->is_active());
          if (result.tile_right_clicked) {
            draw_status.Update(CopyTile16ToClipboard(result.selected_tile));
          }
          if (result.selection_changed || result.tile_clicked) {
            if (services_.select_tile) {
              draw_status.Update(services_.select_tile(result.selected_tile));
            } else {
              RequestTileSwitch(result.selected_tile);
            }
          }
        }
        DrawTile8UsageOverlay();
        gui::EndCanvas(blockset_canvas_, rt, opts);
      }
      EndChild();
    }
  }

  Separator();

  // Advanced controls (collapsible)
  if (show_advanced_controls) {
    Separator();
    Text(tr("Advanced:"));

    if (Button(tr("Palette Settings"), ImVec2(-1, 0))) {
      *session_.mutable_show_palette_settings() =
          !session_.show_palette_settings();
    }

    if (Button(tr("Analyze Data"), ImVec2(-1, 0))) {
      AnalyzeTile8SourceData();
    }
    HOVER_HINT("Analyze tile8 source data format and palette state");

    if (Button(tr("Manual Edit"), ImVec2(-1, 0))) {
      ImGui::OpenPopup("ManualTile8Editor");
    }

    if (Button(tr("Refresh Blockset"), ImVec2(-1, 0))) {
      draw_status.Update(RefreshTile16Blockset());
    }

    // Scratch space in compact form
    Text(tr("Scratch:"));
    DrawScratchSpace();

    // Manual tile8 editor popup
    DrawManualTile8Inputs();
  }

  // Compact debug information panel
  if (show_debug_info) {
    Separator();
    Text(tr("Debug:"));
    ImGui::TextDisabled(tr("T16:%02X T8:%d Pal:%d"), session_.current_tile16(),
                        session_.current_tile8(), session_.current_palette());

    if (session_.current_tile8() >= 0) {
      int sheet_index = GetSheetIndexForTile8(session_.current_tile8());
      int actual_slot =
          GetActualPaletteSlot(session_.current_palette(), sheet_index);
      ImGui::TextDisabled(tr("Sheet:%d Slot:%d"), sheet_index, actual_slot);
    }

    // Compact palette mapping table
    if (ImGui::CollapsingHeader(tr("Palette Map"),
                                ImGuiTreeNodeFlags_DefaultOpen)) {
      ImGui::BeginChild("##PaletteMappingScroll",
                        ImVec2(0, gui::ScaledPx(120.0f)),
                        ImGuiChildFlags_Borders);
      if (ImGui::BeginTable("##PalMap", 2,
                            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("Btn", ImGuiTableColumnFlags_WidthFixed,
                                gui::ScaledPx(30.0f));
        ImGui::TableSetupColumn("CGRAM", ImGuiTableColumnFlags_WidthFixed,
                                gui::ScaledPx(70.0f));
        ImGui::TableHeadersRow();

        for (int i = 0; i < 8; ++i) {
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::Text("%d", i);
          ImGui::TableNextColumn();
          ImGui::Text(tr("0x%02X"), GetActualPaletteSlot(i, 0));
        }
        ImGui::EndTable();
      }
      ImGui::EndChild();
    }

    // Color preview - compact
    if (ImGui::CollapsingHeader(tr("Colors"))) {
      if (session_.overworld_palette().size() >= 256) {
        int actual_slot = GetActualPaletteSlotForCurrentTile16();
        ImGui::Text(tr("Slot %d:"), actual_slot);

        for (int i = 0; i < 16 && (actual_slot + i) <
                                      static_cast<int>(
                                          session_.overworld_palette().size());
             ++i) {
          int color_index = actual_slot + i;
          auto color = session_.overworld_palette()[color_index];
          ImVec4 display_color = color.rgb();

          ImGui::ColorButton(absl::StrFormat("##c%d", i).c_str(), display_color,
                             ImGuiColorEditFlags_NoTooltip,
                             gui::ScaledSize(20.0f, 20.0f));
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(tr("%d:0x%04X"), color_index, color.snes());
          }

          if ((i + 1) % 4 != 0)
            ImGui::SameLine();
        }
      }
    }
  }

  return draw_status;
}

absl::Status Tile16Editor::DrawCompactActionStatusRow(
    bool* show_debug_info, bool* show_advanced_controls) {
  absl::Status action_status = absl::OkStatus();
  const Tile16UsageSnapshot* snapshot =
      services_.usage_snapshot ? &services_.usage_snapshot() : nullptr;
  const bool usage_ready = snapshot != nullptr && snapshot->ready();
  const int tile_id = session_.current_tile16();
  const std::optional<int> next_free_safe =
      usage_ready ? FindFirstUnusedTile16(*snapshot, tile_id) : std::nullopt;

  // Line 1: the one place the Tile16 ID is shown, plus its scope.
  {
    gui::ScopedTabularFont tabular_font;
    ImGui::Text(tr("Tile16 0x%03X"), tile_id);
  }
  ImGui::SameLine();
  if (const auto page_map = session_.ActivePageOverrideMapId();
      page_map.has_value()) {
    gui::ThemedTextF(gui::SemanticColor::Primary, "[Map $%02X Override]",
                     *page_map);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Edits update this Tile16 override on map $%02X only.\n"
          "Global Tile16 definitions on other maps remain unchanged.",
          *page_map);
    }
  } else {
    ImGui::TextDisabled("[Global]");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Edits update every map placement of this global Tile16.");
    }
  }
  if (session_.has_pending_changes()) {
    ImGui::SameLine();
    gui::ThemedText("· Modified", gui::SemanticColor::Warning);
  }
  if (!last_history_message_.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("· %s", last_history_message_.c_str());
  }

  // Line 2: shared-use safety stays visible (bank, pins, overlay/ASM refs and
  // how many maps an edit reaches); it is never folded into More.
  {
    gui::ScopedTabularFont tabular_font;
    const std::string bank_badge = services_.active_bank_label
                                       ? services_.active_bank_label()
                                       : std::string("Shared W0");
    ImGui::TextDisabled("%s ·", bank_badge.c_str());
    ImGui::SameLine();
    if (usage_ready) {
      const auto cls = ClassifyTile16Slot(*snapshot, tile_id);
      const bool is_protected = snapshot->protected_ids.contains(tile_id);
      const int dup_size =
          (tile_id >= 0 &&
           tile_id < static_cast<int>(snapshot->duplicate_group_sizes.size()))
              ? snapshot->duplicate_group_sizes[tile_id]
              : 0;
      // Map counts say nothing about pending copies or formation ownership.
      // New checks allocation separately, against the live document.
      if (cls.map_uses == 0) {
        ImGui::TextDisabled("%s", tr("Unplaced"));
      } else {
        const auto maps = services_.maps_using_current
                              ? services_.maps_using_current()
                              : std::vector<std::pair<int, int>>{};
        const int map_count = static_cast<int>(maps.size());
        gui::ThemedTextF(map_count > 1 ? gui::SemanticColor::Warning
                                       : gui::SemanticColor::Info,
                         tr("%d map%s (%d uses)"), map_count,
                         map_count == 1 ? "" : "s", cls.map_uses);
        if (ImGui::IsItemHovered() && !maps.empty()) {
          std::string tip =
              absl::StrFormat("Editing 0x%03X in %s affects %d map(s):\n",
                              tile_id, bank_badge, map_count);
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
          ImGui::SetTooltip("%s", tip.c_str());
        }
      }
      if (is_protected) {
        ImGui::SameLine();
        gui::ThemedTextF(gui::SemanticColor::Warning, "%s",
                         tr("· Pinned/Protected"));
      }
      if (cls.asm_referenced || !snapshot->asm_data_available) {
        ImGui::SameLine();
        gui::ThemedTextF(gui::SemanticColor::Warning, "%s",
                         cls.asm_referenced ? tr("· Overlay/ASM ref")
                                            : tr("· Refs unverified"));
      }
      if (dup_size >= 2) {
        ImGui::SameLine();
        gui::ThemedTextF(gui::SemanticColor::Warning, "· Dup ×%d", dup_size);
      }
    } else {
      ImGui::TextDisabled("%s", tr("Usage pending"));
    }
  }

  // Keep the current tile as the template. A negative destination uses
  // automatic allocation; a positive ID would mean manual overwrite.
  const bool restricted_new = snapshot && snapshot->allocation_gate.restricted;
  const bool new_ready =
      next_free_safe.has_value() &&
      (restricted_new ? static_cast<bool>(services_.clone_checked)
                      : snapshot->asm_data_available);
  const bool wide_actions =
      ImGui::GetContentRegionAvail().x >= gui::ScaledPx(360.0f);
  const char* new_label = wide_actions ? tr("New Tile16") : tr("New");
  bool open_more = false;
  const bool more_active =
      *show_advanced_controls || *show_debug_info || show_hover_tooltips_;
  const std::string more_label =
      absl::StrFormat("%s%s##Tile16More", tr("More"), more_active ? "*" : "");
  ImGui::PushStyleVar(ImGuiStyleVar_CellPadding,
                      ImVec2(2.f, ImGui::GetStyle().CellPadding.y));
  if (ImGui::BeginTable("##Tile16Actions", 5,
                        ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Graphics", ImGuiTableColumnFlags_WidthStretch,
                            1.f);
    for (const char* text :
         {new_label, tr("Undo"), tr("Redo"), more_label.c_str()}) {
      const float width = ImGui::CalcTextSize(text, nullptr, true).x +
                          2 * ImGui::GetStyle().FramePadding.x + 2;
      ImGui::TableSetupColumn(text, ImGuiTableColumnFlags_WidthFixed, width);
    }
    ImGui::TableNextRow();

    ImGui::TableNextColumn();
    const std::string edit_graphics_label =
        absl::StrFormat("%s Q%d##Tile16EditGraphics",
                        wide_actions ? tr("Edit Graphics") : tr("Edit"),
                        session_.active_quadrant() + 1);
    if (ImGui::Button(edit_graphics_label.c_str(),
                      ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
      graphics_open_status_ = OpenGraphicsForActiveQuadrant();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          tr("Edit quadrant %d in Graphics Editor with live map palette & "
             "preview"),
          session_.active_quadrant() + 1);
    }

    ImGui::TableNextColumn();
    {
      gui::DisabledScope disabled(!new_ready);
      if (ImGui::Button(new_label,
                        ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
        action_status = CloneCurrentToDestination(-1);
        if (action_status.ok())
          session_.set_scroll_to_current(true);
      }
      gui::AutoRegisterLastItem("button", "tile16_new_from_current");
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (new_ready) {
          ImGui::SetTooltip(tr("Copy $%03X to a free tile and edit the copy."),
                            tile_id);
        } else if (!usage_ready ||
                   (!restricted_new && !snapshot->asm_data_available)) {
          ImGui::SetTooltip(
              "%s", tr("Waiting for tile usage and overlay references."));
        } else {
          const std::string reason = Tile16AllocationGateText(*snapshot);
          ImGui::SetTooltip("%s", reason.empty()
                                      ? tr("No verified free tile available.")
                                      : reason.c_str());
        }
      }
    }

    ImGui::TableNextColumn();
    {
      const bool can_undo = session_.CanUndo();
      const std::string undo_step = session_.UndoDescription();
      gui::DisabledScope undo_disabled(!can_undo);
      if (ImGui::Button(tr("Undo"),
                        ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
        action_status = Undo();
      }
      if (can_undo && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Undo: %s", undo_step.c_str());
      }
    }

    ImGui::TableNextColumn();
    {
      const bool can_redo = session_.CanRedo();
      const std::string redo_step = session_.RedoDescription();
      gui::DisabledScope redo_disabled(!can_redo);
      if (ImGui::Button(tr("Redo"),
                        ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
        action_status = Redo();
      }
      if (can_redo && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Redo: %s", redo_step.c_str());
      }
    }

    ImGui::TableNextColumn();
    open_more = ImGui::Button(more_label.c_str(),
                              ImVec2(ImGui::GetContentRegionAvail().x, 0));
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Clone, paging, hover tips, advanced and "
                                 "debug controls"));
    }
    ImGui::EndTable();
  }
  ImGui::PopStyleVar();
  // Opened outside the table so the popup shares BeginPopup's ID scope.
  if (open_more) {
    ImGui::OpenPopup("Tile16MorePopup");
  }

  // SetNextWindowSize would leak onto the next window if the popup is closed.
  if (ImGui::IsPopupOpen("Tile16MorePopup")) {
    ImGui::SetNextWindowSize(ImVec2(gui::ScaledPx(360.0f), 0.0f));
  }
  if (ImGui::BeginPopup("Tile16MorePopup")) {
    // Clone: next free slot, or an explicit destination.
    gui::LayoutHelpers::SectionHeader(tr("Clone"));
    const bool restricted = snapshot && snapshot->allocation_gate.restricted;
    if (restricted && !next_free_safe) {
      const std::string gap = Tile16AllocationGateText(*snapshot);
      if (!gap.empty()) {
        ImGui::TextWrapped("W1 allocation unavailable. %s", gap.c_str());
      }
    }
    {
      gui::DisabledScope clone_disabled(!next_free_safe.has_value());
      if (ImGui::Button(ICON_MD_CONTENT_COPY
                        " Clone to next free##Tile16More")) {
        action_status = CloneCurrentToDestination(-1);
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (next_free_safe.has_value()) {
          ImGui::SetTooltip(
              tr("Copy $%03X to the first available slot after checking "
                 "references and unsaved edits (Ctrl+Shift+D)."),
              tile_id);
        } else {
          ImGui::SetTooltip("%s", usage_ready
                                      ? tr("No free unpinned Tile16 slot "
                                           "available.")
                                      : tr("Usage index is not ready."));
        }
      }
    }
    gui::AutoRegisterLastItem("button", "tile16_workbench_clone_unused");
    if (ImGui::IsWindowAppearing()) {
      clone_dest_id_ = next_free_safe.value_or(restricted ? -1 : 0);
    }
    ImGui::SetNextItemWidth(gui::ScaledPx(90.0f));
    ImGui::InputInt(tr("Slot##CloneTile16"), &clone_dest_id_, 0, 0);
    ImGui::SameLine();
    if (clone_dest_id_ >= 0) {
      ImGui::TextDisabled("0x%03X", clone_dest_id_);
    } else {
      ImGui::TextDisabled("%s", tr("Enter a slot"));
    }
    ImGui::SameLine();
    {
      gui::DisabledScope no_slot(clone_dest_id_ < 0);
      if (ImGui::Button(tr("Clone to slot##CloneTile16Confirm"))) {
        action_status = CloneCurrentToDestination(clone_dest_id_);
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Copy this Tile16 onto a specific slot ID."));
    }

    // Navigation: filter, next unused, jump to ID and paging.
    gui::LayoutHelpers::SectionHeader(tr("Navigate"));
    const int total_tiles =
        std::min(zelda3::ComputeTile16Count(session_.tile16_blockset()),
                 session_.editable_tile16_count());
    action_status.Update(DrawTile16NavigationHeader(total_tiles));

    // View: hover tips and the brush hover preview.
    gui::LayoutHelpers::SectionHeader(tr("View"));
    bool tips = show_hover_tooltips_;
    if (ImGui::Checkbox(tr("Hover tips##Tile16EditorTips"), &tips)) {
      SetShowHoverTooltips(tips);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Off by default; hold Alt to peek."));
    }
    ImGui::Checkbox(tr("Brush hover preview##Tile16StampPreview"),
                    &show_stamp_hover_preview_);

    // Tools and diagnostics.
    gui::LayoutHelpers::SectionHeader(tr("Tools"));
    ImGui::Checkbox(tr("Advanced controls##Tile16AdvancedToggle"),
                    show_advanced_controls);
    ImGui::Checkbox(tr("Debug info##Tile16DebugToggle"), show_debug_info);
    if (usage_ready) {
      const auto cls = ClassifyTile16Slot(*snapshot, tile_id);
      ImGui::TextDisabled(tr("Placed %d times"), cls.map_uses);
      if (cls.slot_class == Tile16SlotClass::kUnused) {
        ImGui::TextDisabled("%s", Tile16UnusedSourceText(*snapshot).c_str());
      } else if (cls.asm_referenced) {
        ImGui::TextDisabled("%s", tr("Referenced by overlay/ASM"));
      } else if (!snapshot->asm_data_available) {
        ImGui::TextDisabled("%s", tr("Overlay/ASM references unverified"));
      }
    }
    if (!graphics_refresh_status_.ok()) {
      ImGui::TextWrapped("%s", graphics_refresh_status_.message().data());
    }
    ImGui::EndPopup();
  }
  return action_status;
}

absl::Status Tile16Editor::DrawBrushAndTilePaletteControls(
    bool show_debug_info) {
  absl::Status draw_status;
  // Palette selector - this is the paint brush palette for new placements.
  Text(tr("Brush Palette:"));
  if (show_debug_info) {
    SameLine();
    int actual_slot = GetActualPaletteSlotForCurrentTile16();
    ImGui::TextDisabled(tr("(Slot %d)"), actual_slot);
  }

  // Compact palette grid
  ImGui::BeginGroup();
  float available_width = ImGui::GetContentRegionAvail().x;
  float button_size = ComputeTile16PaletteButtonSize(available_width);
  const gui::ButtonColorSet default_button_colors{
      gui::GetThemeColor(ImGuiCol_Button),
      gui::GetThemeColor(ImGuiCol_ButtonHovered),
      gui::GetThemeColor(ImGuiCol_ButtonActive),
  };
  const gui::ButtonColorSet selected_button_colors =
      gui::GetSuccessButtonColors();

  const int columns =
      available_width >= 8 * button_size + 7 * ImGui::GetStyle().ItemSpacing.x
          ? 8
          : 4;
  for (int row = 0; row < 8 / columns; ++row) {
    for (int col = 0; col < columns; ++col) {
      if (col > 0)
        ImGui::SameLine();

      int i = row * columns + col;
      bool is_current = (session_.current_palette() == i);

      // Modern button styling with better visual hierarchy
      {
        gui::IdScope palette_btn_id(i);

        const gui::ButtonColorSet& palette_button_colors =
            is_current ? selected_button_colors : default_button_colors;
        const ImVec4 palette_button_border =
            is_current ? gui::GetSuccessColor()
                       : gui::GetThemeColor(ImGuiCol_Border);
        gui::StyleColorGuard palette_btn_colors(
            {{ImGuiCol_Button, palette_button_colors.button},
             {ImGuiCol_ButtonHovered, palette_button_colors.hovered},
             {ImGuiCol_ButtonActive, palette_button_colors.active},
             {ImGuiCol_Border, palette_button_border}});
        gui::StyleVarGuard palette_btn_border(ImGuiStyleVar_FrameBorderSize,
                                              1.0f);

        if (ImGui::Button(absl::StrFormat("%d", i).c_str(),
                          ImVec2(button_size, button_size))) {
          if (session_.current_palette() != i) {
            session_.set_current_palette(i);
            auto status = RefreshAllPalettes();
            if (!status.ok()) {
              util::logf("Failed to refresh palettes: %s",
                         status.message().data());
            } else {
              util::logf("Palette successfully changed to %d",
                         session_.current_palette());
            }
          }
        }
      }

      // Right-click menu. Applying to all quadrants rewrites the tile's
      // per-quadrant palettes, so it confirms instead of firing on RMB.
      gui::ItemContextMenu(nullptr, [&, i]() {
        std::vector<gui::MenuItemSpec> items;
        items.emplace_back("Use Palette", ICON_MD_BRUSH, [this, i]() {
          if (session_.current_palette() == i) {
            return;
          }
          session_.set_current_palette(i);
          auto status = RefreshAllPalettes();
          if (!status.ok()) {
            util::logf("Failed to refresh palettes: %s",
                       status.message().data());
          }
        });
        items.push_back(gui::MenuItemSpec::Destructive(
            "Apply to All Quadrants...", ICON_MD_FORMAT_COLOR_FILL,
            [this, i, &draw_status]() {
              session_.set_current_palette(static_cast<uint8_t>(i));
              draw_status.Update(ApplyPaletteToAll(session_.current_palette()));
            }));
        items.back().tooltip = "Sets all four quadrants to this palette.";
        items.back().separator_after = true;

        const auto& ow_palette = session_.overworld_palette();
        const int slot = GetActualPaletteSlot(i, 0);
        std::string colors;
        for (int c = slot;
             c < slot + 16 && c < static_cast<int>(ow_palette.size()); ++c) {
          colors += absl::StrFormat("%s$%04X", colors.empty() ? "" : ",",
                                    ow_palette[c].snes());
        }
        auto copy_item =
            gui::CopyToClipboardItem("Copy Palette Colors", colors);
        copy_item.enabled_condition = [has = !colors.empty()]() {
          return has;
        };
        items.push_back(std::move(copy_item));
        return items;
      });

      // Tooltip with palette info (respects Hover Tips toggle; Alt to peek)
      if (gui::TileSelectorWidget::ShouldShowHoverTooltip(
              show_hover_tooltips_, ImGui::GetIO().KeyAlt) &&
          ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        if (show_debug_info) {
          ImGui::Text(tr("Palette %d -> CGRAM 0x%02X"), i,
                      GetActualPaletteSlot(i, 0));
        } else {
          ImGui::Text(tr("Brush Palette %d"), i);
          ImGui::TextDisabled(tr("Applied to new tile8 placements"));
          ImGui::TextDisabled(tr("Right-click: palette actions"));
          ImGui::TextDisabled(tr("Quadrant metadata is shown in strip below"));
          ImGui::TextDisabled(
              tr("Hotkeys: Ctrl+1..8 palette, 1..4 quadrant focus"));
          if (is_current) {
            gui::ThemedText("Active", gui::SemanticColor::Success);
          }
        }
        ImGui::EndTooltip();
      }
    }
  }
  ImGui::EndGroup();

  if (auto* tile_data = GetCurrentTile16Data(); tile_data != nullptr) {
    session_.set_active_quadrant(std::clamp(session_.active_quadrant(), 0, 3));
    Text(tr("Quadrant Focus:"));
    SameLine();
    ImGui::TextDisabled("1-4");
    static constexpr std::array<const char*, 4> kQuadrantLabels = {"TL", "TR",
                                                                   "BL", "BR"};
    const float quadrant_button_width =
        std::max(gui::ScaledPx(58.0f), button_size + gui::ScaledPx(24.0f));
    const gui::ButtonColorSet active_quadrant_colors =
        gui::GetPrimaryButtonColors();
    for (int q = 0; q < 4; ++q) {
      if (q > 0) {
        SameLine();
      }

      const gfx::TileInfo& info = zelda3::Tile16QuadrantInfo(*tile_data, q);
      const uint8_t quadrant_palette = info.palette_;
      const bool is_active_quadrant = (session_.active_quadrant() == q);
      const bool matches_brush =
          (quadrant_palette == session_.current_palette());

      gui::IdScope quadrant_btn_id(100 + q);
      const gui::ButtonColorSet& quadrant_button_colors =
          is_active_quadrant ? active_quadrant_colors
                             : (matches_brush ? selected_button_colors
                                              : default_button_colors);
      const ImVec4 quadrant_border =
          is_active_quadrant
              ? gui::GetAccentColor()
              : (matches_brush ? gui::GetSuccessColor()
                               : gui::GetThemeColor(ImGuiCol_Border));
      gui::StyleColorGuard quadrant_btn_colors(
          {{ImGuiCol_Button, quadrant_button_colors.button},
           {ImGuiCol_ButtonHovered, quadrant_button_colors.hovered},
           {ImGuiCol_ButtonActive, quadrant_button_colors.active},
           {ImGuiCol_Border, quadrant_border}});
      gui::StyleVarGuard quadrant_btn_border(ImGuiStyleVar_FrameBorderSize,
                                             is_active_quadrant ? 2.0f : 1.0f);

      if (ImGui::Button(absl::StrFormat("%d %s:%d", q + 1, kQuadrantLabels[q],
                                        quadrant_palette)
                            .c_str(),
                        ImVec2(quadrant_button_width, 0))) {
        session_.set_active_quadrant(q);
        if (session_.current_palette() != quadrant_palette) {
          session_.set_current_palette(quadrant_palette);
          auto status = RefreshAllPalettes();
          if (!status.ok()) {
            util::logf("Failed to refresh palettes: %s",
                       status.message().data());
          }
        }
      }

      if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        session_.set_active_quadrant(q);
        draw_status.Update(
            ApplyPaletteToQuadrant(q, session_.current_palette()));
      }

      if (gui::TileSelectorWidget::ShouldShowHoverTooltip(
              show_hover_tooltips_, ImGui::GetIO().KeyAlt) &&
          ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        ImGui::Text(tr("Quadrant %s metadata"), kQuadrantLabels[q]);
        ImGui::Separator();
        ImGui::Text(tr("Tile8: %02X"), info.id_);
        ImGui::Text(tr("Palette: %d"), quadrant_palette);
        ImGui::Text(tr("Flip: H:%s V:%s"), info.horizontal_mirror_ ? "Y" : "N",
                    info.vertical_mirror_ ? "Y" : "N");
        ImGui::Text(tr("Priority: %s"), info.over_ ? "Y" : "N");
        ImGui::TextDisabled(tr("LMB: set brush palette from this quadrant"));
        ImGui::TextDisabled(
            tr("RMB: apply current brush palette to this quadrant"));
        ImGui::TextDisabled(tr("Keys 1..4: focus TL/TR/BL/BR"));
        ImGui::EndTooltip();
      }
      HandleGfxSubsetDropTarget(q);
    }

    const gfx::TileInfo& active_info =
        zelda3::Tile16QuadrantInfo(*tile_data, session_.active_quadrant());
    ImGui::TextDisabled(tr("%s · $%03X · P%d%s%s%s"),
                        kQuadrantLabels[session_.active_quadrant()],
                        active_info.id_, active_info.palette_,
                        active_info.horizontal_mirror_ ? tr(" · X flip") : "",
                        active_info.vertical_mirror_ ? tr(" · Y flip") : "",
                        active_info.over_ ? tr(" · Priority") : "");

    if (ImGui::BeginTable("##Tile16ApplyPaletteRow", 2,
                          ImGuiTableFlags_SizingStretchSame)) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      if (Button(tr("Apply to Active Quad"), ImVec2(-1, 0))) {
        draw_status.Update(ApplyPaletteToQuadrant(session_.active_quadrant(),
                                                  session_.current_palette()));
      }
      if (gui::TileSelectorWidget::ShouldShowHoverTooltip(
              show_hover_tooltips_, ImGui::GetIO().KeyAlt)) {
        HOVER_HINT(
            "Copy the Brush Palette into the selected quadrant metadata.\n"
            "Use keys 1..4 to change active quadrant quickly.");
      }
      ImGui::TableNextColumn();
      if (Button(tr("Apply to All 4"), ImVec2(-1, 0))) {
        draw_status.Update(ApplyPaletteToAll(session_.current_palette()));
      }
      if (gui::TileSelectorWidget::ShouldShowHoverTooltip(
              show_hover_tooltips_, ImGui::GetIO().KeyAlt)) {
        HOVER_HINT(
            "Copy the Brush Palette into Tile Palette metadata for all 4 "
            "quadrants.\n"
            "Tip: right-click any brush palette button above for a one-step "
            "apply.");
      }
      ImGui::EndTable();
    }
  } else {
    if (Button(tr("Apply Brush to All Quadrants"), ImVec2(-1, 0))) {
      draw_status.Update(ApplyPaletteToAll(session_.current_palette()));
    }
  }
  return draw_status;
}

absl::Status Tile16Editor::DrawTile8SourcePanel(float preferred_height) {
  absl::Status draw_status;
  // The session owns the Grid / IDs opt-ins. Adopt a change made through the
  // canvas's own context menu, but never let the canvas default overwrite the
  // session (that made collision IDs start on for every session).
  SyncOverlayFlagsWithCanvases();
  ImGui::Checkbox(tr("Grid##Tile16GridToggle"),
                  session_.mutable_show_tile_grid());
  ImGui::SameLine();
  ImGui::Checkbox(tr("IDs##Tile16CollisionIds"),
                  session_.mutable_show_tile_collision_ids());
  // Push the checkbox result before the canvas draws below.
  SyncOverlayFlagsWithCanvases();

  int source_bitmap_height = 0;
  tile8_source_canvas_.set_draggable(false);
  if (session_.current_gfx_bmp() != nullptr &&
      session_.current_gfx_bmp()->is_active()) {
    *session_.mutable_tile8_source_display_scale() =
        ComputeTile8SourceDisplayScale(ImGui::GetContentRegionAvail().x,
                                       session_.current_gfx_bmp()->width());
    source_bitmap_height = session_.current_gfx_bmp()->height();
    tile8_source_canvas_.SetCanvasSize(
        ImVec2(session_.current_gfx_bmp()->width() *
                   session_.tile8_source_display_scale(),
               session_.current_gfx_bmp()->height() *
                   session_.tile8_source_display_scale()));
    ImGui::SameLine();
    ImGui::TextDisabled(tr("%.1fx"), session_.tile8_source_display_scale());
    const int sel_slot = GetSheetIndexForTile8(session_.current_tile8());
    const uint16_t sel_sheet = GetSlotSheetId(sel_slot);
    if (sel_slot >= 0 && sel_slot < 8 && sel_sheet < zelda3::kNumGfxSheets) {
      ImGui::SameLine();
      ImGui::TextDisabled("T8 %03X · $%02X", session_.current_tile8(),
                          sel_sheet);
    }
  }

  const float panel_height = ComputeTile8SourcePanelHeight(
      ImGui::GetContentRegionAvail().y, source_bitmap_height,
      session_.tile8_source_display_scale(), preferred_height);

  if (BeginChild("##Tile8SourceScrollable", ImVec2(0, panel_height),
                 ImGuiChildFlags_Borders,
                 ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
    gui::CanvasFrameOptions tile8_frame_opts;
    // Collision IDs are custom labels drawn by Canvas::DrawGrid, so the frame
    // must reach it when IDs are on even with the grid lines off (the canvas's
    // own enable_grid, synced above, keeps the lines hidden).
    tile8_frame_opts.draw_grid =
        session_.show_tile_grid() || session_.show_tile_collision_ids();
    tile8_frame_opts.grid_step =
        8.0f * session_.tile8_source_display_scale();  // Tile8 grid
    tile8_frame_opts.draw_context_menu = false;
    tile8_frame_opts.draw_overlay = true;
    tile8_frame_opts.render_popups = false;
    tile8_frame_opts.use_child_window = false;

    auto tile8_rt = gui::BeginCanvas(tile8_source_canvas_, tile8_frame_opts);

    tile8_source_canvas_.DrawTileSelector(
        8.0F * session_.tile8_source_display_scale());

    const bool left_clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    const bool right_clicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);

    // ZScream parity: hold right-click on tile8 source to show usage overlay.
    const bool temporary_usage = ComputeTile8UsageHighlight(
        ImGui::IsItemHovered(), ImGui::IsMouseDown(ImGuiMouseButton_Right));
    *session_.mutable_highlight_tile8_usage() =
        (session_.edit_mode() == Tile16EditMode::kUsageProbe) ||
        temporary_usage;

    if (left_clicked || right_clicked) {
      draw_status.Update(HandleTile8SourceSelection(
          right_clicked, session_.tile8_source_display_scale()));
    }

    if (session_.current_gfx_bmp() != nullptr) {
      tile8_source_canvas_.DrawBitmap(*session_.current_gfx_bmp(), 2, 2,
                                      session_.tile8_source_display_scale());
      const int cols = std::max(1, session_.current_gfx_bmp()->width() / 8);
      const int selected = session_.current_tile8();
      if (selected >= 0 && tile8_rt.draw_list != nullptr) {
        const float cell = 8.0f * session_.tile8_source_display_scale();
        const ImVec2 origin = tile8_source_canvas_.zero_point();
        const ImVec2 p0(origin.x + 2.0f + (selected % cols) * cell,
                        origin.y + 2.0f + (selected / cols) * cell);
        const ImVec2 p1(p0.x + cell, p0.y + cell);
        tile8_rt.draw_list->AddRect(
            p0, p1, ImGui::GetColorU32(gui::GetAccentColor()), 0.0f, 2.0f);
      }
    }

    gui::EndCanvas(tile8_source_canvas_, tile8_rt, tile8_frame_opts);
  }
  EndChild();

  return draw_status;
}

absl::Status Tile16Editor::HandleTile8SourceSelection(bool right_clicked,
                                                      float display_scale) {
  const ImGuiIO& io = ImGui::GetIO();
  ImVec2 canvas_pos = tile8_source_canvas_.zero_point();
  ImVec2 mouse_pos =
      ImVec2(io.MousePos.x - canvas_pos.x, io.MousePos.y - canvas_pos.y);

  const int new_tile8 = ComputeTile8IndexFromCanvasMouse(
      mouse_pos.x, mouse_pos.y, session_.current_gfx_bmp()->width(),
      static_cast<int>(session_.mutable_current_gfx_individual().size()),
      display_scale);
  if (new_tile8 < 0 || new_tile8 == session_.current_tile8()) {
    return absl::OkStatus();
  }

  session_.set_current_tile8(new_tile8);
  RETURN_IF_ERROR(UpdateTile8Palette(session_.current_tile8()));
  if (right_clicked) {
    session_.set_tile8_usage_cache_dirty(true);
  }
  util::logf("Selected Tile8: %d", session_.current_tile8());

  return absl::OkStatus();
}

absl::Status Tile16Editor::DrawPrimaryActionControls() {
  // Compact single-row local tile actions (Copy | Paste | Clear).
  if (ImGui::BeginTable("##Tile16PrimaryActions", 3,
                        ImGuiTableFlags_SizingStretchSame)) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    if (Button(tr("Copy"), ImVec2(-1, 0))) {
      ImGui::EndTable();
      return CopyTile16ToClipboard(session_.current_tile16());
    }
    ImGui::TableNextColumn();
    {
      gui::DisabledScope paste_disabled(!has_tile16_clipboard());
      if (Button(tr("Paste"), ImVec2(-1, 0))) {
        ImGui::EndTable();
        return PasteTile16FromClipboard();
      }
    }
    ImGui::TableNextColumn();
    if (Button(tr("Clear"), ImVec2(-1, 0))) {
      ImGui::EndTable();
      return ClearTile16();
    }
    ImGui::EndTable();
  }

  return absl::OkStatus();
}

void Tile16Editor::DrawTile8UsageOverlay() {
  if (!session_.highlight_tile8_usage() || session_.current_tile8() < 0 ||
      session_.current_tile8() >= zelda3::kMaxTile8UsageId) {
    return;
  }

  if (session_.tile8_usage_cache_dirty()) {
    auto cache_status = session_.RebuildTile8UsageCache();
    if (!cache_status.ok()) {
      util::logf("Tile8 usage cache rebuild failed: %s",
                 cache_status.message().data());
      return;
    }
  }

  const auto& hits = session_.tile8_usage_cache()[session_.current_tile8()];
  if (hits.empty()) {
    return;
  }

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const ImVec2 canvas_pos = blockset_canvas_.zero_point();
  const float scale = blockset_canvas_.GetGlobalScale();
  const float tile16_display = 32.0f * scale;
  const float quadrant_display = 16.0f * scale;
  const int tiles_per_row =
      std::max(1, session_.tile16_blockset_bmp()->width() / kTile16Size);

  const ImU32 fill_color = TileUsageHighlightFill();
  const ImU32 edge_color = TileUsageHighlightEdge();
  for (const auto& hit : hits) {
    const int tile_x = hit.tile16_id % tiles_per_row;
    const int tile_y = hit.tile16_id / tiles_per_row;
    const int quad_x = hit.quadrant % 2;
    const int quad_y = hit.quadrant / 2;

    const ImVec2 min(
        canvas_pos.x + (tile_x * tile16_display) + (quad_x * quadrant_display),
        canvas_pos.y + (tile_y * tile16_display) + (quad_y * quadrant_display));
    const ImVec2 max(min.x + quadrant_display, min.y + quadrant_display);

    draw_list->AddRectFilled(min, max, fill_color);
    draw_list->AddRect(min, max, edge_color);
  }
}

void Tile16Editor::DrawPaletteSettings() {
  if (session_.show_palette_settings()) {
    if (Begin("Advanced Palette Settings",
              session_.mutable_show_palette_settings())) {
      Text(tr("Pixel Normalization & Color Correction:"));

      int mask_value = static_cast<int>(session_.palette_normalization_mask());
      if (SliderInt(tr("Normalization Mask"), &mask_value, 1, 255, "0x%02X")) {
        *session_.mutable_palette_normalization_mask() =
            static_cast<uint8_t>(mask_value);
      }

      Checkbox(tr("Auto Normalize Pixels"),
               session_.mutable_auto_normalize_pixels());

      if (Button(tr("Apply to All Graphics"))) {
        auto reload_result = LoadTile8();
        if (!reload_result.ok()) {
          Text(tr("Error: %s"), reload_result.message().data());
        }
      }

      SameLine();
      if (Button(tr("Reset Defaults"))) {
        *session_.mutable_palette_normalization_mask() = 0x0F;
        *session_.mutable_auto_normalize_pixels() = true;
        auto reload_result = LoadTile8();
        (void)reload_result;  // Suppress warning
      }

      Separator();
      Text(tr("Current State:"));
      static constexpr std::array<const char*, 7> palette_group_names = {
          "OW Main", "OW Aux", "OW Anim", "Dungeon",
          "Sprites", "Armor",  "Sword"};
      Text(tr("Palette Group: %d (%s)"), session_.current_palette_group(),
           (session_.current_palette_group() < 7)
               ? palette_group_names[session_.current_palette_group()]
               : "Unknown");
      Text(tr("Current Palette: %d"), session_.current_palette());

      Separator();
      Text(tr("Sheet-Specific Fixes:"));

      // Sheet-specific palette fixes
      if (Checkbox(tr("Fix Sheet 0 (Trees)"), &fix_sheet_0_)) {
        auto reload_result = LoadTile8();
        if (!reload_result.ok()) {
          Text(tr("Error reloading: %s"), reload_result.message().data());
        }
      }
      HOVER_HINT(
          "Use direct palette for sheet 0 instead of transparent palette");

      if (Checkbox(tr("Fix Sprite Sheets"), &fix_sprite_sheets_)) {
        auto reload_result = LoadTile8();
        if (!reload_result.ok()) {
          Text(tr("Error reloading: %s"), reload_result.message().data());
        }
      }
      HOVER_HINT("Use direct palette for sprite graphics sheets");

      if (Checkbox(tr("Transparent for Terrain"),
                   &use_transparent_for_terrain_)) {
        auto reload_result = LoadTile8();
        if (!reload_result.ok()) {
          Text(tr("Error reloading: %s"), reload_result.message().data());
        }
      }
      HOVER_HINT("Force transparent palette for terrain graphics");

      Separator();
      Text(tr("Color Analysis:"));
      if (session_.current_tile8() >= 0 &&
          session_.current_tile8() <
              static_cast<int>(
                  session_.mutable_current_gfx_individual().size())) {
        Text(tr("Selected Tile8 Analysis:"));
        const auto& tile_data =
            session_.mutable_current_gfx_individual()[session_.current_tile8()];
        std::map<uint8_t, int> pixel_counts;
        for (uint8_t pixel : tile_data) {
          pixel_counts[pixel & 0x0F]++;  // Normalize to 4-bit
        }

        Text(tr("Pixel Value Distribution:"));
        for (const auto& pair : pixel_counts) {
          int value = pair.first;
          int count = pair.second;
          Text(tr("  Value %d (0x%X): %d pixels"), value, value, count);
        }

        Text(tr("Palette Colors Used:"));
        const gfx::SnesPalette* analysis_palette =
            session_.ResolveDisplayPalette();
        if (analysis_palette == nullptr || analysis_palette->empty()) {
          analysis_palette = session_.current_gfx_bmp()
                                 ? &session_.current_gfx_bmp()->palette()
                                 : &session_.palette();
        }
        for (const auto& pair : pixel_counts) {
          int value = pair.first;
          int count = pair.second;
          if (value < static_cast<int>(analysis_palette->size())) {
            auto color = (*analysis_palette)[value];
            ImVec4 display_color = color.rgb();
            ImGui::ColorButton(("##analysis" + std::to_string(value)).c_str(),
                               display_color, ImGuiColorEditFlags_NoTooltip,
                               gui::ScaledSize(16.0f, 16.0f));
            if (ImGui::IsItemHovered()) {
              ImGui::SetTooltip(tr("Index %d: 0x%04X (%d pixels)"), value,
                                color.snes(), count);
            }
            if (value % 8 != 7)
              ImGui::SameLine();
          }
        }
      }

      // Enhanced ROM Palette Management Section
      Separator();
      if (CollapsingHeader(tr("ROM Palette Manager")) && session_.rom()) {
        Text(tr("Experimental ROM Palette Selection:"));
        HOVER_HINT(
            "Use ROM palettes to experiment with different color schemes");

        if (Button(tr("Open Enhanced Palette Editor"))) {
          tile16_edit_canvas_.ShowPaletteEditor();
        }
        SameLine();
        if (Button(tr("Show Color Analysis"))) {
          tile16_edit_canvas_.ShowColorAnalysis();
        }

        // Quick palette application
        SliderInt(tr("ROM Group"), &quick_group_, 0, 6);
        SliderInt(tr("Palette Index"), &quick_index_, 0, 7);

        if (Button(tr("Apply to Tile8 Source"))) {
          if (tile8_source_canvas_.ApplyROMPalette(quick_group_,
                                                   quick_index_)) {
            util::logf("Applied ROM palette group %d, index %d to Tile8 source",
                       quick_group_, quick_index_);
          }
        }
        SameLine();
        if (Button(tr("Apply to Tile16 Editor"))) {
          if (tile16_edit_canvas_.ApplyROMPalette(quick_group_, quick_index_)) {
            util::logf(
                "Applied ROM palette group %d, index %d to Tile16 editor",
                quick_group_, quick_index_);
          }
        }
      }
    }
    End();
  }
}

void Tile16Editor::DrawScratchSpace() {
  Text(tr("Layout Scratch:"));
  const ImGuiStyle& style = ImGui::GetStyle();
  const float scratch_btn_w =
      std::max(gui::ScaledPx(70.0f),
               ImGui::CalcTextSize("S4 Load").x + style.FramePadding.x * 2.0f);
  for (int i = 0; i < 4; ++i) {
    gui::IdScope slot_id(i);
    std::string slot_name = "S" + std::to_string(i + 1);

    if (Button((slot_name + " Save").c_str(), ImVec2(scratch_btn_w, 0.0f))) {
      status_ = SaveLayoutToScratch(i);
    }
    SameLine();

    bool can_load = session_.layout_scratch(i).in_use;
    {
      gui::DisabledScope load_disabled(!can_load);
      if (Button((slot_name + " Load").c_str(), ImVec2(scratch_btn_w, 0.0f)) &&
          can_load) {
        status_ = LoadLayoutFromScratch(i);
      }
    }
    SameLine();
    TextDisabled("%s", session_.layout_scratch(i).name.c_str());
  }
}

void Tile16Editor::DrawManualTile8Inputs() {
  if (ImGui::BeginPopupModal("ManualTile8Editor", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    if (manual_edit_group_ == 0)
      manual_edit_group_ = session_.NewEditGroup();
    ImGui::Text("Tile16 0x%03X — quadrant properties",
                session_.current_tile16());
    auto edited = session_.current_tile16_data();
    bool changed = false;
    const char* names[] = {"Top left", "Top right", "Bottom left",
                           "Bottom right"};
    for (int q = 0; q < 4; ++q) {
      gui::IdScope quadrant_id(q);
      ImGui::SeparatorText(names[q]);
      auto& info = TileInfoForQuadrant(&edited, q);
      int id = info.id_;
      if (ImGui::InputInt("Tile8", &id)) {
        info.id_ = std::clamp(id, 0, 1023);
        changed = true;
      }
      int palette = info.palette_;
      if (ImGui::SliderInt("Palette", &palette, 0, 7)) {
        info.palette_ = palette;
        changed = true;
      }
      changed |= ImGui::Checkbox("X Flip", &info.horizontal_mirror_);
      ImGui::SameLine();
      changed |= ImGui::Checkbox("Y Flip", &info.vertical_mirror_);
      ImGui::SameLine();
      changed |= ImGui::Checkbox("Priority", &info.over_);
    }
    if (changed)
      status_ = ReplaceCurrentTile(edited, manual_edit_group_);
    if (ImGui::Button("Close"))
      ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  } else {
    manual_edit_group_ = 0;
  }
}

}  // namespace editor
}  // namespace yaze
