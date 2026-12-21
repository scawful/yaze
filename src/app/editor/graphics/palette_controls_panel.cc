#include "app/editor/graphics/palette_controls_panel.h"

#include <algorithm>
#include <set>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/palette_controls_panel_internal.h"
#include "app/editor/palette/palette_utility.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/color.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "core/palette_catalog.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {

struct PreviewGroup {
  const char* name;
  const char* label;
};
constexpr PreviewGroup kGroups[] = {{"ow_main", "Overworld"},
                                    {"ow_aux", "Overworld auxiliary"},
                                    {"ow_animated", "Overworld animated"},
                                    {"hud", "HUD"},
                                    {"global_sprites", "Global sprites"},
                                    {"armors", "Link"},
                                    {"swords", "Swords"},
                                    {"shields", "Shields"},
                                    {"sprites_aux1", "Sprites"},
                                    {"sprites_aux2", "Sprites auxiliary 2"},
                                    {"sprites_aux3", "Sprites auxiliary 3"},
                                    {"dungeon_main", "Dungeon"},
                                    {"grass", "Grass"},
                                    {"3d_object", "3D objects"},
                                    {"ow_mini_map", "Overworld map"}};

const char* GroupLabel(const std::string& name) {
  for (const auto& group : kGroups) {
    if (name == group.name)
      return group.label;
  }
  return name.c_str();
}

bool CanPreview(const GraphicsEditorState& state) {
  return state.game_data &&
         gfx::Arena::Get().gfx_sheets_owner() == state.game_data;
}

void Choose(GraphicsEditorState& state,
            std::optional<GraphicsPaletteSelection> selection,
            GraphicsPaletteSelectorScope scope =
                GraphicsPaletteSelectorScope::kCurrentSheet) {
  if (scope == GraphicsPaletteSelectorScope::kAllSheets) {
    SetGraphicsPreviewPaletteForAllSheets(state, selection).IgnoreError();
  } else if (scope == GraphicsPaletteSelectorScope::kSelectedSheets) {
    const auto& sheets = state.selected_sheets.empty()
                             ? std::set<uint16_t>{state.current_sheet_id}
                             : state.selected_sheets;
    for (uint16_t sheet : sheets)
      SetGraphicsPreviewPalette(state, sheet, selection).IgnoreError();
  } else {
    SetGraphicsPreviewPalette(state, state.current_sheet_id, selection)
        .IgnoreError();
  }
}

const GraphicsPaletteSelection* Selected(const GraphicsEditorState& state,
                                         GraphicsPaletteSelectorScope scope) {
  if (scope == GraphicsPaletteSelectorScope::kAllSheets) {
    return state.browser_palette ? &*state.browser_palette : nullptr;
  }
  return state.PreviewPalette(state.current_sheet_id);
}

}  // namespace

void DrawGraphicsPreviewPaletteSelector(GraphicsEditorState& state,
                                        GraphicsPaletteSelectorLayout layout,
                                        GraphicsPaletteSelectorScope scope) {
  DrawGraphicsPreviewPaletteSelector(state, layout, scope, nullptr);
}

