#include "app/editor/dungeon/inspectors/dungeon_destination_editor.h"
#include "dungeon_canvas_viewer.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <string>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_overlay_controls.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_room_edit.h"
#include "app/editor/dungeon/dungeon_room_property_controls.h"
#include "app/editor/dungeon/dungeon_room_selector.h"
#include "app/editor/dungeon/inspectors/dungeon_chest_editor.h"
#include "app/gui/animation/animator.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/themed_widgets.h"
#include "app/testing/ui_snapshot_tests.h"
#include "hacks/oracle/dungeon_object_label.h"
#include "imgui/imgui.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/zelda3_labels.h"

namespace yaze::editor {

namespace {

const char* GetBg2ModeName(int value) {
  static constexpr const char* kNames[] = {
      "Off",      "Parallax", "Dark",        "On top",   "Translucent",
      "Addition", "Normal",   "Transparent", "Dark room"};
  constexpr int kNameCount = sizeof(kNames) / sizeof(kNames[0]);
  return (value >= 0 && value < kNameCount) ? kNames[value] : "Unknown";
}

const char* GetCollisionName(int value) {
  static constexpr const char* kNames[] = {"One", "Both", "Both + Scroll",
                                           "Moving Floor", "Moving Water"};
  constexpr int kNameCount = sizeof(kNames) / sizeof(kNames[0]);
  return (value >= 0 && value < kNameCount) ? kNames[value] : "Unknown";
}

std::string GetLayer2ModeName(int value) {
  // ZScream distinguishes the reserved mode 1 from Nothing (mode 0).
  if (value == 1)
    return "One";
  return value >= 0 && value < 8 ? zelda3::RoomEffect[value] : "Unknown";
}

void SetRoomPalettePreview(DungeonCanvasViewer& viewer, zelda3::Room& room,
                           std::optional<uint8_t> header_palette) {
  if (room.palette_preview() == header_palette)
    return;
  test::UiPreviewTiming::Begin("dungeon_palette", &room,
                               header_palette.value_or(room.palette()));
  // Render-only: the header palette, save-dirty flags and ROM stay untouched.
  room.SetPalettePreview(header_palette);
  // The room retains its actual entrance graphics and animation phase.
  // SetPalettePreview invalidates only this room, never shared game data.
  room.RenderRoomGraphics();
}

void CollectSharedRows(DungeonCanvasViewer& viewer, const zelda3::Room& room) {
  auto& shared = viewer.room_palette_preview().shared_rows;
  auto* rooms = viewer.rooms();
  if (!rooms || !viewer.game_data())
    return;
  shared.resize(viewer.game_data()->palette_groups.dungeon_main.size());
  // Inspect loaded headers once on open. Never materialize a second room or
  // redraw the whole dungeon on hover. This is header use, before kit overrides.
  std::array<int, 256> rows;
  rows.fill(-1);
  for (size_t id = 0; id < rooms->size(); ++id) {
    const auto* other = rooms->GetIfMaterialized(id);
    if (!other || other->id() == room.id())
      continue;
    int& row = rows[other->palette()];
    if (row < 0)
      row = room.ResolveDungeonPaletteIdFor(other->palette());
    if (row >= 0 && static_cast<size_t>(row) < shared.size())
      shared[row].push_back(id);
  }
}

// Swatch button + popup grid of header palette sets 00-47. Hover previews the
// room in that palette; click commits through the undoable metadata path;
// leaving the grid, closing the popup or Escape restores the saved palette.
void DrawRoomPaletteSwatchPicker(DungeonCanvasViewer& viewer,
                                 zelda3::Room& room, int room_id,
                                 const char* field_id,
                                 const std::function<void(int)>& commit) {
  constexpr int kMaxHeaderPalette = 0x47;
  constexpr int kColumns = 4;
  constexpr int kStripColors = 16;
  ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
  const std::string popup_name =
      absl::StrFormat("PaletteSwatches%s", field_id + 2);
  const ImGuiID popup_id = ImGui::GetID(popup_name.c_str());
  const std::string button_label =
      absl::StrFormat("%s##Swatch%s", ICON_MD_PALETTE, field_id + 2);
  if (ImGui::SmallButton(button_label.c_str()))
    ImGui::OpenPopup(popup_name.c_str());
  gui::AutoRegisterLastItem("button", "RoomPaletteSwatches");
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        "%s", tr("Palette swatches: hover to preview, click to apply."));
  }

