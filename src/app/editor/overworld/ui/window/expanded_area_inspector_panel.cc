#include "app/editor/overworld/ui/window/expanded_area_inspector_panel.h"

#include <algorithm>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/canvas/overworld_collision_overlay.h"
#include "app/editor/overworld/maps/overworld_property_edit.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_collision_audit.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::editor {
namespace {

const char* WorldLabel(int map_id) {
  if (map_id < 0x40) {
    return "Light World";
  }
  if (map_id < 0x80) {
    return "Dark World";
  }
  if (map_id < 0xA0) {
    return "Special OW";
  }
  return "Expanded Tail ($A0-$BF)";
}

constexpr const char* kAreaSizeLabels[] = {"Small (1x1)", "Large (2x2)",
                                           "Wide (2x1)", "Tall (1x2)"};

}  // namespace

void ExpandedAreaInspectorPanel::DrawAreaPropertiesSection(
    OverworldEditor& editor, int map_id) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  auto& overworld = editor.overworld();
  const auto* map = overworld.overworld_map(map_id);
  if (map == nullptr) {
    ImGui::TextDisabled("Map $%02X is not materialized.", map_id);
    return;
  }

  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_TUNE " Area $%02X Properties (%s)", map_id,
                     WorldLabel(map_id));

  const int parent_id = map->parent();
  const bool is_child = (parent_id != map_id);
  if (is_child) {
    ImGui::TextColored(
        static_cast<ImVec4>(theme.warning),
        "Child screen of Parent $%02X (game renders parent settings)",
        parent_id);
    ImGui::SameLine();
    if (ImGui::SmallButton("Jump to Parent")) {
      editor.JumpToMap(parent_id);
    }
  } else {
    ImGui::TextDisabled("Area Root (Parent $%02X)  |  Native Flags $%02X",
                        parent_id, map->native_appearance_flags());
  }

  // Quick range jump buttons for Light / Dark / Special / Tail maps.
  if (ImGui::SmallButton("LW $00")) {
    editor.JumpToMap(0x00);
  }
  ImGui::SameLine();
  if (ImGui::SmallButton("DW $40")) {
    editor.JumpToMap(0x40);
  }
  ImGui::SameLine();
  if (ImGui::SmallButton("Spec $80")) {
    editor.JumpToMap(0x80);
  }
  if (overworld.inspected_map_count() > 0xA0) {
    ImGui::SameLine();
    if (ImGui::SmallButton("Tail $A0")) {
      editor.JumpToMap(0xA0);
    }
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_REFRESH " Refresh")) {
    editor.RefreshAreaDisplay(map_id);
    if (auto* ov = editor.collision_overlay()) {
      ov->InvalidateMap(map_id);
    }
  }

  auto apply_edit = [&](OverworldPropertyField field, int new_val,
                        const char* label) {
    OverworldPropertyEdit edit;
    edit.map_id = map_id;
    edit.field = field;
    edit.value = new_val;
    const auto st = editor.ApplyMapPropertyEdit(edit);
    if (st.ok()) {
      last_status_ = absl::StrFormat("Updated %s on Map $%02X -> $%02X", label,
                                     map_id, new_val);
      last_status_is_error_ = false;
      if (auto* ov = editor.collision_overlay()) {
        ov->InvalidateMap(map_id);
      }
    } else {
      last_status_ = std::string(st.message());
      last_status_is_error_ = true;
    }
  };

  ImGui::Spacing();
  if (ImGui::BeginTable("##ExpandedAreaProps", 2,
                        ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Prop", ImGuiTableColumnFlags_WidthFixed, 132.0f);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

    // Main Palette (supports extended >= $06 palettes).
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted("Main Palette");
    ImGui::TableSetColumnIndex(1);
    int main_pal = static_cast<int>(map->main_palette());
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputInt("##MainPal", &main_pal, 1, 4)) {
      main_pal = std::clamp(main_pal, 0, 255);
      apply_edit(OverworldPropertyField::kMainPalette, main_pal,
                 "Main Palette");
    }

    // Area Palette Set.
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted("Area Palette");
    ImGui::TableSetColumnIndex(1);
    int area_pal = static_cast<int>(map->area_palette());
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputInt("##AreaPal", &area_pal, 1, 4)) {
      area_pal = std::clamp(area_pal, 0, 255);
      apply_edit(OverworldPropertyField::kAreaPalette, area_pal,
                 "Area Palette");
    }

    // Area Graphics Group.
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted("Area Graphics");
    ImGui::TableSetColumnIndex(1);
    int area_gfx = static_cast<int>(map->area_graphics());
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputInt("##AreaGfx", &area_gfx, 1, 4)) {
      area_gfx = std::clamp(area_gfx, 0, 255);
      apply_edit(OverworldPropertyField::kAreaGraphics, area_gfx,
                 "Area Graphics");
    }

    // Animated GFX.
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted("Animated GFX");
    ImGui::TableSetColumnIndex(1);
    int anim_gfx = static_cast<int>(map->animated_gfx());
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputInt("##AnimGfx", &anim_gfx, 1, 4)) {
      anim_gfx = std::clamp(anim_gfx, 0, 255);
      apply_edit(OverworldPropertyField::kAnimatedGraphics, anim_gfx,
                 "Animated GFX");
    }

    // Subscreen Overlay ($0000..$00FF; $00FF = None).
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted("Subscreen Overlay");
    ImGui::TableSetColumnIndex(1);
    int overlay_id = static_cast<int>(map->subscreen_overlay());
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputInt("##SubscreenOv", &overlay_id, 1, 16,
                        ImGuiInputTextFlags_CharsHexadecimal)) {
      overlay_id = std::clamp(overlay_id, 0, 0xFF);
      apply_edit(OverworldPropertyField::kSubscreenOverlay, overlay_id,
                 "Subscreen Overlay");
    }

    // Area Size.
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted("Area Size");
    ImGui::TableSetColumnIndex(1);
    int area_size = static_cast<int>(map->area_size());
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::Combo("##AreaSize", &area_size, kAreaSizeLabels, 4)) {
      apply_edit(OverworldPropertyField::kAreaSize, area_size, "Area Size");
    }

    ImGui::EndTable();
  }
}

