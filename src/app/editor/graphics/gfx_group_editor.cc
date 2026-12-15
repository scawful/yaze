#include "gfx_group_editor.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/graphics/gfx_group_editor_internal.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/color.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/themed_widgets.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/macro.h"

namespace yaze {
namespace editor {

using ImGui::BeginChild;
using ImGui::BeginCombo;
using ImGui::BeginGroup;
using ImGui::BeginTabItem;
using ImGui::BeginTable;
using ImGui::EndChild;
using ImGui::EndCombo;
using ImGui::EndGroup;
using ImGui::EndTabItem;
using ImGui::EndTable;
using ImGui::GetContentRegionAvail;
using ImGui::GetStyle;
using ImGui::IsItemClicked;
using ImGui::SameLine;
using ImGui::Selectable;
using ImGui::Separator;
using ImGui::SetNextItemWidth;
using ImGui::SliderFloat;
using ImGui::TableHeadersRow;
using ImGui::TableNextColumn;
using ImGui::TableNextRow;
using ImGui::TableSetupColumn;
using ImGui::Text;

using gfx::kPaletteGroupNames;
using gfx::PaletteCategory;

namespace {

// Constants for sheet display
constexpr int kSheetDisplayHeight = 64;  // 2x scale from 32px sheets
constexpr float kDefaultScale = 2.0f;
constexpr int kTileSize = 16;  // 8px tiles at 2x scale

// Width of a table column of "Slot N" hex inputs. The column is fixed and
// the sheet previews take the rest, so the inputs stay usable when the
// panel is narrower than the previews (a stretch column shrank to nothing).
float SlotInputsColumnWidth() {
  const ImGuiStyle& style = ImGui::GetStyle();
  return ImGui::CalcTextSize("Slot 00").x +
         gui::LayoutHelpers::GetSliderWidth() + 2 * ImGui::GetFrameHeight() +
         4 * style.ItemInnerSpacing.x + 2 * style.CellPadding.x;
}

// Draw a single sheet with proper scaling and unique ID, invoking `on_canvas_item`
// while the canvas's background InvisibleButton is ImGui's LastItem (so drag-drop
// targets attach cleanly to the canvas rectangle).
template <typename Callback>
void DrawScaledSheet(gui::Canvas& canvas, gfx::Bitmap& sheet, int unique_id,
                     float scale, Callback&& on_canvas_item) {
  gui::IdScope sheet_scope(unique_id);

  // Each sheet viewer is read-only; declare it so future canvas surfaces
  // (cursors, hover hints, context-menu items) can default appropriately
  // without the caller threading the policy through every frame.
  canvas.GetConfig().role = gui::CanvasRole::kPreviewOnly;

  // Calculate scaled dimensions
  int display_width = static_cast<int>(gfx::kTilesheetWidth * scale);
  int display_height = static_cast<int>(gfx::kTilesheetHeight * scale);

  // Draw canvas background
  canvas.DrawBackground(ImVec2(display_width + 1, display_height + 1));
  on_canvas_item();
  canvas.DrawContextMenu();

  // Draw bitmap with proper scale
  canvas.DrawBitmap(sheet, 2, scale);

  // Draw grid at scaled tile size
  canvas.DrawGrid(static_cast<int>(8 * scale));
  canvas.DrawOverlay();
}

void DrawScaledSheet(gui::Canvas& canvas, gfx::Bitmap& sheet, int unique_id,
                     float scale = kDefaultScale) {
  DrawScaledSheet(canvas, sheet, unique_id, scale, []() {});
}

}  // namespace

gfx::Bitmap* GfxGroupEditor::PrepareSheetPreview(int sheet_id,
                                                 gfx::SheetRole role,
                                                 gfx::Bitmap& preview,
                                                 int slot) {
  EnsureBaselineCaptured();
  UpdateCurrentPalette();
  if (!game_data_ || sheet_id < 0 ||
      sheet_id >= zelda3::GraphicsSheetStore::kSheetCount ||
      !game_data_->sheet_store.HasSheet(sheet_id)) {
    Text("Sheet 0x%02X is not loaded", sheet_id);
    return nullptr;
  }
  const auto pixels = game_data_->sheet_store.Sheet(sheet_id);
  const bool changed =
      !preview.surface() || preview.vector().size() != pixels.size() ||
      !std::equal(pixels.begin(), pixels.end(), preview.vector().begin());
  if (changed)
    preview.Create(128, 32, 8,
                   std::vector<uint8_t>(pixels.begin(), pixels.end()));
  std::optional<gfx::SnesPalette> host_palette;
  const gfx::SnesPalette* palette = nullptr;
  if (Ws().override_palette && current_palette_) {
    palette = current_palette_;
  } else if (sheet_palette_provider_ && slot >= 0) {
    host_palette = sheet_palette_provider_(slot);
    if (host_palette && !host_palette->empty()) {
      palette = &*host_palette;
    }
  }
  if (!palette) {
    palette =
        internal::ResolveRoleDefaultPalette(role, game_data_->palette_groups);
  }
  if (palette && preview.palette() != *palette) {
    preview.SetPalette(*palette);
    if (preview.texture())
      preview.UpdateTexture();
  } else if (changed && preview.texture()) {
    preview.UpdateTexture();
  }
  internal::EnsureSheetTextureQueued(preview);
  return &preview;
}

absl::Status GfxGroupEditor::Update() {
  if (!host_surface_hint_.empty()) {
    ImGui::TextDisabled("%s", host_surface_hint_.c_str());
    Separator();
  }

  EnsureBaselineCaptured();
  UpdateCurrentPalette();

  // Palette controls at top for all tabs
  DrawPaletteControls();
  Separator();

  if (gui::BeginThemedTabBar("##GfxGroupEditorTabs")) {
    if (BeginTabItem(tr("Matrix"))) {
      DrawGroupsMatrix();
      EndTabItem();
    }

    if (BeginTabItem(tr("Blocksets"))) {
      gui::InputHexByte("Selected Blockset", &Ws().selected_blockset,
                        static_cast<uint8_t>(0x24));
      rom()->resource_label()->SelectableLabelWithNameEdit(
          false, "blockset", std::to_string(Ws().selected_blockset),
          absl::StrFormat("Blockset 0x%02X", Ws().selected_blockset));
      DrawBlocksetViewer();
      EndTabItem();
    }

    if (BeginTabItem(tr("Roomsets"))) {
      gui::InputHexByte("Selected Roomset", &Ws().selected_roomset,
                        static_cast<uint8_t>(81));
      rom()->resource_label()->SelectableLabelWithNameEdit(
          false, "roomset", std::to_string(Ws().selected_roomset),
          absl::StrFormat("Roomset 0x%02X", Ws().selected_roomset));
      DrawRoomsetViewer();
      EndTabItem();
    }

    if (BeginTabItem(tr("Spritesets"))) {
      gui::InputHexByte("Selected Spriteset", &Ws().selected_spriteset,
                        static_cast<uint8_t>(143));
      rom()->resource_label()->SelectableLabelWithNameEdit(
          false, "spriteset", std::to_string(Ws().selected_spriteset),
          absl::StrFormat("Spriteset 0x%02X", Ws().selected_spriteset));
      DrawSpritesetUsage(Ws().selected_spriteset);
      DrawSpritesetViewer();
      EndTabItem();
    }

    gui::EndThemedTabBar();
  }

  return absl::OkStatus();
}

void GfxGroupEditor::DrawSpritesetUsage(int id) {
  if (!ImGui::TreeNodeEx("Used by##SpritesetUsage",
                         ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  const bool refresh = ImGui::SmallButton(ICON_MD_REFRESH " Refresh");
  HOVER_HINT("Re-read overworld areas and room headers from the ROM buffer");
  if (rom_ != nullptr && rom_->is_loaded() &&
      (refresh || usage_rom_ != rom_ || !usage_areas_.has_value())) {
    usage_areas_ = zelda3::CollectOverworldAreaGfx(*rom_, game_data_);
    usage_rooms_ = zelda3::CollectRoomGfx(*rom_);
    usage_rom_ = rom_;
  }
  if (!rom_ || !rom_->is_loaded() || !usage_areas_.has_value() ||
      !usage_rooms_.has_value()) {
    ImGui::TextDisabled(tr("Load a ROM to see usage."));
    ImGui::TreePop();
    return;
  }
  if (usage_areas_->empty()) {
    ImGui::TextDisabled("%s", tr("Overworld graphics data unavailable. Check "
                                 "the ROM layout and refresh."));
    ImGui::TreePop();
    return;
  }

  auto hex_list = [](const std::vector<int>& ids) {
    return ids.empty() ? std::string("-")
                       : absl::StrJoin(ids, " ", [](std::string* out, int v) {
                           out->append(absl::StrFormat("$%02X", v));
                         });
  };
  const auto usage =
      zelda3::FindSpritesetUsage(id, *usage_areas_, *usage_rooms_);
  static constexpr const char* kStates[] = {
      "OW areas, state 0 (start)", "OW areas, state 1", "OW areas, state 2"};
  {
    gui::ScopedTabularFont tabular_font;
    for (int state = 0; state < 3; ++state) {
      ImGui::TextWrapped("%s (%zu): %s", kStates[state],
                         usage.ow_areas_by_state[state].size(),
                         hex_list(usage.ow_areas_by_state[state]).c_str());
    }
    ImGui::TextWrapped("Rooms, header $%02X (%zu): %s",
                       std::max(0, id - zelda3::kDungeonSpritesetBase),
                       usage.rooms.size(), hex_list(usage.rooms).c_str());
  }
  if (id < zelda3::kDungeonSpritesetBase) {
    ImGui::TextDisabled(
        "%s", tr("Dungeon rooms use spritesets $40-$8F (header + $40)."));
  }
  ImGui::TreePop();
}

void GfxGroupEditor::DrawBlocksetViewer(bool sheet_only) {
  if (!game_data()) {
    Text(tr("No game data loaded"));
    return;
  }

  if (Ws().selected_blockset >= game_data()->main_blockset_ids.size()) {
    Text("Main graphics group is unavailable");
    return;
  }
  gui::IdScope viewer_scope("BlocksetViewer");
  EnsureBaselineCaptured();
  auto& ws = Ws();
  if (!sheet_only) {
    DrawResetGroupControls(GroupKind::kMain, ws.selected_blockset);
  }

  // Previews sit above the slot list so the sheets are the first thing in
  // the group, each followed by its assignment control when editing.
  const float cell = std::max(
      96.0f, (GetContentRegionAvail().x - 3 * GetStyle().ItemSpacing.x) / 4.0f);
  if (BeginTable("##BlocksetPreviewGrid", 4,
                 ImGuiTableFlags_SizingStretchSame)) {
    for (int idx = 0; idx < 8; idx++) {
      if (idx % 4 == 0) {
        TableNextRow();
      }
      TableNextColumn();
      gui::IdScope slot_scope(idx);
      int sheet_id = game_data()->main_blockset_ids[ws.selected_blockset][idx];
      const bool slot_mod = IsMainSlotModified(ws.selected_blockset, idx);
      {
        gui::ScopedTabularFont tabular_font;
        if (slot_mod) {
          ImGui::TextColored(gui::GetWarningColor(), ICON_MD_EDIT " Slot %d",
                             idx);
        } else {
          Text("Slot %d", idx);
        }
      }
      if (!sheet_only) {
        SameLine();
        DrawSlotSheetSwapper(GroupKind::kMain, ws.selected_blockset, idx,
                             sheet_id, gfx::RoleForBlocksetSlot(idx), idx);
      }
      auto* sheet = PrepareSheetPreview(sheet_id, gfx::RoleForBlocksetSlot(idx),
                                        blockset_previews_[idx], idx);
      if (sheet) {
        const float scale = std::clamp(cell / gfx::kTilesheetWidth, 0.5f, 2.0f);
        int unique_id = (ws.selected_blockset << 16) | (idx << 8) | sheet_id;
        DrawScaledSheet(blockset_canvases_[idx], *sheet, unique_id, scale,
                        [&]() {
                          if (!sheet_only) {
                            AcceptSlotSheetDrop(GroupKind::kMain,
                                                ws.selected_blockset, idx);
                          }
                        });
      }
    }
    EndTable();
  }

  if (!sheet_only) {
    DrawAssignmentControls(GroupKind::kMain);
  }
}

void GfxGroupEditor::DrawRoomsetViewer() {
  if (!game_data()) {
    Text(tr("No game data loaded"));
    return;
  }

  if (Ws().selected_roomset >= game_data()->room_blockset_ids.size()) {
    ImGui::TextUnformatted("Roomset is unavailable");
    return;
  }
  gui::IdScope viewer_scope("RoomsetViewer");
  EnsureBaselineCaptured();
  auto& ws = Ws();
  Text("%s", tr("Roomsets overwrite slots 3-6 of the main blockset"));
  DrawResetGroupControls(GroupKind::kRoomset, ws.selected_roomset);

  // Thumbnails stay short so the slot list and sheet picker remain on screen.
  const float cell = std::max(
      96.0f, (GetContentRegionAvail().x - 3 * GetStyle().ItemSpacing.x) / 4.0f);
  const float preview_h = cell * (static_cast<float>(gfx::kTilesheetHeight) /
                                  static_cast<float>(gfx::kTilesheetWidth));
  if (BeginTable("##RoomsetPreviewGrid", 4,
                 ImGuiTableFlags_SizingStretchSame)) {
    TableNextRow();
    for (int idx = 0; idx < 4; idx++) {
      TableNextColumn();
      gui::IdScope slot_scope(idx);
      int sheet_id = game_data()->room_blockset_ids[ws.selected_roomset][idx];
      const int display_slot = idx + 3;
      const bool slot_mod = IsRoomsetSlotModified(ws.selected_roomset, idx);
      {
        gui::ScopedTabularFont tabular_font;
        if (slot_mod) {
          ImGui::TextColored(gui::GetWarningColor(),
                             ICON_MD_EDIT " Slot %d:", display_slot);
        } else {
          Text("Slot %d:", display_slot);
        }
      }
      SameLine();
      DrawSlotSheetSwapper(GroupKind::kRoomset, ws.selected_roomset, idx,
                           sheet_id, gfx::RoleForRoomsetSlot(idx),
                           display_slot);
      if (sheet_id == 0) {
        ImGui::Dummy(ImVec2(cell, preview_h));
        AcceptSlotSheetDrop(GroupKind::kRoomset, ws.selected_roomset, idx);
        continue;
      }
      auto* sheet = PrepareSheetPreview(sheet_id, gfx::RoleForRoomsetSlot(idx),
                                        roomset_previews_[idx], display_slot);
      if (sheet && sheet->texture()) {
        ImGui::Image((ImTextureID)(intptr_t)sheet->texture(),
                     ImVec2(cell, preview_h));
        AcceptSlotSheetDrop(GroupKind::kRoomset, ws.selected_roomset, idx);
      } else {
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(cell, preview_h));
        AcceptSlotSheetDrop(GroupKind::kRoomset, ws.selected_roomset, idx);
        ImGui::GetWindowDrawList()->AddRect(
            origin, ImVec2(origin.x + cell, origin.y + preview_h),
            ImGui::GetColorU32(ImGuiCol_Border));
      }
    }
    EndTable();
  }

  if (BeginChild("##RoomsetListChild", ImVec2(0, 120),
                 ImGuiChildFlags_Borders)) {
    gui::ScopedTabularFont tabular_font;
    for (int idx = 0; idx < 0x52; idx++) {
      gui::IdScope roomset_scope(idx);
      std::string roomset_label = absl::StrFormat("$%02X", idx);
      bool is_selected = (ws.selected_roomset == static_cast<uint8_t>(idx));
      if (Selectable(roomset_label.c_str(), is_selected)) {
        ws.selected_roomset = static_cast<uint8_t>(idx);
      }
      if ((idx + 1) % 8 != 0) {
        SameLine();
      }
    }
  }
  EndChild();
  DrawAssignmentControls(GroupKind::kRoomset);
}

void GfxGroupEditor::DrawSpritesetViewer(bool sheet_only) {
  if (!game_data()) {
    Text(tr("No game data loaded"));
    return;
  }

  gui::IdScope viewer_scope("SpritesetViewer");
  EnsureBaselineCaptured();
  auto& ws = Ws();
  if (!sheet_only) {
    DrawResetGroupControls(GroupKind::kSpriteset, ws.selected_spriteset);
  }

  if (BeginTable("##SpritesTable", sheet_only ? 1 : 2,
                 ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable,
                 ImVec2(0, 0))) {
    if (!sheet_only) {
      TableSetupColumn("Inputs", ImGuiTableColumnFlags_WidthFixed,
                       SlotInputsColumnWidth());
    }
    TableSetupColumn("Sheets", ImGuiTableColumnFlags_WidthStretch);
    TableHeadersRow();
    TableNextRow();

    if (!sheet_only) {
      TableNextColumn();
      BeginGroup();
      Text("%s", tr("Sprite sheet IDs (base $73 / 115+):"));
      for (int idx = 0; idx < 4; idx++) {
        gui::IdScope input_scope(idx);
        const bool slot_mod =
            IsSpritesetSlotModified(ws.selected_spriteset, idx);
        const std::string slot_label =
            slot_mod ? absl::StrFormat(ICON_MD_EDIT " Slot %d", idx)
                     : absl::StrFormat("Slot %d", idx);
        {
          gui::ScopedTabularFont tabular_font;
          SetNextItemWidth(gui::LayoutHelpers::GetSliderWidth());
          gui::InputHexByte(
              slot_label.c_str(),
              &game_data()->spriteset_ids[ws.selected_spriteset][idx]);
        }
        AcceptSlotSheetDrop(GroupKind::kSpriteset, ws.selected_spriteset, idx);
        SameLine();
        DrawSlotSheetSwapper(
            GroupKind::kSpriteset, ws.selected_spriteset, idx,
            115 + game_data()->spriteset_ids[ws.selected_spriteset][idx],
            gfx::RoleForSpritesetSlot(idx), idx);
      }
      EndGroup();
    }

    TableNextColumn();
    BeginGroup();
    for (int idx = 0; idx < 4; idx++) {
      int sheet_offset = game_data()->spriteset_ids[ws.selected_spriteset][idx];
      int sheet_id = 115 + sheet_offset;
      auto* sheet = PrepareSheetPreview(
          sheet_id, gfx::RoleForSpritesetSlot(idx), spriteset_previews_[idx]);
      if (!sheet)
        continue;

      // Unique ID combining spriteset, slot, and sheet
      int unique_id =
          (0x2000) | (ws.selected_spriteset << 8) | (idx << 4) | sheet_offset;
      DrawScaledSheet(spriteset_canvases_[idx], *sheet, unique_id,
                      ws.view_scale, [&]() {
                        if (!sheet_only) {
                          AcceptSlotSheetDrop(GroupKind::kSpriteset,
                                              ws.selected_spriteset, idx);
                        }
                      });
    }
    EndGroup();
    EndTable();
  }
}

namespace {
void DrawPaletteFromPaletteGroup(gfx::SnesPalette& palette) {
  if (palette.empty()) {
    return;
  }
  for (size_t color_idx = 0; color_idx < palette.size(); color_idx++) {
    gui::IdScope color_scope(static_cast<int>(color_idx));
    if ((color_idx % 8) != 0) {
      SameLine(0.0f, GetStyle().ItemSpacing.y);
    }

    // Small icon of the color in the palette
    gui::SnesColorButton(absl::StrCat("Palette", color_idx), palette[color_idx],
                         ImGuiColorEditFlags_NoAlpha |
                             ImGuiColorEditFlags_NoPicker |
                             ImGuiColorEditFlags_NoTooltip);
  }
}
}  // namespace

void GfxGroupEditor::DrawPaletteControls() {
  if (!game_data()) {
    return;
  }

  auto& ws = Ws();

  // View scale control
  Text(ICON_MD_ZOOM_IN " View");
  SameLine();
  SetNextItemWidth(gui::LayoutHelpers::GetSliderWidth());
  SliderFloat("##ViewScale", &ws.view_scale, 1.0f, 4.0f, "%.1fx");
  SameLine();

  // Palette category selector
  Text(ICON_MD_PALETTE " Palette");
  SameLine();
  SetNextItemWidth(gui::LayoutHelpers::GetComboWidth());

  // Use the category names array for display
  static constexpr int kNumPaletteCategories = 14;
  if (BeginCombo(
          "##PaletteCategory",
          gfx::kPaletteCategoryNames[ws.selected_palette_category].data())) {
    for (int cat = 0; cat < kNumPaletteCategories; cat++) {
      auto category = static_cast<PaletteCategory>(cat);
      bool is_selected = (ws.selected_palette_category == category);
      if (Selectable(gfx::kPaletteCategoryNames[category].data(),
                     is_selected)) {
        ws.selected_palette_category = category;
        ws.selected_palette_index = 0;
        EnsureBaselineCaptured();
        UpdateCurrentPalette();
      }
      if (is_selected) {
        ImGui::SetItemDefaultFocus();
      }
    }
    EndCombo();
  }

  SameLine();
  SetNextItemWidth(gui::LayoutHelpers::GetHexInputWidth());
  if (gui::InputHexByte("##PaletteIndex", &ws.selected_palette_index)) {
    EnsureBaselineCaptured();
    UpdateCurrentPalette();
  }

  SameLine();
  ImGui::Checkbox(tr("Override palette"), &ws.override_palette);
  if (gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_details_,
                                                      ImGui::GetIO().KeyAlt) &&
      ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        tr("When off, each sheet renders against its slot's role-default "
           "palette (overworld main/aux/animated, sprites, hud, dungeon).\n"
           "When on, the palette picked above is forced onto every sheet."));
  }