  auto& owner = viewer.room_palette_preview();
  const float font = ImGui::GetFontSize();
  ImGui::SetNextWindowSizeConstraints(
      {0, 0}, {font * 34, ImGui::GetMainViewport()->WorkSize.y * 0.94f});
  if (!ImGui::BeginPopup(popup_name.c_str())) {
    if (owner.popup_id == popup_id)
      viewer.CancelRoomPalettePreview();
    return;
  }
  if (owner.popup_id == popup_id &&
      (owner.room_id != room_id || owner.original != room.palette())) {
    viewer.CancelRoomPalettePreview();
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  if (owner.popup_id != popup_id) {
    viewer.CancelRoomPalettePreview();
    owner.popup_id = popup_id;
    owner.room_id = room_id;
    owner.original = room.palette();
    CollectSharedRows(viewer, room);
  }
  owner.last_frame = ImGui::GetFrameCount();

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  ImGui::Text("Room $%03X    Set $%02X", room_id, room.palette());
  ImGui::SameLine();
  ImGui::SmallButton(tr("Hold original"));
  const bool compare =
      ImGui::IsItemActive() || ImGui::IsKeyDown(ImGuiKey_Space);
  if (viewer.HasSharedPaletteEditor()) {
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Shared colors..."))) {
      viewer.CancelRoomPalettePreview();
      ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
      viewer.OpenSharedPaletteEditor();
      return;
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", tr("Opens the shared palette editor for the "
                                 "current room. Hovered sets are discarded."));
  }
  ImGui::TextDisabled(
      "%s", tr("Hover to preview. Hold Space to compare. Esc cancels."));
  ImGui::TextDisabled(
      "%s",
      tr("Click to assign this room only. Shared colors stay unchanged."));

  auto* game_data = viewer.game_data();
  const char* blocked = nullptr;
  if (room.HasWallKitPaletteOverride())
    blocked =
        tr("The wall kit owns these colors. Choose its palette in Wall Kit "
           "Studio.");
  else if (room.dungeon_palette_override() &&
           !room.dungeon_palette_override()->empty())
    blocked =
        tr("A custom palette is active. Close that preview before changing the "
           "room set.");
  else if (room.abyss_style_preview())
    blocked = tr("Close the alternate world preview to edit the room palette.");
  else if (!game_data || game_data->palette_groups.dungeon_main.empty())
    blocked = tr("Dungeon palettes are not loaded.");
  if (blocked) {
    SetRoomPalettePreview(viewer, room, std::nullopt);
    gui::StyleColorGuard warn(ImGuiCol_Text,
                              gui::ConvertColorToImVec4(theme.warning));
    ImGui::TextWrapped("%s", blocked);
    ImGui::EndPopup();
    return;
  }
  std::optional<uint8_t> hovered;
  std::optional<int> clicked;
  const auto info_pos = ImGui::GetCursorScreenPos();
  ImGui::Dummy({font * 30, ImGui::GetTextLineHeightWithSpacing() * 3});
  if (ImGui::BeginTable("##PaletteSwatchGrid", kColumns,
                        ImGuiTableFlags_SizingFixedFit)) {
    const auto& group = game_data->palette_groups.dungeon_main;
    const ImVec2 cell_size(font * 7.0f, font * 1.95f);
    const float strip_height = font * 0.8f;
    auto* draw_list = ImGui::GetWindowDrawList();
    const ImU32 current_border =
        ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.accent));
    const ImU32 hover_border =
        ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.text_primary));
    const ImU32 text_color = ImGui::GetColorU32(ImGuiCol_Text);
    for (int value = 0; value <= kMaxHeaderPalette; ++value) {
      ImGui::TableNextColumn();
      ImGui::PushID(value);
      const ImVec2 min = ImGui::GetCursorScreenPos();
      const bool available =
          value < static_cast<int>(game_data->paletteset_ids.size());
      if (ImGui::InvisibleButton("##swatch", cell_size) && available &&
          !compare)
        clicked = value;
      const bool is_hovered = ImGui::IsItemHovered() && available;
      if (is_hovered)
        hovered = static_cast<uint8_t>(value);
      const int palette_id =
          available ? room.ResolveDungeonPaletteIdFor(value) : -1;
      const ImVec2 max(min.x + cell_size.x, min.y + cell_size.y);
      const std::string label =
          palette_id >= 0 ? absl::StrFormat("%02X  pal %d", value, palette_id)
                          : absl::StrFormat("%02X  --", value);
      draw_list->AddText(ImVec2(min.x + 3.0f, min.y + 1.0f), text_color,
                         label.c_str());
      const float strip_top = max.y - strip_height - 3.0f;
      if (palette_id >= 0 && palette_id < static_cast<int>(group.size())) {
        const auto& palette = group.palette_ref(palette_id);
        const int count = static_cast<int>(palette.size());
        const float step = (cell_size.x - 6.0f) / kStripColors;
        for (int i = 0; count > 0 && i < kStripColors; ++i) {
          const int color_index = std::min(count - 1, i * count / kStripColors);
          const float x0 = min.x + 3.0f + step * i;
          draw_list->AddRectFilled(
              ImVec2(x0, strip_top),
              ImVec2(x0 + step, strip_top + strip_height),
              ImGui::GetColorU32(
                  gui::ConvertSnesColorToImVec4(palette[color_index])));
        }
      }
      if (value == room.palette()) {
        draw_list->AddRect(min, max, current_border, 2.0f, 2.0f);
      } else if (is_hovered) {
        draw_list->AddRect(min, max, hover_border, 2.0f);
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  // Gaps between cells keep the last preview so the room does not flicker.
  if (hovered)
    owner.candidate = hovered;
  if (!ImGui::IsWindowHovered() && !compare)
    owner.candidate.reset();
  const auto candidate =
      compare ? room.palette() : owner.candidate.value_or(room.palette());
  const int row = room.ResolveDungeonPaletteIdFor(candidate);
  const auto end = ImGui::GetCursorScreenPos();
  ImGui::SetCursorScreenPos(info_pos);
  if (candidate < game_data->paletteset_ids.size()) {
    const auto& set = game_data->paletteset_ids[candidate];
    ImGui::Text("%s $%02X    BG %02d    OBJ 8/D/E   %02X / %02X / %02X",
                compare ? "Compare" : "Set", candidate, row, set[1], set[2],
                set[3]);
  }
  if (row >= 0 && static_cast<size_t>(row) < owner.shared_rows.size()) {
    const auto& others = owner.shared_rows[row];
    std::string examples;
    for (size_t i = 0; i < std::min<size_t>(others.size(), 4); ++i)
      examples += absl::StrFormat(" $%03X", others[i]);
    ImGui::Text("Other headers using BG %02d  (%zu)%s%s", row, others.size(),
                examples.c_str(), others.size() > 4 ? " ..." : "");
    // yaze-lint: allow-tooltip: Delayed hover exposes clipped room IDs.
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) &&
        ImGui::BeginTooltip()) {
      ImGui::TextUnformatted(
          tr("Other loaded room headers before wall kit overrides"));
      for (size_t i = 0; i < others.size(); ++i) {
        if (i % 8)
          ImGui::SameLine();
        ImGui::Text("$%03X", others[i]);
      }
      ImGui::EndTooltip();
    }
  }
  if (auto sheet = room.resolved_animated_sheet())
    ImGui::TextDisabled("Entrance set $%02X    Animation $%02X    Phase %d",
                        room.resolved_main_blockset(), *sheet,
                        room.animated_frame());
  else
    ImGui::TextDisabled("Entrance set $%02X    No animated sheet",
                        room.resolved_main_blockset());
  ImGui::SetCursorScreenPos(end);
  ImGui::Dummy({0, 0});  // Submit the restored table extent before EndPopup.

  if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    viewer.CancelRoomPalettePreview();
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  if (clicked) {
    viewer.CancelRoomPalettePreview();
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    if (*clicked != room.palette())
      commit(*clicked);
    return;
  }
  const auto preview =
      compare || candidate == room.palette() ? std::nullopt : owner.candidate;
  SetRoomPalettePreview(viewer, room, preview);
  ImGui::EndPopup();
}