void DrawGraphicsPreviewPaletteSelector(GraphicsEditorState& state,
                                        GraphicsPaletteSelectorLayout layout,
                                        GraphicsPaletteSelectorScope scope,
                                        const core::PaletteCatalog* catalog) {
  const bool inline_controls = layout == GraphicsPaletteSelectorLayout::kInline;
  const float font = ImGui::GetFontSize();
  const float right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const auto next_control = [inline_controls, right](float width) {
    if (inline_controls &&
        ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <=
            right) {
      ImGui::SameLine();
    }
    const float clamped =
        std::min(width, std::max(48.0f, ImGui::GetContentRegionAvail().x));
    ImGui::SetNextItemWidth(inline_controls ? clamped : -1);
  };
  const auto* selected = Selected(state, scope);
  const std::string selected_group = selected ? selected->group : "";
  const std::string custom_label = selected && !selected->label.empty()
                                       ? selected->label
                                       : tr("Custom .pal");
  const char* label = !selected                 ? tr("Loaded colors")
                      : selected->group.empty() ? custom_label.c_str()
                                                : GroupLabel(selected->group);
  if (!inline_controls)
    ImGui::TextUnformatted(tr("Preview palette"));
  {
    const bool can_preview = CanPreview(state);
    gui::DisabledScope disabled_preview(!can_preview);
    const float combo_w =
        std::min(11 * font, std::max(48.0f, ImGui::GetContentRegionAvail().x));
    ImGui::SetNextItemWidth(inline_controls ? combo_w : -1);
    const bool open = ImGui::BeginCombo("##PreviewPalette", label);
    gui::AutoRegisterLastItem("combo", "Preview palette");
    if (!can_preview &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s",
                        tr("Load this ROM's graphics to preview palettes."));
    }
    if (open) {
      if (ImGui::Selectable(tr("Loaded colors"), !selected))
        Choose(state, std::nullopt, scope);
      gui::AutoRegisterLastItem("selectable", "Loaded colors");
      for (const auto& group : kGroups) {
        const auto* palettes =
            state.game_data
                ? state.game_data->palette_groups.get_group(group.name)
                : nullptr;
        if (!palettes || palettes->empty())
          continue;
        if (ImGui::Selectable(tr(group.label), selected_group == group.name)) {
          GraphicsPaletteSelection next_choice;
          next_choice.group = group.name;
          Choose(state, next_choice, scope);
        }
        gui::AutoRegisterLastItem(
            "selectable", absl::StrFormat("Preview group %s", group.name));
      }
      ImGui::EndCombo();
    }
  }
  // A choice above can erase or replace the selected entry.
  selected = Selected(state, scope);
  if (!selected || !CanPreview(state))
    return;
  auto choice = *selected;
  const auto resolved = ResolveGraphicsPreviewPalette(*state.game_data, choice);
  if (!resolved.ok()) {
    ImGui::TextWrapped("%s",
                       tr("Preview unavailable; choose another palette."));
    return;
  }

  const std::string pal_label =
      choice.group.empty() ? custom_label
                           : core::PaletteCatalog::ResolvePaletteLabel(
                                 catalog, choice.group, choice.palette);
  const std::string row_name =
      choice.group.empty()
          ? absl::StrFormat("Row %d", choice.row + 1)
          : core::PaletteCatalog::ResolveSubpaletteLabel(
                catalog, choice.group, choice.palette, choice.row);

  if (resolved->palette_count > 1) {
    int index = choice.palette;
    next_control(6 * font);
    {
      gui::ScopedTabularFont tabular;
      if (ImGui::InputInt("##PreviewPaletteIndex", &index)) {
        choice.palette = std::clamp(index, 0, resolved->palette_count - 1);
        choice.row = 0;
        Choose(state, choice, scope);
      }
    }
    // InputInt's step buttons form a group with ID zero while idle. Register
    // the visible group explicitly so automation can discover it before focus.
    const auto min = ImGui::GetItemRectMin();
    const auto max = ImGui::GetItemRectMax();
    gui::WidgetIdRegistry::WidgetMetadata metadata;
    metadata.label = "Preview palette index";
    metadata.visible = ImGui::IsItemVisible();
    metadata.bounds = {min.x, min.y, max.x, max.y, true};
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "input:preview_palette_index", "input",
        ImGui::GetID("##PreviewPaletteIndex"), "", metadata);
    if (ImGui::IsItemHovered()) {
      ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
      {
        gui::ScopedTabularFont tabular;
        ImGui::Text(
            tr("$%02X %s\nPalette index in %s; changes only this preview"),
            choice.palette, pal_label.c_str(), GroupLabel(choice.group));
      }
      ImGui::EndTooltip();
    }

    if (!inline_controls && !choice.group.empty()) {
      const auto* grp = state.game_data->palette_groups.get_group(choice.group);
      const std::string combo_preview =
          absl::StrFormat("$%02X  %s", choice.palette, pal_label);
      gui::ScopedTabularFont tabular;
      ImGui::SetNextItemWidth(-1);
      if (ImGui::BeginCombo("##PreviewPaletteNamed", combo_preview.c_str())) {
        for (int p = 0; grp && p < static_cast<int>(grp->size()); ++p) {
          gui::IdScope p_scope(p);
          const bool p_sel = (p == choice.palette);
          palette_utility::DrawCompactSwatchStrip(grp->palette_ref(p), 5,
                                                  ImVec2(10, 10));
          ImGui::SameLine();
          const std::string p_name = core::PaletteCatalog::FormatPaletteLabel(
              catalog, choice.group, p);
          if (ImGui::Selectable(p_name.c_str(), p_sel)) {
            choice.palette = p;
            choice.row = 0;
            Choose(state, choice, scope);
          }
          if (p_sel) {
            ImGui::SetItemDefaultFocus();
          }
        }
        ImGui::EndCombo();
      }
    }
  } else if (!inline_controls && !choice.group.empty()) {
    gui::ScopedTabularFont tabular;
    gui::StyleColorGuard text_guard(ImGuiCol_Text, gui::GetPrimaryVec4());
    ImGui::TextWrapped("$%02X %s", choice.palette, pal_label.c_str());
  }

  if (resolved->row_count > 1) {
    const auto row_label = absl::StrFormat("%s %d/%d", tr("Row"),
                                           choice.row + 1, resolved->row_count);
    next_control(
        ImGui::CalcTextSize(row_label.c_str()).x +
        2 * (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x));
    ImGui::BeginGroup();
    bool previous = false;
    {
      const bool prev_disabled = (choice.row == 0);
      gui::DisabledScope disabled_prev(prev_disabled);
      previous = ImGui::ArrowButton("##RowDown", ImGuiDir_Left);
      gui::AutoRegisterLastItem("button", "Previous palette row");
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        const char* reason = PaletteControlsPanel::RowStepDisabledReason(
            choice.row, resolved->row_count, -1);
        ImGui::SetTooltip(
            "%s", reason != nullptr ? tr(reason) : tr("Previous palette row"));
      }
    }
    ImGui::SameLine();
    {
      gui::ScopedTabularFont tabular;
      ImGui::TextUnformatted(row_label.c_str());
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", row_name.c_str());
    }
    ImGui::SameLine();
    bool next = false;
    {
      const bool next_disabled = (choice.row + 1 >= resolved->row_count);
      gui::DisabledScope disabled_next(next_disabled);
      next = ImGui::ArrowButton("##RowUp", ImGuiDir_Right);
      gui::AutoRegisterLastItem("button", "Next palette row");
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        const char* reason = PaletteControlsPanel::RowStepDisabledReason(
            choice.row, resolved->row_count, +1);
        ImGui::SetTooltip(
            "%s", reason != nullptr ? tr(reason) : tr("Next palette row"));
      }
    }
    if (previous || next) {
      choice.row += next ? 1 : -1;
      Choose(state, choice, scope);
    }
    ImGui::EndGroup();
    if (!inline_controls) {
      gui::StyleColorGuard text_guard(ImGuiCol_Text, gui::GetPrimaryVec4());
      ImGui::TextWrapped("%s", row_name.c_str());
    }
  }
  // 3bpp sheets on 16-color CGRAM rows: LOW (0-7) vs HIGH (8-15).
  const auto row_layout = internal::GetPaletteRowLayout(
      choice.group.empty() ? "custom" : choice.group,
      choice.custom_palette ? choice.custom_palette->size() : 16);
  if (row_layout.colors_per_row >= 15) {
    next_control(ImGui::CalcTextSize("HIGH").x + ImGui::GetFrameHeight() * 2);
    int half = choice.half_offset == 8 ? 1 : 0;
    const char* halves[] = {"LOW", "HIGH"};
    if (ImGui::Combo("##PreviewHalf", &half, halves, IM_ARRAYSIZE(halves))) {
      choice.half_offset = half == 1 ? 8 : 0;
      Choose(state, choice, scope);
    }
    gui::AutoRegisterLastItem("combo", "Preview palette half");
    HOVER_HINT(
        "3bpp sheets use eight colors from the LOW (0-7) or HIGH (8-15) half "
        "of this CGRAM row. Index 0 stays transparent.");
  }
}