void ExpandedAreaInspectorPanel::DrawCollisionAuditSection(
    OverworldEditor& editor, int map_id) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  auto* overlay = editor.collision_overlay();
  if (overlay == nullptr) {
    ImGui::TextDisabled("Collision overlay unavailable.");
    return;
  }

  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_LAYERS " Collision, Seams & Entrances");

  bool vis = overlay->visible();
  if (ImGui::Checkbox("Show Collision Overlay", &vis)) {
    overlay->set_visible(vis);
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_REFRESH " Re-Audit")) {
    overlay->InvalidateCache();
  }

  bool cur_only = overlay->current_map_only();
  if (ImGui::Checkbox("Current Map Only", &cur_only)) {
    overlay->set_current_map_only(cur_only);
  }
  ImGui::SameLine();
  bool show_heat = overlay->show_heatmap();
  if (ImGui::Checkbox("Heatmap", &show_heat)) {
    overlay->set_show_heatmap(show_heat);
  }
  ImGui::SameLine();
  bool show_st = overlay->show_stairs_highlight();
  if (ImGui::Checkbox("Stairs $22", &show_st)) {
    overlay->set_show_stairs_highlight(show_st);
  }

  bool show_413 = overlay->show_record413_markers();
  if (ImGui::Checkbox("record413", &show_413)) {
    overlay->set_show_record413_markers(show_413);
  }
  ImGui::SameLine();
  bool show_seams = overlay->show_seam_mismatches();
  if (ImGui::Checkbox("Seams", &show_seams)) {
    overlay->set_show_seam_mismatches(show_seams);
  }
  ImGui::SameLine();
  bool show_ep = overlay->show_endpoint_pins();
  if (ImGui::Checkbox("Entrances", &show_ep)) {
    overlay->set_show_endpoint_pins(show_ep);
  }

  float opacity = overlay->opacity();
  ImGui::SetNextItemWidth(160.0f);
  if (ImGui::SliderFloat("Opacity", &opacity, 0.10f, 0.80f, "%.2f")) {
    overlay->set_opacity(opacity);
  }

  const auto& audit =
      overlay->GetOrComputeAudit(editor.overworld(), editor.rom(), map_id);
  if (!audit.valid) {
    ImGui::TextColored(static_cast<ImVec4>(theme.error), "%s",
                       audit.error.c_str());
    return;
  }

  ImGui::TextDisabled("Walkable: %d | Stairs $22: %d | Water: %d | Solid: %d",
                      audit.walkable_tiles, audit.stairs_tiles,
                      audit.water_tiles, audit.solid_tiles);
  ImGui::Text("record413 Overrides: %d tile(s) (%d unique Tile16s)",
              audit.semantic_override_tiles, audit.record413_entries_on_map);

  // Seam Mismatches list.
  const std::string seam_hdr =
      absl::StrFormat("Neighbor Seam Mismatches (%zu)###SeamMismatches",
                      audit.seam_mismatches.size());
  if (ImGui::CollapsingHeader(seam_hdr.c_str(),
                              audit.seam_mismatches.empty()
                                  ? ImGuiTreeNodeFlags_None
                                  : ImGuiTreeNodeFlags_DefaultOpen)) {
    if (audit.seam_mismatches.empty()) {
      ImGui::TextColored(static_cast<ImVec4>(theme.success),
                         ICON_MD_CHECK_CIRCLE
                         " No walkable/solid seam mismatches on Map $%02X.",
                         map_id);
    } else if (ImGui::BeginChild("##SeamList", ImVec2(0.0f, 120.0f),
                                 ImGuiChildFlags_Borders)) {
      for (size_t i = 0; i < audit.seam_mismatches.size(); ++i) {
        const auto& m = audit.seam_mismatches[i];
        gui::IdScope row(static_cast<int>(i));
        if (ImGui::Selectable(m.description.c_str())) {
          editor.LocateOverworldTile(m.map_id, m.world_x, m.world_y);
        }
      }
      ImGui::EndChild();
    }
  }

  // Entrance & Exit standing-tile audit list.
  const std::string ep_hdr = absl::StrFormat(
      "Entrances & Exits (%zu total, %d blocked)###EndpointAudits",
      audit.endpoint_audits.size(), audit.blocked_endpoints);
  if (ImGui::CollapsingHeader(ep_hdr.c_str(),
                              audit.blocked_endpoints > 0
                                  ? ImGuiTreeNodeFlags_DefaultOpen
                                  : ImGuiTreeNodeFlags_None)) {
    if (audit.endpoint_audits.empty()) {
      ImGui::TextDisabled("No entrances or exits placed on Map $%02X.", map_id);
    } else if (ImGui::BeginChild("##EndpointList", ImVec2(0.0f, 140.0f),
                                 ImGuiChildFlags_Borders)) {
      for (size_t i = 0; i < audit.endpoint_audits.size(); ++i) {
        const auto& ep = audit.endpoint_audits[i];
        gui::IdScope row(static_cast<int>(i));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ep.blocked ? static_cast<ImVec4>(theme.error)
                                         : static_cast<ImVec4>(theme.success));
        if (ImGui::Selectable(ep.summary.c_str())) {
          editor.LocateOverworldTile(ep.map_id, ep.world_x, ep.world_y);
        }
        ImGui::PopStyleColor();
      }
      ImGui::EndChild();
    }
  }
}

void ExpandedAreaInspectorPanel::Draw(bool* p_open) {
  (void)p_open;
  auto* ow_editor = CurrentOverworldEditor();
  if (ow_editor == nullptr || !ow_editor->overworld().is_loaded()) {
    ImGui::TextDisabled(
        "Open an Overworld ROM to inspect expanded areas & collision.");
    return;
  }

  gui::IdScope panel_id("ExpandedAreaInspectorPanel");
  const int map_id = ow_editor->current_map_id();
  DrawAreaPropertiesSection(*ow_editor, map_id);
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  DrawCollisionAuditSection(*ow_editor, map_id);

  if (!last_status_.empty()) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    ImGui::Separator();
    ImGui::TextColored(last_status_is_error_
                           ? static_cast<ImVec4>(theme.error)
                           : static_cast<ImVec4>(theme.success),
                       "%s", last_status_.c_str());
  }
}

REGISTER_PANEL(ExpandedAreaInspectorPanel);

}  // namespace yaze::editor
