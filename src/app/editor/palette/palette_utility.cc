#include "palette_utility.h"
#include "util/i18n/tr.h"

#include <algorithm>

#include "absl/strings/str_format.h"
#include "app/editor/palette/palette_editor.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "core/palette_catalog.h"
#include "imgui/imgui.h"
#include "rom/rom.h"

namespace yaze {
namespace editor {
namespace palette_utility {

namespace {
const core::PaletteCatalog* ResolveEffectiveCatalog(
    const core::PaletteCatalog* catalog, PaletteEditor* editor) {
  if (catalog) {
    return catalog;
  }
  return editor ? editor->palette_catalog() : nullptr;
}
}  // namespace

void DrawCompactSwatchStrip(const gfx::SnesPalette& palette, int max_swatches,
                            const ImVec2& swatch_size, int start_index) {
  if (palette.empty() || max_swatches <= 0 ||
      start_index >= static_cast<int>(palette.size())) {
    return;
  }
  const int end =
      std::min(static_cast<int>(palette.size()), start_index + max_swatches);
  for (int i = start_index; i < end; ++i) {
    if (i > start_index) {
      ImGui::SameLine(0.0f, 1.5f);
    }
    gui::IdScope swatch_scope(i);
    ImGui::ColorButton(
        "##swatch", gui::ConvertSnesColorToImVec4(palette[i]),
        ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoPicker |
            ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
        swatch_size);
  }
}

std::string EllipsizeTextToWidth(std::string_view text, float max_width) {
  if (text.empty() || max_width <= 0.0f) {
    return "";
  }
  const std::string full(text);
  if (ImGui::CalcTextSize(full.c_str()).x <= max_width) {
    return full;
  }
  constexpr const char* kEllipsis = "...";
  const float ellipsis_w = ImGui::CalcTextSize(kEllipsis).x;
  if (max_width <= ellipsis_w) {
    return kEllipsis;
  }
  const float target = max_width - ellipsis_w;
  size_t best = 0;
  for (size_t i = 0; i < text.size();) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    size_t step = 1;
    if ((c & 0xE0) == 0xC0) {
      step = 2;
    } else if ((c & 0xF0) == 0xE0) {
      step = 3;
    } else if ((c & 0xF8) == 0xF0) {
      step = 4;
    }
    const size_t next = std::min(text.size(), i + step);
    const std::string sub(text.substr(0, next));
    if (ImGui::CalcTextSize(sub.c_str()).x > target) {
      break;
    }
    best = next;
    i = next;
  }
  return std::string(text.substr(0, best)) + kEllipsis;
}

bool DrawPaletteJumpButton(const char* label, const std::string& group_name,
                           int palette_index, PaletteEditor* editor,
                           const core::PaletteCatalog* catalog) {
  const bool clicked = ImGui::SmallButton(
      absl::StrFormat("%s %s", ICON_MD_PALETTE, label).c_str());

  if (ImGui::IsItemHovered()) {
    const auto* eff_catalog = ResolveEffectiveCatalog(catalog, editor);
    const std::string pal_label = core::PaletteCatalog::ResolvePaletteLabel(
        eff_catalog, group_name, palette_index);
    ImGui::SetTooltip(
        tr("Jump to palette editor:\n%s - $%02X %s"),
        core::PaletteCatalog::DefaultGroupDisplayName(group_name).c_str(),
        palette_index, pal_label.c_str());
  }

  if (clicked && editor) {
    editor->JumpToPalette(group_name, palette_index);
  }

  return clicked;
}

bool DrawInlineColorEdit(const char* label, gfx::SnesColor* color,
                         const std::string& group_name, int palette_index,
                         int color_index, PaletteEditor* editor) {
  gui::IdScope id_scope(label);

  // Draw color button
  ImVec4 col = gui::ConvertSnesColorToImVec4(*color);
  bool changed = ImGui::ColorEdit4(
      label, &col.x,
      ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);

  if (changed) {
    *color = gui::ConvertImVec4ToSnesColor(col);
  }

  // Draw jump button
  ImGui::SameLine();
  {
    gui::StyleColorGuard btn_guard(
        ImGuiCol_Button,
        gui::ConvertColorToImVec4(gui::GetSurface().WithAlpha(0.0f)));
    if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW)) {
      if (editor) {
        editor->JumpToPalette(group_name, palette_index);
      }
    }
  }