std::string PaletteControlsPanel::FormatPaletteSwatchTooltip(
    int row_index, std::string_view row_label, size_t slot,
    uint16_t snes_color) {
  return absl::StrFormat("Row %d (%s), slot %zu: $%04X", row_index + 1,
                         row_label, slot, snes_color);
}

const char* PaletteControlsPanel::RowStepDisabledReason(int row_index,
                                                        int row_count,
                                                        int delta) {
  if (row_count <= 1) {
    return "This palette has only one row";
  }
  if (delta < 0 && row_index <= 0) {
    return "Already on the first palette row";
  }
  if (delta > 0 && row_index + 1 >= row_count) {
    return "Already on the last palette row";
  }
  return nullptr;
}

void PaletteControlsPanel::Draw(bool* /*p_open*/) {
  Update().IgnoreError();
}

absl::Status PaletteControlsPanel::Update() {
  if (!CanPreview(*state_)) {
    ImGui::TextWrapped("%s",
                       tr("Load this ROM's graphics to preview palettes"));
    return absl::OkStatus();
  }
  if (state_->SourceTarget()) {
    ImGui::TextWrapped("%s", tr("The source editor controls these colors."));
    const auto* target = state_->SourceTarget();
    if (!target->palette_address_limitation.empty()) {
      ImGui::TextWrapped("%s", target->palette_address_limitation.c_str());
    }
    if (target->writable_palette) {
      ImGui::TextWrapped(
          "%s", tr("Writable source colors: edit through the Palette workspace "
                   "or source editor; this rail stays a live preview."));
      for (size_t i = 0; i < target->palette.size() && i < 8; ++i) {
        if (i)
          ImGui::SameLine();
        ImGui::ColorButton(
            absl::StrFormat("##SrcColor%zu", i).c_str(),
            gui::ConvertSnesColorToImVec4(target->palette[i]),
            ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
            ImVec2(22, 22));
        if (ImGui::IsItemHovered()) {
          ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
          gui::ScopedTabularFont tabular;
          ImGui::Text("Slot %zu: $%04X", i, target->palette[i].snes());
          ImGui::EndTooltip();
        }
      }
    }
    if (ImGui::Button(tr("Use manual palette")))
      state_->ClearSourceContext();
    else
      return absl::OkStatus();
  }
  ImGui::TextUnformatted(tr("Scope"));
  HOVER_HINT(
      "This sheet, selected sheets, or every sheet in the browser palette");
  int scope = rail_scope_ == GraphicsPaletteSelectorScope::kAllSheets ? 2
              : rail_scope_ == GraphicsPaletteSelectorScope::kSelectedSheets
                  ? 1
                  : 0;
  const char* scopes[] = {"This sheet", "Selected", "All sheets"};
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::Combo("##PaletteScope", &scope, scopes, IM_ARRAYSIZE(scopes))) {
    rail_scope_ = scope == 2   ? GraphicsPaletteSelectorScope::kAllSheets
                  : scope == 1 ? GraphicsPaletteSelectorScope::kSelectedSheets
                               : GraphicsPaletteSelectorScope::kCurrentSheet;
  }
  gui::AutoRegisterLastItem("combo", "Palette scope");
  DrawPresets();
  ImGui::Separator();
  DrawPaletteGroupSelector();
  ImGui::Separator();
  DrawPaletteDisplay();
  ImGui::Separator();
  DrawApplyButtons();
  return absl::OkStatus();
}