  SameLine();
  if (gui::ToggleButton("Hover Details##GfxGroupHoverDetails",
                        show_hover_details_)) {
    show_hover_details_ = !show_hover_details_;
  }
  HOVER_HINT("Show override palette details on hover (or hold Alt to peek)");

  // Show current palette preview
  if (current_palette_ && !current_palette_->empty()) {
    SameLine();
    DrawPaletteFromPaletteGroup(*current_palette_);
  }
}

void GfxGroupEditor::UpdateCurrentPalette() {
  if (!game_data()) {
    current_palette_ = nullptr;
    return;
  }

  auto& ws = Ws();
  auto& groups = game_data()->palette_groups;
  gfx::PaletteGroup* group = nullptr;
  switch (ws.selected_palette_category) {
    case PaletteCategory::kSword:
      group = &groups.swords;
      break;
    case PaletteCategory::kShield:
      group = &groups.shields;
      break;
    case PaletteCategory::kClothes:
      group = &groups.armors;
      break;
    case PaletteCategory::kWorldColors:
      group = &groups.overworld_main;
      break;
    case PaletteCategory::kAreaColors:
      group = &groups.overworld_aux;
      break;
    case PaletteCategory::kGlobalSprites:
      group = &groups.global_sprites;
      break;
    case PaletteCategory::kSpritesAux1:
      group = &groups.sprites_aux1;
      break;
    case PaletteCategory::kSpritesAux2:
      group = &groups.sprites_aux2;
      break;
    case PaletteCategory::kSpritesAux3:
      group = &groups.sprites_aux3;
      break;
    case PaletteCategory::kDungeons:
      group = &groups.dungeon_main;
      break;
    case PaletteCategory::kWorldMap:
    case PaletteCategory::kDungeonMap:
      group = &groups.overworld_mini_map;
      break;
    case PaletteCategory::kTriforce:
    case PaletteCategory::kCrystal:
      group = &groups.object_3d;
      break;
    default:
      group = nullptr;
      break;
  }
  if (group == nullptr || group->empty()) {
    ws.selected_palette_index = 0;
    current_palette_ = nullptr;
    return;
  }
  const int max_index = static_cast<int>(group->size()) - 1;
  const int clamped =
      std::clamp(static_cast<int>(ws.selected_palette_index), 0, max_index);
  ws.selected_palette_index =
      static_cast<decltype(ws.selected_palette_index)>(clamped);
  current_palette_ = group->mutable_palette(clamped);
}

void GfxGroupEditor::DrawGroupsMatrix() {
  if (!game_data_ || !rom_ || !rom_->is_loaded()) {
    gui::EmptyStateOptions empty;
    empty.icon = ICON_MD_TABLE_ROWS;
    empty.title = tr("No ROM loaded");
    empty.detail = tr("Load a ROM to browse graphics groups.");
    empty.compact = true;
    gui::DrawEmptyState(empty);
    return;
  }
  EnsureBaselineCaptured();
  ImGui::TextWrapped(
      "%s",
      tr("Overview of every blockset, roomset, and spriteset. Click a row to "
         "edit it in the detail tabs."));
  gui::SearchBox("##GfxMatrixFilter", matrix_filter_, sizeof(matrix_filter_),
                 tr("Filter kind, ID ($12), or sheet hex..."));
  if (matrix_filter_[0] != '\0' &&
      ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    matrix_filter_[0] = '\0';
  }

  std::string needle = matrix_filter_;
  std::transform(
      needle.begin(), needle.end(), needle.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  std::string hex_needle = needle;
  if (hex_needle.rfind("0x", 0) == 0) {
    hex_needle.erase(0, 2);
  } else if (!hex_needle.empty() && hex_needle[0] == '$') {
    hex_needle.erase(0, 1);
  }

  auto sheet_list = [](const auto& row) {
    std::string text;
    for (size_t i = 0; i < row.size(); ++i) {
      if (i)
        text += " ";
      text += absl::StrFormat("%02X", row[i]);
    }
    return text;
  };

  struct MatrixRow {
    GroupKind kind;
    int id;
    const char* kind_label;
    std::string sheets;
    bool modified;
  };
  std::vector<MatrixRow> rows;
  const size_t total_rows = game_data_->main_blockset_ids.size() +
                            game_data_->room_blockset_ids.size() +
                            game_data_->spriteset_ids.size();
  rows.reserve(total_rows);

  auto maybe_add = [&](GroupKind kind, int id, const char* kind_label,
                       std::string sheets, bool modified) {
    if (!needle.empty()) {
      std::string kind_low = kind_label;
      std::transform(
          kind_low.begin(), kind_low.end(), kind_low.begin(),
          [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      std::string sheets_low = sheets;
      std::transform(
          sheets_low.begin(), sheets_low.end(), sheets_low.begin(),
          [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      const std::string id_hex = absl::StrFormat("%02x", id);
      const bool matches = kind_low.find(needle) != std::string::npos ||
                           (modified && std::string("modified").find(needle) !=
                                            std::string::npos) ||
                           (!hex_needle.empty() &&
                            (id_hex.find(hex_needle) != std::string::npos ||
                             sheets_low.find(hex_needle) != std::string::npos));
      if (!matches) {
        return;
      }
    }
    rows.push_back(
        MatrixRow{kind, id, kind_label, std::move(sheets), modified});
  };

  for (size_t i = 0; i < game_data_->main_blockset_ids.size(); ++i) {
    maybe_add(GroupKind::kMain, static_cast<int>(i), tr("Blockset"),
              sheet_list(game_data_->main_blockset_ids[i]),
              ModifiedSlotCount(GroupKind::kMain, static_cast<int>(i)) > 0);
  }
  for (size_t i = 0; i < game_data_->room_blockset_ids.size(); ++i) {
    maybe_add(GroupKind::kRoomset, static_cast<int>(i), tr("Roomset"),
              sheet_list(game_data_->room_blockset_ids[i]),
              ModifiedSlotCount(GroupKind::kRoomset, static_cast<int>(i)) > 0);
  }
  for (size_t i = 0; i < game_data_->spriteset_ids.size(); ++i) {
    maybe_add(
        GroupKind::kSpriteset, static_cast<int>(i), tr("Spriteset"),
        sheet_list(game_data_->spriteset_ids[i]),
        ModifiedSlotCount(GroupKind::kSpriteset, static_cast<int>(i)) > 0);
  }

  {
    gui::ScopedTabularFont tabular_font;
    ImGui::TextDisabled("Showing %zu / %zu groups", rows.size(), total_rows);
  }

  if (rows.empty()) {
    gui::EmptyStateOptions empty;
    empty.icon = ICON_MD_FILTER_LIST_OFF;
    empty.title = tr("No matching graphics groups");
    empty.detail =
        tr("No blockset, roomset, or spriteset matches the active filter.");
    empty.action_label = tr("Clear filter");
    empty.on_action = [this]() {
      matrix_filter_[0] = '\0';
    };
    empty.compact = true;
    gui::DrawEmptyState(empty);
    return;
  }

  if (!BeginTable("##GfxGroupsMatrix", 3,
                  ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                      ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                  ImVec2(0, GetContentRegionAvail().y))) {
    return;
  }
  TableSetupColumn(tr("Kind"), ImGuiTableColumnFlags_WidthFixed,
                   gui::ScaledPx(104));
  TableSetupColumn(tr("Id"), ImGuiTableColumnFlags_WidthFixed,
                   gui::ScaledPx(56));
  TableSetupColumn(tr("Sheets"));
  TableHeadersRow();

  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(rows.size()));
  while (clipper.Step()) {
    for (int idx = clipper.DisplayStart; idx < clipper.DisplayEnd; ++idx) {
      const auto& row = rows[static_cast<size_t>(idx)];
      TableNextRow();
      TableNextColumn();
      if (row.modified) {
        ImGui::TextColored(gui::GetWarningColor(), ICON_MD_EDIT " %s",
                           row.kind_label);
      } else {
        ImGui::TextUnformatted(row.kind_label);
      }
      TableNextColumn();
      const bool selected =
          row.kind == GroupKind::kMain
              ? (Ws().selected_blockset == static_cast<uint8_t>(row.id))
              : (row.kind == GroupKind::kRoomset
                     ? (Ws().selected_roomset == static_cast<uint8_t>(row.id))
                     : (Ws().selected_spriteset ==
                        static_cast<uint8_t>(row.id)));
      const std::string sel_id =
          absl::StrFormat("##mtx_%d_%d", static_cast<int>(row.kind), row.id);
      if (Selectable(sel_id.c_str(), selected,
                     ImGuiSelectableFlags_SpanAllColumns)) {
        if (row.kind == GroupKind::kMain) {
          Ws().selected_blockset = static_cast<uint8_t>(row.id);
        } else if (row.kind == GroupKind::kRoomset) {
          Ws().selected_roomset = static_cast<uint8_t>(row.id);
        } else {
          Ws().selected_spriteset = static_cast<uint8_t>(row.id);
        }
      }
      SameLine();
      {
        gui::ScopedTabularFont tabular_font;
        Text("$%02X", static_cast<unsigned>(row.id));
      }
      TableNextColumn();
      {
        gui::ScopedTabularFont tabular_font;
        ImGui::TextUnformatted(row.sheets.c_str());
      }
    }
  }
  EndTable();
}

}  // namespace editor
}  // namespace yaze