struct KitPreviewOwner {
  ImGuiID popup_id = 0;
  int room_id = -1;
  std::string baseline_kit_id;
};

KitPreviewOwner& ActiveKitPreview() {
  static KitPreviewOwner owner;
  return owner;
}

void RestoreKitPreviewBaseline(DungeonCanvasViewer& viewer,
                               KitPreviewOwner& owner) {
  if (owner.room_id < 0) {
    owner = {};
    return;
  }
  if (owner.baseline_kit_id.empty()) {
    viewer.ClearGraphicsKitPreview(owner.room_id);
  } else {
    (void)viewer.ApplyGraphicsKitPreview(owner.room_id, owner.baseline_kit_id);
  }
  owner = {};
}

// Compact live Wall Kit / Object Kit switcher directly beside the palette
// swatches. Hovering previews a kit live on the room; clicking pins the
// preview; closing without clicking or pressing Escape restores the prior kit.
void DrawRoomGraphicsKitPicker(DungeonCanvasViewer& viewer, int room_id,
                               const char* field_id) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
  const std::string popup_name = absl::StrFormat("KitSwitcher%s", field_id + 2);
  const ImGuiID popup_id = ImGui::GetID(popup_name.c_str());
  const std::string active_kit = viewer.GetActiveGraphicsKitPreview(room_id);
  const bool has_active_kit = !active_kit.empty();

  const std::string button_label =
      absl::StrFormat("%s##KitPicker%s", ICON_MD_TEXTURE, field_id + 2);
  {
    gui::StyleColorGuard tint_guard(
        ImGuiCol_Button,
        has_active_kit
            ? gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.35f))
            : ImGui::GetStyleColorVec4(ImGuiCol_Button));
    if (gui::SmallIconButton(button_label.c_str())) {
      ImGui::OpenPopup(popup_name.c_str());
    }
  }
  gui::AutoWidgetScope kit_scope("Dungeon/Workbench");
  gui::AutoRegisterLastItem("button", "room_kit_switcher",
                            "Switch Wall / Object Kit");
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    if (has_active_kit) {
      ImGui::SetTooltip(tr("Wall / Object Kit preview: %s\nClick to switch "
                           "or reset to room default."),
                        active_kit.c_str());
    } else {
      ImGui::SetTooltip(
          tr("Wall / Object Kit switcher: hover to preview, click to apply."));
    }
  }

  auto& owner = ActiveKitPreview();
  if (!ImGui::BeginPopup(popup_name.c_str())) {
    if (owner.popup_id == popup_id) {
      RestoreKitPreviewBaseline(viewer, owner);
    }
    return;
  }
  if (owner.popup_id != popup_id || owner.room_id != room_id) {
    if (owner.popup_id != 0) {
      RestoreKitPreviewBaseline(viewer, owner);
    }
    owner = {popup_id, room_id, active_kit};
  }

  ImGui::TextUnformatted(tr("Wall / Object Kit"));
  ImGui::SameLine();
  ImGui::TextDisabled("%s", tr("(hover to preview, click to pin)"));
  ImGui::Separator();

  const auto kits = viewer.ListGraphicsKits();
  std::optional<std::string> hovered_kit;
  std::optional<std::string> clicked_kit;

  if (ImGui::Selectable("None (Room default)", owner.baseline_kit_id.empty())) {
    clicked_kit = "";
  }
  if (ImGui::IsItemHovered()) {
    hovered_kit = "";
  }

  if (kits.empty()) {
    ImGui::TextDisabled(
        "%s", tr("No wall or object kits configured for this project."));
  } else {
    const float list_h =
        std::min(ImGui::GetFontSize() * 14.0f,
                 ImGui::GetTextLineHeightWithSpacing() *
                     static_cast<float>(std::max<size_t>(kits.size(), 1) + 1));
    if (ImGui::BeginChild("##RoomKitPickerList",
                          ImVec2(ImGui::GetFontSize() * 18.0f, list_h),
                          ImGuiChildFlags_None)) {
      for (const auto& kit_id : kits) {
        const bool is_selected = (owner.baseline_kit_id == kit_id);
        if (ImGui::Selectable(kit_id.c_str(), is_selected)) {
          clicked_kit = kit_id;
        }
        if (ImGui::IsItemHovered()) {
          hovered_kit = kit_id;
        }
      }
    }
    ImGui::EndChild();
  }

  if (viewer.HasShowWallKitStudioCallback()) {
    ImGui::Separator();
    if (ImGui::Selectable(ICON_MD_TEXTURE " Open Wall-Kit Studio...")) {
      RestoreKitPreviewBaseline(viewer, owner);
      ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
      viewer.ShowWallKitStudio();
      return;
    }
  }

  if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    RestoreKitPreviewBaseline(viewer, owner);
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }

  if (clicked_kit.has_value()) {
    const std::string chosen = *clicked_kit;
    owner = {};
    if (chosen.empty()) {
      viewer.ClearGraphicsKitPreview(room_id);
    } else {
      (void)viewer.ApplyGraphicsKitPreview(room_id, chosen);
    }
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }

  if (hovered_kit.has_value()) {
    if (hovered_kit->empty()) {
      viewer.ClearGraphicsKitPreview(room_id);
    } else {
      (void)viewer.ApplyGraphicsKitPreview(room_id, *hovered_kit);
    }
  }
  ImGui::EndPopup();
}

}  // namespace

void DungeonCanvasViewer::CancelRoomPalettePreview() {
  auto& owner = room_palette_preview_;
  if (!owner.popup_id)
    return;
  if (rooms_ && owner.room_id >= 0) {
    if (auto* room = rooms_->GetIfMaterialized(owner.room_id))
      SetRoomPalettePreview(*this, *room, std::nullopt);
  }
  owner = {};
}