void PaletteControlsPanel::DrawPresets() {
  constexpr PreviewGroup presets[] = {{"ow_main", "Overworld"},
                                      {"dungeon_main", "Dungeon"},
                                      {"sprites_aux1", "Sprites"},
                                      {"armors", "Link"},
                                      {"hud", "HUD"}};
  const float right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float spacing = ImGui::GetStyle().ItemSpacing.x;
  const float pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
  for (size_t i = 0; i < std::size(presets); ++i) {
    const auto& preset = presets[i];
    const float btn_w = ImGui::CalcTextSize(tr(preset.label)).x + pad_x;
    if (i != 0 && ImGui::GetItemRectMax().x + spacing + btn_w <= right) {
      ImGui::SameLine();
    }
    const auto* group =
        state_->game_data->palette_groups.get_group(preset.name);
    const bool preset_unavailable = !group || group->empty();
    {
      gui::DisabledScope disabled_preset(preset_unavailable);
      if (ImGui::Button(tr(preset.label)) && !preset_unavailable) {
        GraphicsPaletteSelection preset_choice;
        preset_choice.group = preset.name;
        Choose(*state_, preset_choice, rail_scope_);
      }
      gui::AutoRegisterLastItem("button",
                                absl::StrFormat("%s preview", preset.label));
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s",
            preset_unavailable
                ? tr("No palettes loaded in this group for the active ROM")
                : tr("Apply this palette to the current sheet preview"));
      }
    }
  }
}