  if (ImGui::IsItemHovered()) {
    const auto* eff_catalog = ResolveEffectiveCatalog(nullptr, editor);
    const std::string pal_label = core::PaletteCatalog::ResolvePaletteLabel(
        eff_catalog, group_name, palette_index);
    ImGui::BeginTooltip();
    ImGui::Text("%s", tr("Jump to Palette Editor"));
    ImGui::TextDisabled(tr("%s - $%02X %s, Color %d"), group_name.c_str(),
                        palette_index, pal_label.c_str(), color_index);
    DrawColorInfoTooltip(*color);
    ImGui::EndTooltip();
  }

  return changed;
}

bool DrawPaletteIdSelector(const char* label, int* palette_id,
                           const std::string& group_name, PaletteEditor* editor,
                           const core::PaletteCatalog* catalog) {
  gui::IdScope id_scope(label);

  // Draw combo box
  bool changed = ImGui::InputInt(label, palette_id);

  // Clamp to valid range (0-255 typically)
  if (*palette_id < 0)
    *palette_id = 0;
  if (*palette_id > 255)
    *palette_id = 255;

  const auto* eff_catalog = ResolveEffectiveCatalog(catalog, editor);
  ImGui::SameLine();
  ImGui::TextDisabled("%s", core::PaletteCatalog::ResolvePaletteLabel(
                                eff_catalog, group_name, *palette_id)
                                .c_str());

  // Draw jump button
  ImGui::SameLine();
  DrawPaletteJumpButton("Jump", group_name, *palette_id, editor, eff_catalog);

  return changed;
}

void DrawColorInfoTooltip(const gfx::SnesColor& color) {
  auto rgb = color.rgb();
  ImGui::Separator();
  ImGui::Text(tr("RGB: (%d, %d, %d)"), static_cast<int>(rgb.x),
              static_cast<int>(rgb.y), static_cast<int>(rgb.z));
  ImGui::Text(tr("SNES: $%04X"), color.snes());
  ImGui::Text(tr("Hex: #%02X%02X%02X"), static_cast<int>(rgb.x),
              static_cast<int>(rgb.y), static_cast<int>(rgb.z));
}

void DrawPalettePreview(const std::string& group_name, int palette_index,
                        zelda3::GameData* game_data,
                        const core::PaletteCatalog* catalog) {
  if (!game_data) {
    ImGui::TextDisabled("%s", tr("(GameData not loaded)"));
    return;
  }

  auto* group = game_data->palette_groups.get_group(group_name);
  if (!group || palette_index < 0 ||
      palette_index >= static_cast<int>(group->size())) {
    ImGui::TextDisabled("%s", tr("(Palette not found)"));
    return;
  }

  const std::string pal_label = core::PaletteCatalog::ResolvePaletteLabel(
      catalog, group_name, palette_index);
  ImGui::TextDisabled(
      "%s", absl::StrFormat("$%02X %s", palette_index, pal_label).c_str());

  auto palette = group->palette(palette_index);

  // Draw colors in a row
  int preview_size = std::min(8, static_cast<int>(palette.size()));
  for (int i = 0; i < preview_size; i++) {
    if (i > 0)
      ImGui::SameLine();

    gui::IdScope color_scope(i);
    ImVec4 col = gui::ConvertSnesColorToImVec4(palette[i]);
    ImGui::ColorButton("##preview", col,
                       ImGuiColorEditFlags_NoAlpha |
                           ImGuiColorEditFlags_NoPicker |
                           ImGuiColorEditFlags_NoTooltip,
                       ImVec2(16, 16));

    if (ImGui::IsItemHovered()) {
      ImGui::BeginTooltip();
      ImGui::Text(tr("%s - Color %d"), pal_label.c_str(), i);
      DrawColorInfoTooltip(palette[i]);
      ImGui::EndTooltip();
    }
  }
}

}  // namespace palette_utility
}  // namespace editor
}  // namespace yaze
