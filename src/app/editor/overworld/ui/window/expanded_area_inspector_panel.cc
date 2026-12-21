#include "app/editor/overworld/ui/window/expanded_area_inspector_panel.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/canvas/overworld_collision_overlay.h"
#include "app/editor/overworld/maps/overworld_property_edit.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "app/editor/registry/content_registry.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_collision_audit.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::editor {
namespace {

void DrawOracleContacts(OverworldEditor& editor,
                        OverworldCollisionOverlay& overlay,
                        const zelda3::OverworldMapCollisionAudit& audit) {
  auto& focus = overlay.contact();
  if (!focus.oracle || !audit.valid || audit.map_id >= 0xc0 ||
      editor.is_lyra_preview() || editor.IsProjectTerrainMap(audit.map_id) ||
      !ImGui::CollapsingHeader("Oracle terrain",
                               ImGuiTreeNodeFlags_DefaultOpen))
    return;
  const int page = audit.map_id;
  const auto* map = editor.overworld().overworld_map(page);
  if (!map)
    return;
  const int parent = map->parent();
  if (focus.pinned && !focus.OnPage(page)) {
    ImGui::Text("Pinned on $%02X (%d, %d)", focus.page, focus.cell % 32,
                focus.cell / 32);
    if (ImGui::SmallButton("Return to pinned page")) {
      editor.JumpToMap(focus.page);
      return;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Unpin"))
      focus.pinned = false;
    if (focus.pinned)
      return;
  }
  const auto* label =
      focus.filter < 0
          ? nullptr
          : zelda3::OracleContactName(static_cast<uint8_t>(focus.filter));
  const std::string preview =
      focus.filter < 0 ? "Find a behavior"
                       : absl::StrFormat("$%02X  %s", focus.filter,
                                         label ? label : "Tile type");
  if (ImGui::BeginCombo("Highlight", preview.c_str())) {
    if (ImGui::Selectable("Clear highlights", focus.filter < 0))
      focus.filter = -1;
    for (int id :
         {0x64, 0x65, 0x22, 0x20, 0x08, 0x09, 0x6c, 0x6d, 0x6e, 0x6f}) {
      const auto choice =
          absl::StrFormat("$%02X  %s", id, zelda3::OracleContactName(id));
      if (ImGui::Selectable(choice.c_str(), focus.filter == id)) {
        focus.filter = id;
        overlay.set_visible(true);
      }
    }
    ImGui::EndCombo();
  }
  if (focus.filter >= 0) {
    int count = 0, first = -1, next = -1;
    for (int i = 0; i < 1024; ++i) {
      const auto& c = audit.cells[i];
      if (!focus.Contains(c))
        continue;
      ++count;
      if (first < 0)
        first = i;
      if (next < 0 && (!focus.OnPage(page) || i > focus.cell))
        next = i;
    }
    ImGui::Text("%d matching cells on $%02X", count, page);
    if (count) {
      ImGui::SameLine();
      if (ImGui::SmallButton("Next match")) {
        focus.page = page;
        focus.cell = next < 0 ? first : next;
        focus.pinned = true;
        overlay.set_visible(true);
      }
    }
    if (ImGui::SmallButton("Find on next page")) {
      const int total = std::min(
          0xc0, static_cast<int>(editor.overworld().inspected_map_count()));
      focus.skipped = 0;
      for (int delta = 1; delta < total; ++delta) {
        const int other = (page + delta) % total;
        if (other >= editor.DisplayedMapCount() ||
            editor.IsProjectTerrainMap(other) ||
            !editor.overworld().overworld_map(other)) {
          ++focus.skipped;
          continue;
        }
        const auto& result =
            overlay.GetOrComputeAudit(editor.overworld(), editor.rom(), other);
        if (!result.valid) {
          ++focus.skipped;
          continue;
        }
        for (int i = 0; i < 1024; ++i) {
          if (!focus.Contains(result.cells[i]))
            continue;
          focus.page = other;
          focus.cell = i;
          focus.pinned = true;
          overlay.set_visible(true);
          editor.JumpToMap(other);
          return;
        }
      }
      ImGui::OpenPopup("Contact search");
    }
    if (ImGui::BeginPopup("Contact search")) {
      ImGui::Text("No other matching pages found. %d unavailable.",
                  focus.skipped);
      ImGui::EndPopup();
    }
  }
  if (!focus.OnPage(page)) {
    ImGui::TextWrapped(
        "Enable the overlay and hover a cell on this page, or find a behavior "
        "above.");
    return;
  }
  const auto& c = audit.cells[focus.cell];
  ImGui::Text("$%02X  (%d, %d)   Tile16 $%03X", page, focus.cell % 32,
              focus.cell / 32, c.tile16_id);
  ImGui::SameLine();
  ImGui::Checkbox("Pin", &focus.pinned);
  if (!c.resolved) {
    ImGui::TextDisabled("Missing Tile16 definition.");
    return;
  }
  if (c.has_semantic_override)
    ImGui::TextDisabled("Page-local definition");
  const auto& shared = editor.overworld().all_tiles_types();
  bool portal = false, passage = false, vine = false;
  constexpr const char* corners[] = {"TL", "TR", "BL", "BR"};
  for (int q = 0; q < 4; ++q) {
    const auto id = c.tile8_ids[q];
    const auto type = c.quad_tile_types[q];
    const auto* name = zelda3::OracleContactName(type);
    const auto row = absl::StrFormat(
        "%s  $%03X   $%02X  %s", corners[q], id, type,
        name ? name
             : zelda3::OverworldCollisionCategoryName(c.quad_categories[q]));
    if (ImGui::Selectable(row.c_str(), focus.Matches(type))) {
      focus.filter = type;
      overlay.set_visible(true);
    }
    const auto index = zelda3::OracleContactIndex(id);
    if (id != index)
      ImGui::TextDisabled("     Contact index $%03X", index);
    if (index < shared.size() && shared[index] != type)
      ImGui::TextDisabled("     Shared type $%02X", shared[index]);
    portal |= type == 0x64;
    passage |= type == 0x65;
    vine |= zelda3::IsCrenelVine(parent, id, focus.vine_rule);
  }
  if (vine)
    ImGui::TextWrapped("Red Rock vine · Outdoor rule from project source.");
  if (parent == 0x23 || parent == 0x2e || page >= 0x80)
    ImGui::TextWrapped(
        "Sheet values only. Area scripts may change contact in game.");
  if (portal)
    ImGui::TextWrapped(
        "Shrink / grow contact. Check the area's registered portal coordinates "
        "before moving or copying it.");
  if (passage)
    ImGui::TextWrapped("%s",
                       zelda3::OraclePassageShape(c.quad_tile_types)
                           ? "Passage shape accepts Minish and Moosh. Solid "
                             "corners still block."
                           : "Mixed collision fails the Minish passage check.");
  const bool editable = c.tile16_id < editor.EditableTile16Count();
  ImGui::BeginDisabled(!editable);
  if (ImGui::Button("Use as brush")) {
    editor.RequestTile16Selection(c.tile16_id);
    if (editor.current_tile16_id() == c.tile16_id)
      editor.SetEditingMode(EditingMode::DRAW_TILE);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button("Inspect uses"))
    editor.OpenTile16InventoryManager(c.tile16_id);
  ImGui::TextDisabled("Picking a brush leaves shared collision unchanged.");
}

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

  editor.DrawQuestControls(map_id);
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

  const float prop_col_w = std::max(gui::ScaledPx(132.0f),
                                    ImGui::CalcTextSize("Animated Graphics").x +
                                        ImGui::GetStyle().CellPadding.x * 2.0f +
                                        gui::ScaledPx(12.0f));
  const auto label_with_tip = [](const char* label, const char* tip) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    if (tip && ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tip);
    }
  };

  ImGui::Spacing();
  if (ImGui::CollapsingHeader("Map", ImGuiTreeNodeFlags_DefaultOpen)) {
    if (ImGui::BeginTable("##ExpandedAreaMapProps", 2,
                          ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("Prop", ImGuiTableColumnFlags_WidthFixed,
                              prop_col_w);
      ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      label_with_tip("World / Screen",
                     "Overworld world segment and current screen ID.");
      ImGui::TableSetColumnIndex(1);
      ImGui::Text("%s · $%02X", WorldLabel(map_id), map_id);

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      label_with_tip(
          "Parent Area",
          "Multi-screen areas inherit graphics, palette, and layout from "
          "their parent screen.");
      ImGui::TableSetColumnIndex(1);
      if (is_child) {
        ImGui::Text("$%02X (child)", parent_id);
      } else {
        ImGui::Text("$%02X (root)", parent_id);
      }

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      label_with_tip(
          "Area Size",
          "Controls screen footprint: Small (1x1), Large (2x2), Wide (2x1), "
          "or Tall (1x2). Wide/Tall require ZSCustomOverworld v3+.");
      ImGui::TableSetColumnIndex(1);
      int area_size = static_cast<int>(map->area_size());
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::Combo("##AreaSize", &area_size, kAreaSizeLabels, 4)) {
        apply_edit(OverworldPropertyField::kAreaSize, area_size, "Area Size");
      }

      ImGui::EndTable();
    }
  }

  if (ImGui::CollapsingHeader("Graphics & Palette",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    if (ImGui::BeginTable("##ExpandedAreaGfxProps", 2,
                          ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("Prop", ImGuiTableColumnFlags_WidthFixed,
                              prop_col_w);
      ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      label_with_tip(
          "Main Palette",
          "Shared world palette bank (supports extended Oracle banks >= 6). "
          "Controls base grass, water, and cliff ramps.");
      ImGui::TableSetColumnIndex(1);
      int main_pal = static_cast<int>(map->main_palette());
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::InputInt("##MainPal", &main_pal, 1, 4)) {
        main_pal = std::clamp(main_pal, 0, 255);
        apply_edit(OverworldPropertyField::kMainPalette, main_pal,
                   "Main Palette");
      }

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      label_with_tip(
          "Area Palette",
          "Aux palette set for trees, roofs, rocks, and regional accents.");
      ImGui::TableSetColumnIndex(1);
      int area_pal = static_cast<int>(map->area_palette());
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::InputInt("##AreaPal", &area_pal, 1, 4)) {
        area_pal = std::clamp(area_pal, 0, 255);
        apply_edit(OverworldPropertyField::kAreaPalette, area_pal,
                   "Area Palette");
      }

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      label_with_tip(
          "Area Graphics",
          "Overworld GFX group loaded for this area's terrain sheets.");
      ImGui::TableSetColumnIndex(1);
      int area_gfx = static_cast<int>(map->area_graphics());
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::InputInt("##AreaGfx", &area_gfx, 1, 4)) {
        area_gfx = std::clamp(area_gfx, 0, 255);
        apply_edit(OverworldPropertyField::kAreaGraphics, area_gfx,
                   "Area Graphics");
      }

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      label_with_tip(
          "Animated Graphics",
          "Animated tile sheet (water, flowers, waterfalls). Requires "
          "ZSCustomOverworld v3+.");
      ImGui::TableSetColumnIndex(1);
      int anim_gfx = static_cast<int>(map->animated_gfx());
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::InputInt("##AnimGfx", &anim_gfx, 1, 4)) {
        anim_gfx = std::clamp(anim_gfx, 0, 255);
        apply_edit(OverworldPropertyField::kAnimatedGraphics, anim_gfx,
                   "Animated Graphics");
      }

      ImGui::EndTable();
    }
  }

  const int cur_overlay_id = static_cast<int>(map->subscreen_overlay());
  const std::string subscreen_hdr =
      cur_overlay_id == 0xFF
          ? "Subscreen & Overlays (None)###SubscreenOverlaySection"
          : absl::StrFormat(
                "Subscreen & Overlays ($%02X)###SubscreenOverlaySection",
                cur_overlay_id);
  if (ImGui::TreeNode(subscreen_hdr.c_str())) {
    if (ImGui::BeginTable("##ExpandedAreaOverlayProps", 2,
                          ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("Prop", ImGuiTableColumnFlags_WidthFixed,
                              prop_col_w);
      ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      label_with_tip("Overlay Map ID",
                     "Special area map ($80-$9F) drawn behind or over terrain "
                     "(hex; $FF disables the layer).");
      ImGui::TableSetColumnIndex(1);
      int overlay_id = cur_overlay_id;
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::InputInt("##SubscreenOv", &overlay_id, 1, 16,
                          ImGuiInputTextFlags_CharsHexadecimal)) {
        overlay_id = std::clamp(overlay_id, 0, 0xFF);
        apply_edit(OverworldPropertyField::kSubscreenOverlay, overlay_id,
                   "Subscreen Overlay");
      }

      ImGui::EndTable();
    }
    ImGui::TreePop();
  }

  if (ImGui::TreeNode("Advanced / Flags")) {
    if (ImGui::BeginTable("##ExpandedAreaAdvProps", 2,
                          ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("Prop", ImGuiTableColumnFlags_WidthFixed,
                              prop_col_w);
      ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      label_with_tip(
          "Native Flags",
          "OOSOW192 per-screen appearance flags (read-only readout; edit in "
          "Map Properties).");
      ImGui::TableSetColumnIndex(1);
      ImGui::Text("$%02X", map->native_appearance_flags());

      ImGui::EndTable();
    }
    ImGui::TreePop();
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

  if (ImGui::BeginTable("##CollisionOverlayToggles", 3,
                        ImGuiTableFlags_SizingStretchSame)) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    bool cur_only = overlay->current_map_only();
    if (ImGui::Checkbox("Current Map", &cur_only)) {
      overlay->set_current_map_only(cur_only);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Limit the collision overlay to the selected map.");
    }
    ImGui::TableSetColumnIndex(1);
    bool show_heat = overlay->show_heatmap();
    if (ImGui::Checkbox("Heatmap", &show_heat)) {
      overlay->set_show_heatmap(show_heat);
    }
    ImGui::TableSetColumnIndex(2);
    bool show_st = overlay->show_stairs_highlight();
    if (ImGui::Checkbox("Stairs $22", &show_st)) {
      overlay->set_show_stairs_highlight(show_st);
    }

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    bool show_413 = overlay->show_record413_markers();
    if (ImGui::Checkbox("record413", &show_413)) {
      overlay->set_show_record413_markers(show_413);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Highlight tiles with page-local collision semantic overrides.");
    }
    ImGui::TableSetColumnIndex(1);
    bool show_seams = overlay->show_seam_mismatches();
    if (ImGui::Checkbox("Seams", &show_seams)) {
      overlay->set_show_seam_mismatches(show_seams);
    }
    ImGui::TableSetColumnIndex(2);
    bool show_ep = overlay->show_endpoint_pins();
    if (ImGui::Checkbox("Entrances", &show_ep)) {
      overlay->set_show_endpoint_pins(show_ep);
    }
    ImGui::EndTable();
  }

  float opacity = overlay->opacity();
  ImGui::SetNextItemWidth(
      std::min(gui::ScaledPx(160.0f),
               std::max(gui::ScaledPx(90.0f),
                        ImGui::GetContentRegionAvail().x * 0.45f)));
  if (ImGui::SliderFloat("Opacity", &opacity, 0.10f, 0.80f, "%.2f")) {
    overlay->set_opacity(opacity);
  }
  ImGui::SameLine();
  bool show_hover_tip = overlay->show_hover_tooltip();
  if (ImGui::Checkbox("Hover Details##CollisionOverlayHover",
                      &show_hover_tip)) {
    overlay->set_show_hover_tooltip(show_hover_tip);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Show tile collision tooltip on hover (Alt peeks)");
  }

  const auto& audit =
      overlay->GetOrComputeAudit(editor.overworld(), editor.rom(), map_id);
  if (!audit.valid) {
    ImGui::TextColored(static_cast<ImVec4>(theme.error), "%s",
                       audit.error.c_str());
    return;
  }
  DrawOracleContacts(editor, *overlay, audit);
  if (editor.current_map_id() != map_id)
    return;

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
    } else if (ImGui::BeginChild("##SeamList",
                                 ImVec2(0.0f, gui::ScaledPx(120.0f)),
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
    } else if (ImGui::BeginChild("##EndpointList",
                                 ImVec2(0.0f, gui::ScaledPx(140.0f)),
                                 ImGuiChildFlags_Borders)) {
      for (size_t i = 0; i < audit.endpoint_audits.size(); ++i) {
        const auto& ep = audit.endpoint_audits[i];
        gui::IdScope row(static_cast<int>(i));
        gui::StyleColorGuard text_color(
            ImGuiCol_Text, ep.blocked ? theme.error : theme.success);
        if (ImGui::Selectable(ep.summary.c_str())) {
          editor.LocateOverworldTile(ep.map_id, ep.world_x, ep.world_y);
        }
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
  if (ow_editor->IsMinishWorldActive()) {
    ImGui::TextWrapped(
        "Minish World uses a separate terrain document. Switch to the "
        "overworld to inspect its collision.");
    return;
  }
  if (auto* ov = ow_editor->collision_overlay()) {
    ov->SyncRulesWithProject(ow_editor->project()
                                 ? ow_editor->project()
                                 : ContentRegistry::Context::current_project());
    ov->SyncGeneration(ow_editor->tile16_usage_snapshot().generation);
  }
  const int map_id = ow_editor->current_map_id();
  DrawAreaPropertiesSection(*ow_editor, map_id);
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  DrawCollisionAuditSection(*ow_editor, map_id);
  ImGui::Spacing();
  DrawCollisionRulesSection(*ow_editor);

  if (!last_status_.empty()) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    ImGui::Separator();
    ImGui::TextColored(last_status_is_error_
                           ? static_cast<ImVec4>(theme.error)
                           : static_cast<ImVec4>(theme.success),
                       "%s", last_status_.c_str());
  }
}

void ExpandedAreaInspectorPanel::DrawCollisionRulesSection(
    OverworldEditor& editor) {
  auto* overlay = editor.collision_overlay();
  if (overlay == nullptr) {
    return;
  }
  auto& rules = overlay->mutable_rules();

  if (synced_rules_path_ != overlay->rules_path()) {
    synced_rules_path_ = overlay->rules_path();
    const size_t n =
        std::min(synced_rules_path_.size(), rules_path_buf_.size() - 1);
    std::memcpy(rules_path_buf_.data(), synced_rules_path_.data(), n);
    rules_path_buf_[n] = '\0';
  }

  const int override_count = rules.CustomOverrideCount();
  const std::string hdr = absl::StrFormat(
      ICON_MD_PALETTE
      " Color Legend & Collision Rules (%d custom)###CollisionRulesHeader",
      override_count);
  if (!ImGui::CollapsingHeader(hdr.c_str())) {
    return;
  }

  // 1. Live Color Legend (editable RGBA swatches for all 9 active categories).
  ImGui::TextDisabled("Collision Heatmap Colors (live):");
  if (ImGui::BeginTable("##CollisionColorLegend", 3,
                        ImGuiTableFlags_SizingStretchSame)) {
    for (int i = 0; i < 9; ++i) {
      if (i % 3 == 0) {
        ImGui::TableNextRow();
      }
      ImGui::TableSetColumnIndex(i % 3);
      gui::IdScope col_id(i);
      const auto cat = static_cast<zelda3::OverworldCollisionCategory>(i);
      auto& rgba = rules.category_colors[static_cast<size_t>(i)];
      ImGui::ColorEdit4("##Swatch", rgba.data(),
                        ImGuiColorEditFlags_NoInputs |
                            ImGuiColorEditFlags_NoLabel |
                            ImGuiColorEditFlags_AlphaPreviewHalf);
      ImGui::SameLine();
      ImGui::TextUnformatted(zelda3::OverworldCollisionCategoryName(cat));
    }
    ImGui::EndTable();
  }

  // 2. Seam Detection Rules.
  ImGui::Spacing();
  ImGui::TextDisabled("Seam Mismatch Rules:");
  bool dirty = false;
  dirty |= ImGui::Checkbox("Walkable <-> Solid", &rules.flag_walkable_vs_solid);
  ImGui::SameLine();
  dirty |= ImGui::Checkbox("Water <-> Solid", &rules.flag_water_vs_solid);
  ImGui::SameLine();
  dirty |= ImGui::Checkbox("Ledge Edges", &rules.flag_ledge_mismatches);
  if (dirty) {
    overlay->InvalidateCache();
  }

  // 3. TileType ($00..$FF) Reclassifier.
  ImGui::Spacing();
  ImGui::TextDisabled("Audit category only · game collision stays unchanged");
  ImGui::SetNextItemWidth(std::max(gui::ScaledPx(92.0f),
                                   ImGui::CalcTextSize("FF").x +
                                       ImGui::GetStyle().FramePadding.x * 2.0f +
                                       gui::ScaledPx(18.0f)));
  if (ImGui::InputInt("TileType##HexByte", &selected_tile_type_byte_, 1, 16,
                      ImGuiInputTextFlags_CharsHexadecimal)) {
    selected_tile_type_byte_ = std::clamp(selected_tile_type_byte_, 0, 0xFF);
  }
  const uint8_t tt = static_cast<uint8_t>(selected_tile_type_byte_);
  const auto cur_cat = rules.Classify(tt);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::BeginCombo("##TileTypeCategory",
                        zelda3::OverworldCollisionCategoryName(cur_cat))) {
    for (int i = 0; i < 9; ++i) {
      const auto candidate = static_cast<zelda3::OverworldCollisionCategory>(i);
      if (ImGui::Selectable(zelda3::OverworldCollisionCategoryName(candidate),
                            candidate == cur_cat)) {
        rules.SetTileTypeCategory(tt, candidate);
        overlay->InvalidateCache();
        last_status_ =
            absl::StrFormat("TileType $%02X -> %s", tt,
                            zelda3::OverworldCollisionCategoryName(candidate));
        last_status_is_error_ = false;
      }
    }
    ImGui::EndCombo();
  }

  if (override_count > 0) {
    ImGui::TextDisabled("Custom TileType overrides:");
    for (int b = 0; b < 256; ++b) {
      const auto c = rules.Classify(static_cast<uint8_t>(b));
      const auto def =
          zelda3::ClassifyOverworldTileType(static_cast<uint8_t>(b));
      if (c != def) {
        gui::IdScope ov_id(b);
        ImGui::BulletText("$%02X: %s (default: %s)", b,
                          zelda3::OverworldCollisionCategoryName(c),
                          zelda3::OverworldCollisionCategoryName(def));
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset")) {
          rules.SetTileTypeCategory(static_cast<uint8_t>(b), def);
          overlay->InvalidateCache();
        }
      }
    }
  }

  // 4. Project Rules Persistence (collision_rules.json).
  ImGui::Spacing();
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::InputTextWithHint("##RulesPath", "Path to collision_rules.json...",
                           rules_path_buf_.data(), rules_path_buf_.size());
  if (ImGui::Button(ICON_MD_SAVE " Save Rules")) {
    const auto st =
        rules.SaveToFile(std::filesystem::path(rules_path_buf_.data()));
    if (st.ok()) {
      overlay->set_rules_path(rules_path_buf_.data());
      last_status_ = absl::StrFormat("Saved collision rules to %s",
                                     rules_path_buf_.data());
      last_status_is_error_ = false;
    } else {
      last_status_ = std::string(st.message());
      last_status_is_error_ = true;
    }
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_REFRESH " Load Rules")) {
    auto loaded = zelda3::OverworldCollisionRuleSet::LoadFromFile(
        std::filesystem::path(rules_path_buf_.data()));
    if (loaded.ok()) {
      rules = std::move(*loaded);
      overlay->set_rules_path(rules_path_buf_.data());
      overlay->InvalidateCache();
      last_status_ = "Loaded collision rules JSON.";
      last_status_is_error_ = false;
    } else {
      last_status_ = std::string(loaded.status().message());
      last_status_is_error_ = true;
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("Reset Defaults")) {
    rules.ResetDefaults();
    overlay->InvalidateCache();
    last_status_ = "Reset collision rules and colors to ALTTP defaults.";
    last_status_is_error_ = false;
  }
}

REGISTER_PANEL(ExpandedAreaInspectorPanel);

}  // namespace yaze::editor