void PaletteControlsPanel::DrawPaletteGroupSelector() {
  DrawGraphicsPreviewPaletteSelector(*state_,
                                     GraphicsPaletteSelectorLayout::kStacked,
                                     rail_scope_, EffectiveCatalog());
}

void PaletteControlsPanel::DrawPaletteDisplay() {
  const auto* selected = state_->PreviewPalette(state_->current_sheet_id);
  if (!selected) {
    ImGui::TextWrapped("%s", tr("Showing this sheet's loaded colors. Choose a "
                                "group to preview another palette."));
    return;
  }
  const auto resolved =
      ResolveGraphicsPreviewPalette(*state_->game_data, *selected);
  if (!resolved.ok())
    return;
  auto choice = *selected;
  gfx::SnesPalette custom_pal;
  const gfx::SnesPalette* palette_ptr = nullptr;
  std::string layout_group = choice.group;
  if (choice.group.empty()) {
    if (choice.custom_palette.has_value()) {
      palette_ptr = &*choice.custom_palette;
    } else if (!choice.pal_file.empty()) {
      if (auto pal_or = LoadBgr555SnesPaletteFile(choice.pal_file);
          pal_or.ok()) {
        custom_pal = std::move(*pal_or);
        palette_ptr = &custom_pal;
      } else {
        palette_ptr = &resolved->colors;
      }
    } else {
      palette_ptr = &resolved->colors;
    }
    if (layout_group.empty()) {
      layout_group = "custom";
    }
  } else {
    const auto* grp = state_->game_data->palette_groups.get_group(choice.group);
    if (!grp || choice.palette < 0 ||
        choice.palette >= static_cast<int>(grp->size())) {
      return;
    }
    palette_ptr = &grp->palette_ref(choice.palette);
  }
  const auto& palette = *palette_ptr;
  const auto layout =
      internal::GetPaletteRowLayout(layout_group, palette.size());
  const auto* catalog = EffectiveCatalog();
  if (layout.colors_per_row >= 15) {
    ImGui::TextWrapped(tr("Half: %s (3bpp index 0 stays transparent)"),
                       choice.half_offset == 8 ? "HIGH" : "LOW");
  }
  const int display_wrap_cols =
      layout.colors_per_row >= 15 ? 8 : layout.colors_per_row;
  const int total_rows =
      internal::GetPaletteRowCount(palette.size(), layout.colors_per_row);
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float swatch_side = 18.0f;
  for (int row = 0; row < total_rows; ++row) {
    gui::IdScope row_scope(row);
    const std::string row_label =
        choice.group.empty() ? absl::StrFormat("Row %d", row + 1)
                             : core::PaletteCatalog::ResolveSubpaletteLabel(
                                   catalog, choice.group, choice.palette, row);
    const bool active_row = (row == choice.row);
    {
      gui::ScopedTabularFont tabular;
      gui::StyleColorGuard row_text_guard(
          ImGuiCol_Text, active_row
                             ? gui::GetPrimaryVec4()
                             : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
      ImGui::TextWrapped("R%d: %s", row + 1, row_label.c_str());
    }
    const size_t row_start =
        static_cast<size_t>(row) * static_cast<size_t>(layout.colors_per_row);
    const size_t row_end = std::min(
        palette.size(), row_start + static_cast<size_t>(layout.colors_per_row));
    for (size_t i = row_start; i < row_end; ++i) {
      const size_t local_idx = i - row_start;
      const size_t slot =
          local_idx +
          (layout.colors_per_row == 15 && !layout.has_explicit_transparent ? 1
                                                                           : 0);
      if (local_idx != 0 && slot % display_wrap_cols != 0 &&
          ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
                  swatch_side <=
              row_right) {
        ImGui::SameLine();
      }
      gui::IdScope color_scope(static_cast<int>(i));
      if (ImGui::ColorButton("##PaletteColor",
                             gui::ConvertSnesColorToImVec4(palette[i]),
                             ImGuiColorEditFlags_NoTooltip,
                             ImVec2(swatch_side, swatch_side))) {
        choice.row = row;
        if (layout.colors_per_row >= 15) {
          choice.half_offset = slot >= 8 ? 8 : 0;
        }
        Choose(*state_, choice, rail_scope_);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
        gui::ScopedTabularFont tabular;
        const std::string tip =
            FormatPaletteSwatchTooltip(row, row_label, slot, palette[i].snes());
        ImGui::TextUnformatted(tip.c_str());
        ImGui::EndTooltip();
      }
    }
  }
  ImGui::TextWrapped("%s", tr("Preview only; source colors are unchanged."));
}

void PaletteControlsPanel::DrawApplyButtons() {
  if (ImGui::Button(tr("Restore loaded colors"), ImVec2(-1, 0)))
    Choose(*state_, std::nullopt, rail_scope_);
  gui::AutoRegisterLastItem("button", "Restore loaded colors");
  const auto* selected = state_->PreviewPalette(state_->current_sheet_id);
  if (!selected)
    return;
  const auto choice = *selected;
  if (ImGui::CollapsingHeader(tr("Batch Preview"))) {
    const bool has_selection = !state_->selected_sheets.empty();
    {
      gui::ScopedTabularFont tabular;
      gui::DisabledScope sel_dis(!has_selection);
      const std::string sel_label =
          has_selection
              ? absl::StrFormat("%s (%zu)", tr("Preview on selected sheets"),
                                state_->selected_sheets.size())
              : std::string(tr("Preview on selected sheets"));
      if (ImGui::Button(sel_label.c_str(), ImVec2(-1, 0)) && has_selection) {
        Choose(*state_, choice, GraphicsPaletteSelectorScope::kSelectedSheets);
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s",
            has_selection
                ? tr("Apply this preview palette to every selected sheet")
                : tr("Select one or more sheets in the Sheet Browser first"));
      }
    }
    if (ImGui::Button(tr("Preview on all sheets"), ImVec2(-1, 0))) {
      Choose(*state_, choice, GraphicsPaletteSelectorScope::kAllSheets);
    }
  }
}

}  // namespace yaze::editor