void DrawDungeonRoomPropertyFields(
    DungeonCanvasViewer& viewer, zelda3::Room& room, int room_id,
    RoomPropertyLayout layout, const std::function<void()>& draw_pit_damage) {
  auto* rooms = viewer.rooms();
  if (!rooms || room_id < 0 || room_id >= static_cast<int>(rooms->size()))
    return;
  const bool compact = layout == RoomPropertyLayout::kCompact;
  const bool stack_choices =
      ImGui::GetContentRegionAvail().x < ImGui::GetFontSize() * 25.0f;
  const ImGuiID error_id =
      ImGui::GetID(absl::StrFormat("RoomMetadataError/%d", room_id).c_str());
  // Combo selections run inside a popup window. Keep errors in the host pane.
  auto* inspector_storage = ImGui::GetStateStorage();
  const gui::InputScalarTargetIdentity identity{
      reinterpret_cast<uintptr_t>(rooms), static_cast<uint64_t>(room_id)};
  auto apply = [&](RoomMetadataField field, int value, int index = 0) {
    const auto status = viewer.EditRoomMetadata(
        room_id, {.field = field, .value = value, .index = index});
    inspector_storage->SetBool(error_id, !status.ok());
  };
  auto begin_properties = [](const char* id, float label_width = 0.0f) {
    if (label_width <= 0.0f) {
      label_width = ImGui::GetFontSize() * 8.0f;
    }
    if (!ImGui::BeginTable(
            id, 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
      return false;
    }
    ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed,
                            label_width);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    return true;
  };
  auto property_row = [](const char* label) {
    // Advance by one label/value pair; four-column tables pair short fields.
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-1);
  };
  auto draw_hex = [&](const char* label, const char* id, int value,
                      int max_value, RoomMetadataField field, int index = 0) {
    property_row(label);
    ImGui::SetNextItemWidth(
        ImGui::CalcTextSize(max_value > 0xFF ? "0000" : "000").x +
        ImGui::GetStyle().FramePadding.x * 2.0f);
    auto target = identity;
    target.element = static_cast<uint64_t>(field);
    target.component = static_cast<uint64_t>(index);
    if (gui::InputScalarDeferred(
            id, ImGuiDataType_S32, &value, max_value > 0xFF ? "%03X" : "%02X",
            ImGuiInputTextFlags_CharsHexadecimal, target)) {
      apply(field, value, index);
    }
    {
      gui::AutoWidgetScope automation_scope(compact ? "Dungeon/RoomProperties"
                                                    : "Dungeon/Workbench");
      gui::AutoRegisterLastItem("input_hex", id + 2, label);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      const char* description = label;
      if (field == RoomMetadataField::kSpriteset)
        description = "Sprite graphics set";
      else if (field == RoomMetadataField::kFloor1)
        description = "Background 1 floor pattern";
      else if (field == RoomMetadataField::kFloor2)
        description = "Background 2 floor pattern";
      ImGui::SetTooltip("%s (hex 00-%X). Enter or leave the field to apply.",
                        description, max_value);
    }
    if (field == RoomMetadataField::kPalette) {
      DrawRoomPaletteSwatchPicker(viewer, room, room_id, id, [&](int picked) {
        apply(RoomMetadataField::kPalette, picked);
      });
      DrawRoomGraphicsKitPicker(viewer, room_id, id);
    }
  };
  auto draw_choice = [&](const char* label, const char* id, int value,
                         int count, RoomMetadataField field, auto name) {
    if (stack_choices) {
      ImGui::TextUnformatted(label);
      ImGui::SetNextItemWidth(-1);
    } else {
      property_row(label);
    }
    const std::string preview = name(value);
    const bool open = ImGui::BeginCombo(id, preview.c_str());
    {
      gui::AutoWidgetScope automation_scope(compact ? "Dungeon/RoomProperties"
                                                    : "Dungeon/Workbench");
      gui::AutoRegisterLastItem("combo", id + 2, label);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s: %s (0x%02X)", label, preview.c_str(), value);
    }
    if (open) {
      for (int option = 0; option < count; ++option) {
        const std::string option_label = name(option);
        gui::IdScope option_scope(option);
        if (ImGui::Selectable(option_label.c_str(), value == option)) {
          apply(field, option);
        }
        {
          gui::AutoWidgetScope automation_scope(
              compact ? "Dungeon/RoomProperties" : "Dungeon/Workbench");
          gui::AutoRegisterLastItem("selectable",
                                    absl::StrFormat("%s/%d", id + 2, option));
        }
        if (value == option) {
          ImGui::SetItemDefaultFocus();
        }
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("%s (0x%02X)", option_label.c_str(), option);
      }
      ImGui::EndCombo();
    }
  };
  auto choice_group = [&](const char* id, float label_width, auto draw) {
    if (stack_choices) {
      draw();
    } else if (begin_properties(id, label_width)) {
      draw();
      ImGui::EndTable();
    }
  };
  auto label_width = [](std::initializer_list<const char*> labels) {
    float width = 0.0f;
    for (const auto* label : labels)
      width = std::max(width, ImGui::CalcTextSize(label).x);
    return width;
  };

  gui::DisabledScope disabled_room(viewer.header_read_only() ||
                                   !viewer.IsObjectInteractionEnabled());
  if (compact) {
    if (ImGui::BeginTable("##CompactRoomGraphics", 4,
                          ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("Property 1", ImGuiTableColumnFlags_WidthFixed,
                              label_width({"Layout", "Palette"}));
      ImGui::TableSetupColumn("Value 1", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("Property 2", ImGuiTableColumnFlags_WidthFixed,
                              label_width({"Blockset", "Spriteset"}));
      ImGui::TableSetupColumn("Value 2", ImGuiTableColumnFlags_WidthStretch);
      draw_hex("Layout", "##Lyr", room.layout_id(), 0x07,
               RoomMetadataField::kLayout);
      draw_hex("Blockset", "##BS", room.blockset(), 0x51,
               RoomMetadataField::kBlockset);
      draw_hex("Palette", "##Pal", room.palette(), 0x47,
               RoomMetadataField::kPalette);
      draw_hex("Spriteset", "##SS", room.spriteset(),
               zelda3::kMaxDungeonSpriteset, RoomMetadataField::kSpriteset);
      ImGui::EndTable();
    }
    if (inspector_storage->GetBool(error_id))
      ImGui::TextWrapped(
          "Edit not applied. Hover the field for its supported range.");
    return;
  }

  const bool show_all = (layout == RoomPropertyLayout::kFull);
  if (show_all) {
    const float full_label_width =
        label_width({"Layer 2 type", "Layer 2 mode", "Collision", "Layout",
                     "Floor 1", "Tag 1", "Blockset", "Floor 2", "Spriteset",
                     "Palette", "Tag 2", "Message", "Pit damage"});
    const auto tag_name = [&](int value) {
      return dungeon_project_labels::GetRoomTagLabel(viewer.project(), value);
    };

    choice_group("##WorkbenchRoomHeader", full_label_width, [&] {
      draw_choice("Layer 2 type", "##RoomHeaderBg2",
                  static_cast<int>(room.bg2()), 9, RoomMetadataField::kBg2,
                  GetBg2ModeName);
      draw_choice("Layer 2 mode", "##RoomHeaderEffect", room.effect(), 8,
                  RoomMetadataField::kEffect, GetLayer2ModeName);
      draw_choice("Collision", "##RoomHeaderCollision", room.collision(), 5,
                  RoomMetadataField::kCollision, GetCollisionName);
    });

    if (inspector_storage->GetBool(error_id)) {
      ImGui::TextWrapped(
          "Edit not applied. Check that this room is editable and the value "
          "is within the field's supported range. Hover the field for its "
          "range.");
    }

    ImGui::SeparatorText("Room properties");
    if (begin_properties("##WorkbenchRoomFullLayoutFloor1", full_label_width)) {
      draw_hex("Layout", "##RoomHeaderLayout", room.layout_id(), 0x07,
               RoomMetadataField::kLayout);
      draw_hex("Floor 1", "##RoomHeaderFloor1", room.floor1(), 0x0F,
               RoomMetadataField::kFloor1);
      ImGui::EndTable();
    }
    choice_group("##WorkbenchRoomFullTag1", full_label_width, [&] {
      draw_choice("Tag 1", "##RoomHeaderTag1", room.tag1(), 0x40,
                  RoomMetadataField::kTag1, tag_name);
    });
    if (begin_properties("##WorkbenchRoomFullBlocksetFloor2",
                         full_label_width)) {
      draw_hex("Blockset", "##RoomHeaderBlockset", room.blockset(), 0x51,
               RoomMetadataField::kBlockset);
      draw_hex("Floor 2", "##RoomHeaderFloor2", room.floor2(), 0x0F,
               RoomMetadataField::kFloor2);
      ImGui::EndTable();
    }
    if (begin_properties("##WorkbenchRoomFullSpritesetPalette",
                         full_label_width)) {
      draw_hex("Spriteset", "##RoomHeaderSpriteset", room.spriteset(),
               zelda3::kMaxDungeonSpriteset, RoomMetadataField::kSpriteset);
      draw_hex("Palette", "##RoomHeaderPalette", room.palette(), 0x47,
               RoomMetadataField::kPalette);
      ImGui::EndTable();
    }
    choice_group("##WorkbenchRoomFullTag2", full_label_width, [&] {
      draw_choice("Tag 2", "##RoomHeaderTag2", room.tag2(), 0x40,
                  RoomMetadataField::kTag2, tag_name);
    });
    if (begin_properties("##WorkbenchRoomFullMessagePit", full_label_width)) {
      draw_hex("Message", "##RoomHeaderMessage", room.message_id(), 0x0FFF,
               RoomMetadataField::kMessage);
      if (draw_pit_damage) {
        property_row("Pit damage");
        draw_pit_damage();
      }
      ImGui::EndTable();
    }
    return;
  }
  const bool show_core = show_all ||
                         (layout == RoomPropertyLayout::kCoreGraphics) ||
                         (layout == RoomPropertyLayout::kCoreGraphicsRow);
  const bool show_mechanics = show_all ||
                              (layout == RoomPropertyLayout::kMechanics) ||
                              (layout == RoomPropertyLayout::kRoomDetails);
  const bool show_message =
      show_all || (layout == RoomPropertyLayout::kMechanics);
  const bool show_tags =
      show_all || (layout == RoomPropertyLayout::kTags) || show_mechanics;

  if (show_tags) {
    choice_group("##WorkbenchRoomTags", label_width({"Tag 1", "Tag 2"}), [&] {
      const auto tag_name = [&](int value) {
        return dungeon_project_labels::GetRoomTagLabel(viewer.project(), value);
      };
      for (int index = 0; index < 2; ++index) {
        const int tag = index == 0 ? room.tag1() : room.tag2();
        draw_choice(
            index == 0 ? "Tag 1" : "Tag 2",
            index == 0 ? "##RoomHeaderTag1" : "##RoomHeaderTag2", tag, 0x40,
            index == 0 ? RoomMetadataField::kTag1 : RoomMetadataField::kTag2,
            tag_name);
      }
    });
  }

  if (inspector_storage->GetBool(error_id)) {
    ImGui::TextWrapped(
        "Edit not applied. Check that this room is editable and the value "
        "is within the field's supported range. Hover the field for its "
        "range.");
  }

  if (show_core) {
    if (show_all) {
      ImGui::SeparatorText("Room properties");
    }
    const bool horizontal = layout == RoomPropertyLayout::kCoreGraphicsRow;
    if (horizontal) {
      const auto& style = ImGui::GetStyle();
      const float avail_w = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
      const float label_gap =
          std::max(ImGui::GetFontSize() * 0.25f, style.ItemInnerSpacing.x);
      const float field_gap =
          std::max(ImGui::GetFontSize() * 0.55f, style.ItemSpacing.x);
      const float hex2_w =
          ImGui::CalcTextSize("000").x + style.FramePadding.x * 2.0f;
      const float hex3_w =
          ImGui::CalcTextSize("0000").x + style.FramePadding.x * 2.0f;
      const float icon_btn_w = std::max(
          ImGui::GetFrameHeight(),
          ImGui::CalcTextSize(ICON_MD_PALETTE).x + style.FramePadding.x * 2.0f);
      const float palette_extras_w =
          (style.ItemInnerSpacing.x + icon_btn_w) * 2.0f;

      float row_x = 0.0f;
      auto draw_inline_hex = [&](const char* label, const char* id, int value,
                                 int max_value, RoomMetadataField field) {
        const float value_w = max_value > 0xFF ? hex3_w : hex2_w;
        const float extras_w =
            field == RoomMetadataField::kPalette ? palette_extras_w : 0.0f;
        const float item_w =
            ImGui::CalcTextSize(label).x + label_gap + value_w + extras_w;
        if (row_x > 0.0f) {
          if (row_x + field_gap + item_w <= avail_w) {
            ImGui::SameLine(0.0f, field_gap);
            row_x += field_gap;
          } else {
            row_x = 0.0f;
          }
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine(0.0f, label_gap);
        ImGui::SetNextItemWidth(value_w);
        auto target = identity;
        target.element = static_cast<uint64_t>(field);
        target.component = 0;
        if (gui::InputScalarDeferred(id, ImGuiDataType_S32, &value,
                                     max_value > 0xFF ? "%03X" : "%02X",
                                     ImGuiInputTextFlags_CharsHexadecimal,
                                     target)) {
          apply(field, value, 0);
        }
        {
          gui::AutoWidgetScope automation_scope("Dungeon/Workbench");
          gui::AutoRegisterLastItem("input_hex", id + 2, label);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
          const char* description = label;
          if (field == RoomMetadataField::kSpriteset)
            description = "Sprite graphics set";
          else if (field == RoomMetadataField::kFloor1)
            description = "Background 1 floor pattern";
          else if (field == RoomMetadataField::kFloor2)
            description = "Background 2 floor pattern";
          ImGui::SetTooltip(
              "%s (hex 00-%X). Enter or leave the field to apply.", description,
              max_value);
        }
        if (field == RoomMetadataField::kPalette) {
          DrawRoomPaletteSwatchPicker(
              viewer, room, room_id, id,
              [&](int picked) { apply(RoomMetadataField::kPalette, picked); });
          DrawRoomGraphicsKitPicker(viewer, room_id, id);
        }
        row_x += item_w;
      };

      draw_inline_hex("Layout", "##RoomHeaderLayout", room.layout_id(), 0x07,
                      RoomMetadataField::kLayout);
      draw_inline_hex("Blockset", "##RoomHeaderBlockset", room.blockset(), 0x51,
                      RoomMetadataField::kBlockset);
      draw_inline_hex("Floor 1", "##RoomHeaderFloor1", room.floor1(), 0x0F,
                      RoomMetadataField::kFloor1);
      draw_inline_hex("Floor 2", "##RoomHeaderFloor2", room.floor2(), 0x0F,
                      RoomMetadataField::kFloor2);
      draw_inline_hex("Palette", "##RoomHeaderPalette", room.palette(), 0x47,
                      RoomMetadataField::kPalette);
      draw_inline_hex("Spriteset", "##RoomHeaderSpriteset", room.spriteset(),
                      zelda3::kMaxDungeonSpriteset,
                      RoomMetadataField::kSpriteset);
      draw_inline_hex("Message", "##RoomHeaderMessage", room.message_id(),
                      0x0FFF, RoomMetadataField::kMessage);
      if (draw_pit_damage) {
        const float pit_w = ImGui::CalcTextSize("Pit damage").x + label_gap +
                            ImGui::GetFrameHeight() * 2.5f;
        if (row_x > 0.0f && row_x + field_gap + pit_w <= avail_w) {
          ImGui::SameLine(0.0f, field_gap);
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Pit damage");
        ImGui::SameLine(0.0f, label_gap);
        draw_pit_damage();
      }
    } else {
      const float property_width = label_width(
          {"Layout", "Blockset", "Floor 1", "Floor 2", "Palette", "Spriteset"});
      if (ImGui::BeginTable(
              "##WorkbenchRoomGraphics", 4,
              ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        for (int pair = 0; pair < 2; ++pair) {
          ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed,
                                  property_width);
          ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch,
                                  1.0f);
        }
        draw_hex("Layout", "##RoomHeaderLayout", room.layout_id(), 0x07,
                 RoomMetadataField::kLayout);
        draw_hex("Blockset", "##RoomHeaderBlockset", room.blockset(), 0x51,
                 RoomMetadataField::kBlockset);
        draw_hex("Floor 1", "##RoomHeaderFloor1", room.floor1(), 0x0F,
                 RoomMetadataField::kFloor1);
        draw_hex("Floor 2", "##RoomHeaderFloor2", room.floor2(), 0x0F,
                 RoomMetadataField::kFloor2);
        draw_hex("Palette", "##RoomHeaderPalette", room.palette(), 0x47,
                 RoomMetadataField::kPalette);
        draw_hex("Spriteset", "##RoomHeaderSpriteset", room.spriteset(),
                 zelda3::kMaxDungeonSpriteset, RoomMetadataField::kSpriteset);
        ImGui::EndTable();
      }
    }
  }

  if (show_message) {
    if (begin_properties("##WorkbenchRoomMessage", label_width({"Message"}))) {
      draw_hex("Message", "##RoomHeaderMessage", room.message_id(), 0x0FFF,
               RoomMetadataField::kMessage);
      ImGui::EndTable();
    }
  }
  if (show_mechanics) {
    choice_group(
        "##WorkbenchRoomHeader",
        label_width({"Layer 2 type", "Layer 2 mode", "Collision"}), [&] {
          draw_choice("Layer 2 type", "##RoomHeaderBg2",
                      static_cast<int>(room.bg2()), 9, RoomMetadataField::kBg2,
                      GetBg2ModeName);
          draw_choice("Layer 2 mode", "##RoomHeaderEffect", room.effect(), 8,
                      RoomMetadataField::kEffect, GetLayer2ModeName);
          draw_choice("Collision", "##RoomHeaderCollision", room.collision(), 5,
                      RoomMetadataField::kCollision, GetCollisionName);
        });
  }
}

void DungeonCanvasViewer::DisplayObjectInfo(const gui::CanvasRuntime& rt,
                                            const zelda3::RoomObject& object,
                                            int canvas_x, int canvas_y) {
  std::string name = zelda3::ResolveDungeonObjectLabel(
                         object.id_, current_room_id(), project_, rom_)
                         .name;
  std::string info_text;
  if (object.id_ >= 0x100) {
    info_text =
        absl::StrFormat("0x%03X %s (X:%d Y:%d S:0x%02X)", object.id_,
                        name.c_str(), object.x_, object.y_, object.size_);
  } else {
    info_text =
        absl::StrFormat("0x%02X %s (X:%d Y:%d S:0x%02X)", object.id_,
                        name.c_str(), object.x_, object.y_, object.size_);
  }

  gui::DrawText(rt, info_text, canvas_x, canvas_y - 12);
}

absl::Status DungeonCanvasViewer::LoadAndRenderRoomGraphics(int room_id) {
  LOG_DEBUG("[LoadAndRender]", "START room_id=%d", room_id);

  const int room_count =
      rooms_ ? static_cast<int>(rooms_->size()) : zelda3::kNumberOfRooms;
  if (room_id < 0 || room_id >= room_count) {
    LOG_DEBUG("[LoadAndRender]", "ERROR: Invalid room ID");
    return absl::InvalidArgumentError("Invalid room ID");
  }

  if (!rom_ || !rom_->is_loaded()) {
    LOG_DEBUG("[LoadAndRender]", "ERROR: ROM not loaded");
    return absl::FailedPreconditionError("ROM not loaded");
  }

  if (!rooms_) {
    LOG_DEBUG("[LoadAndRender]", "ERROR: Room data not available");
    return absl::FailedPreconditionError("Room data not available");
  }

  auto* room_ptr = rooms_->TryEnsureRoom(room_id);
  if (!room_ptr) {
    LOG_DEBUG("[LoadAndRender]", "ERROR: Room data unavailable");
    return absl::InvalidArgumentError("Invalid room ID");
  }
  auto& room = *room_ptr;
  LOG_DEBUG("[LoadAndRender]", "Got room reference");

  if (!game_data_) {
    LOG_ERROR("[LoadAndRender]", "GameData not available");
    return absl::FailedPreconditionError("GameData not available");
  }
  const auto& dungeon_main = game_data_->palette_groups.dungeon_main;
  if (!dungeon_main.empty()) {
    current_palette_group_id_ =
        static_cast<uint64_t>(room.ResolveDungeonPaletteId());

    const auto& full_palette = dungeon_main[current_palette_group_id_];
    current_palette_group_ = zelda3::BuildDungeonRenderPaletteGroupFromGameData(
        full_palette, game_data_);
    LOG_DEBUG("[LoadAndRender]", "Palette loaded: group_id=%zu",
              current_palette_group_id_);
  }

  LOG_DEBUG("[LoadAndRender]", "Calling room.RenderRoomGraphics()...");
  if (project_wall_kits_ != nullptr) {
    project_wall_kits_->ApplyToRoom(room);
  }
  room.ReloadGraphics(current_entrance_blockset_);
  LOG_DEBUG("[LoadAndRender]",
            "RenderRoomGraphics() complete - room buffers self-contained");

  LOG_DEBUG("[LoadAndRender]", "SUCCESS");
  return absl::OkStatus();
}

void DungeonCanvasViewer::DrawRoomHeader(zelda3::Room& room, int room_id) {
  ImGui::Separator();
  {
    gui::DisabledScope disabled_header(header_read_only_);

    constexpr ImGuiTableFlags kPropsTableFlags =
        ImGuiTableFlags_NoPadOuterX | ImGuiTableFlags_NoBordersInBody;

    if (ImGui::BeginTable("##RoomPropsTable", 2, kPropsTableFlags)) {
      const float nav_col_width = (ImGui::GetFrameHeight() * 4.0f) +
                                  (ImGui::GetStyle().ItemSpacing.x * 3.0f) +
                                  (ImGui::GetStyle().FramePadding.x * 2.0f);
      ImGui::TableSetupColumn("NavCol", ImGuiTableColumnFlags_WidthFixed,
                              nav_col_width);
      ImGui::TableSetupColumn("PropsCol", ImGuiTableColumnFlags_WidthStretch);

      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      DrawRoomNavigation(room_id);
      ImGui::TableNextColumn();
      DrawRoomPropertyTable(room, room_id);

      if (!compact_header_mode_ || show_room_details_) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled(ICON_MD_SELECT_ALL " Select");
        ImGui::TableNextColumn();
        DrawLayerControls(room, room_id);
      }

      ImGui::EndTable();
    }
  }
  if (project_wall_kits_ != nullptr &&
      (!compact_header_mode_ || show_room_details_)) {
    project_wall_kits_->DrawRoomControls(room);
  }
  if (abyss_gbc_ != nullptr && (!compact_header_mode_ || show_room_details_)) {
    abyss_gbc_->DrawRoomControls(room, header_read_only_);
  }
  if ((!compact_header_mode_ || show_room_details_) &&
      ImGui::CollapsingHeader("Destinations##RoomDestinations")) {
    DrawDungeonDestinationEditor(*this);
  }
}

void DungeonCanvasViewer::DrawRoomNavigation(int room_id) {
  if (!room_swap_callback_ && !room_navigation_callback_) {
    return;
  }

  const int room_count =
      rooms_ ? static_cast<int>(rooms_->size()) : zelda3::kNumberOfRooms;
  auto room_if_valid = [room_count](int candidate) -> std::optional<int> {
    if (candidate < 0 || candidate >= room_count) {
      return std::nullopt;
    }
    return candidate;
  };

  const auto north = room_if_valid(
      NeighborRoomId(room_id, zelda3::DoorDirection::North, room_count));
  const auto south = room_if_valid(
      NeighborRoomId(room_id, zelda3::DoorDirection::South, room_count));
  const auto west = room_if_valid(
      NeighborRoomId(room_id, zelda3::DoorDirection::West, room_count));
  const auto east = room_if_valid(
      NeighborRoomId(room_id, zelda3::DoorDirection::East, room_count));

  auto make_tooltip = [&](const std::optional<int>& target,
                          const char* direction) -> std::string {
    if (!target.has_value()) {
      return "";
    }
    return absl::StrFormat(
        "%s: [%03X] %s", direction, *target,
        dungeon_project_labels::GetRoomLabel(project_, *target));
  };

  auto nav_button = [&](const char* id, ImGuiDir dir,
                        const std::optional<int>& target,
                        const std::string& tooltip) {
    const bool enabled = target.has_value();
    bool pressed = false;
    {
      gui::DisabledScope disabled_nav(!enabled);
      pressed = ImGui::ArrowButton(id, dir);
    }
    if (enabled && ImGui::IsItemHovered() && !tooltip.empty()) {
      ImGui::SetTooltip("%s", tooltip.c_str());
    }
    if (pressed && enabled) {
      if (room_swap_callback_) {
        room_swap_callback_(room_id, *target);
      } else if (room_navigation_callback_) {
        room_navigation_callback_(*target);
      }
    }
  };

  gui::IdScope nav_scope(room_id);
  ImGui::BeginGroup();
  nav_button("##RoomNavWest", ImGuiDir_Left, west, make_tooltip(west, "West"));
  ImGui::SameLine();
  nav_button("##RoomNavNorth", ImGuiDir_Up, north,
             make_tooltip(north, "North"));
  ImGui::SameLine();
  nav_button("##RoomNavSouth", ImGuiDir_Down, south,
             make_tooltip(south, "South"));
  ImGui::SameLine();
  nav_button("##RoomNavEast", ImGuiDir_Right, east, make_tooltip(east, "East"));
  ImGui::EndGroup();
}

void DungeonCanvasViewer::DrawRoomPropertyTable(zelda3::Room& room,
                                                int room_id) {
  ImGui::AlignTextToFramePadding();
  ImGui::Text(ICON_MD_TUNE " %03X", room_id);
  if (room.HasUnsavedChanges()) {
    ImGui::SameLine(0, 6);
    ImGui::TextColored(gui::ConvertColorToImVec4(
                           gui::ThemeManager::Get().GetCurrentTheme().warning),
                       ICON_MD_EDIT " Pending");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr(
          "Room changes are pending in the editor. Apply Room writes them to "
          "the loaded ROM buffer."));
    }
  }
  ImGui::SameLine();

  if (pin_callback_) {
    if (gui::ThemedIconButton(ICON_MD_PUSH_PIN,
                              is_pinned_ ? "Unpin Room" : "Pin Room",
                              gui::ScaledSize(30.0f, 30.0f), is_pinned_)) {
      pin_callback_(!is_pinned_);
    }
    ImGui::SameLine();
  }

  if (gui::ThemedIconButton(
          show_room_details_ ? ICON_MD_EXPAND_LESS : ICON_MD_EXPAND_MORE,
          show_room_details_ ? "Hide Details" : "Show Details")) {
    show_room_details_ = !show_room_details_;
  }
  ImGui::SameLine();
  DrawRecentRoomBreadcrumbs(room_id);

  DrawDungeonRoomPropertyFields(*this, room, room_id,
                                RoomPropertyLayout::kCompact);

  if (show_room_details_) {
    ImGui::TextDisabled(tr("Floor: %d | Effect: %d | Tag1: %d | Tag2: %d"),
                        room.floor1(), room.effect(), room.tag1(), room.tag2());
    if (ImGui::CollapsingHeader(tr("Chest contents"))) {
      DrawDungeonChestEditor(room_id, room, *this);
    }
  }
}

void DungeonCanvasViewer::DrawRecentRoomBreadcrumbs(int room_id) {
  if (!CanNavigateRooms() || recently_visited_rooms_.size() <= 1) {
    return;
  }

  int rendered = 0;
  {
    gui::IdScope recent_scope("RecentRooms");
    ImGui::TextDisabled(ICON_MD_HISTORY);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Recently visited rooms"));
    }

    for (int recent_room : recently_visited_rooms_) {
      if (recent_room == room_id) {
        continue;
      }
      ImGui::SameLine(0, 3);
      const std::string button_label =
          absl::StrFormat("%03X##RecentRoom%d", recent_room, rendered);
      if (ImGui::SmallButton(button_label.c_str())) {
        NavigateToRoom(recent_room);
        TriggerChangePing();
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "[%03X] %s", recent_room,
            dungeon_project_labels::GetRoomLabel(project_, recent_room)
                .c_str());
      }
      ++rendered;
    }
  }
  if (rendered > 0) {
    ImGui::SameLine();
  }
}

void DungeonCanvasViewer::DrawCompactLayerToggles(int room_id) {
  DrawDungeonLayerControls(*this, room_id, ImGui::GetFrameHeight());
  ImGui::SameLine();
  if (ImGui::Button(tr("View")))
    ImGui::OpenPopup("##RoomViewOptions");
  if (ImGui::BeginPopup("##RoomViewOptions")) {
    DrawDungeonOverlayControls(*this);
    ImGui::Separator();
    DrawPlanArtMenuItem(room_id);
    ImGui::EndPopup();
  }
  DrawRoomStateSwitcher(room_id);
  ImGui::SameLine();
  DrawDungeonAnimationControls(*this);
}

void DungeonCanvasViewer::DrawLayerControls(zelda3::Room& /*room*/,
                                            int room_id) {
  auto& interaction = object_interaction_;

  interaction.SetLayersMerged(GetRoomLayerManager(room_id).AreLayersMerged());
  int current_filter = interaction.GetLayerFilter();

  auto radio = [&](const char* label, int filter) {
    if (ImGui::RadioButton(label, current_filter == filter)) {
      interaction.SetLayerFilter(filter);
    }
    ImGui::SameLine();
  };

  radio("All", ObjectSelection::kLayerAll);
  radio("L1", ObjectSelection::kLayer1);
  radio("L2", ObjectSelection::kLayer2);
  radio("L3", ObjectSelection::kLayer3);
}

}  // namespace yaze::editor
