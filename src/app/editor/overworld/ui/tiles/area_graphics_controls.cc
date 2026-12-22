#include "app/editor/overworld/ui/tiles/area_graphics_controls.h"
#include "app/editor/overworld/ui/shared/overworld_live_layout.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "app/editor/editor_manager.h"
#include "app/editor/graphics/graphics_edit_context.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/usage_preview.h"
#include "app/editor/overworld/maps/map_properties.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/overworld/ui/tiles/overworld_sheet_preview.h"
#include "app/editor/overworld/ui/tiles/regional_presets.h"
#include "app/editor/overworld/ui/tiles/sheet_byte.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/color.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "core/features.h"
#include "core/graphics_sheet_labels.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_sheet_slots.h"

namespace yaze::editor {
namespace {

constexpr std::array<const char*, 8> kSlotHeaders = {
    "S0 Main",  "S1 Main",  "S2 Main",  "S3 Local",
    "S4 Local", "S5 Local", "S6 Local", "S7 Anim",
};

void DrawPaletteStrip(const gfx::SnesPalette& palette,
                      bool show_hover_details) {
  if (palette.empty()) {
    ImGui::TextDisabled("%s", tr("Palette not loaded."));
    return;
  }
  static uint16_t last_copied_snes = 0;
  static bool has_copied_snes = false;

  const int color_count = static_cast<int>(palette.size());
  const int rows = std::min(8, (color_count + 15) / 16);
  const float pad = std::max(1.0f, gui::ScaledPx(2.0f));
  const float label_col_w =
      std::max(gui::ScaledPx(30.0f),
               ImGui::CalcTextSize("R7").x + ImGui::GetStyle().ItemSpacing.x);
  const float row_inset_y = gui::ScaledPx(2.0f);
  const float ideal_cell = gui::ScaledPx(14.0f);
  const float avail_for_cells =
      std::max(0.0f, ImGui::GetContentRegionAvail().x - label_col_w);
  const float cell = avail_for_cells > 0.0f
                         ? std::clamp(std::floor(avail_for_cells / 16.0f) - pad,
                                      gui::ScaledPx(6.0f), ideal_cell)
                         : ideal_cell;
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const ImU32 border = ImGui::GetColorU32(ImGuiCol_Border);
  const ImU32 hover_border = ImGui::GetColorU32(gui::GetAccentColor());

  for (int row = 0; row < rows; ++row) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("R%d", row);
    ImGui::SameLine(label_col_w);
    const ImVec2 row_origin = ImGui::GetCursorScreenPos();
    int cols_in_row = 0;
    for (int col = 0; col < 16; ++col) {
      const int idx = row * 16 + col;
      if (idx >= color_count) {
        break;
      }
      cols_in_row = col + 1;
      const ImVec2 p0(row_origin.x + col * (cell + pad),
                      row_origin.y + row_inset_y);
      const ImVec2 p1(p0.x + cell, p0.y + cell);
      const auto& color = palette[idx];
      const ImVec4 rgba = gui::ConvertSnesColorToImVec4(color);
      draw_list->AddRectFilled(p0, p1, ImGui::GetColorU32(rgba));
      const bool hovered = ImGui::IsMouseHoveringRect(p0, p1);
      draw_list->AddRect(p0, p1, hovered ? hover_border : border);
      if (hovered) {
        const std::string snes_str = gui::SnesColorToSnesString(color);
        const std::string rgb_str = gui::SnesColorToRgbString(color);
        if (gui::TileSelectorWidget::ShouldShowHoverTooltip(
                show_hover_details, ImGui::GetIO().KeyAlt)) {
          ImGui::BeginTooltip();
          ImGui::Text(tr("Row %d Col %X (#%02X)"), row, col, idx);
          ImGui::Text("SNES: %s | RGB: %s", snes_str.c_str(), rgb_str.c_str());
          ImGui::TextDisabled(tr("Click to copy %s"), snes_str.c_str());
          ImGui::EndTooltip();
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
          ImGui::SetClipboardText(snes_str.c_str());
          last_copied_snes = color.snes();
          has_copied_snes = true;
        }
      }
    }
    ImGui::Dummy(ImVec2(std::max(1, cols_in_row) * (cell + pad),
                        cell + pad + row_inset_y));
  }
  if (has_copied_snes) {
    ImGui::TextDisabled(tr("Copied $%04X to clipboard"), last_copied_snes);
  }
}

OverworldSheetPreviewCache& SheetPreviewCache() {
  static OverworldSheetPreviewCache cache;
  return cache;
}

gfx::Bitmap* SyncSlotSheetPreview(
    zelda3::GameData* data, uint16_t sheet,
    const gfx::SnesPalette& slot_palette,
    std::optional<zelda3::GfxSheetWindowWorld> world = std::nullopt) {
  if (!data || !data->sheet_store.HasSheet(sheet) || slot_palette.empty()) {
    return nullptr;
  }
  const auto pixels = world ? data->GraphicsSheetPixels(sheet, world)
                            : data->sheet_store.Sheet(sheet);
  auto key = MakeOverworldSheetPreviewKey(
      sheet, data->GraphicsSheetRevision(sheet, world), slot_palette);
  if (world)
    key.palette_hash ^= (1ull + static_cast<uint64_t>(*world)) << 56;
  return SheetPreviewCache().Sync(key, pixels, slot_palette);
}

bool SheetMatchesFilter(int id, const std::string& filter_lower) {
  if (filter_lower.empty()) {
    return true;
  }
  const std::string hex_plain = absl::StrFormat("%02x", id);
  const std::string hex_dollar = absl::StrFormat("$%02x", id);
  const std::string dec_str = absl::StrFormat("%d", id);
  return absl::StrContains(hex_plain, filter_lower) ||
         absl::StrContains(hex_dollar, filter_lower) ||
         absl::StrContains(dec_str, filter_lower);
}

void DrawSheetPickerPopup(const char* popup_id, uint8_t current_value,
                          bool allow_default_ff, bool allow_inherit_00,
                          zelda3::GameData* data,
                          const gfx::SnesPalette& slot_palette,
                          std::optional<zelda3::GfxSheetWindowWorld> world,
                          const std::function<void(uint8_t)>& on_select) {
  if (!ImGui::BeginPopup(popup_id)) {
    return;
  }
  static char filter_buf[32] = "";
  if (ImGui::IsWindowAppearing()) {
    filter_buf[0] = '\0';
  }
  const ImVec2 work_sz = ImGui::GetMainViewport()->WorkSize;
  ImGui::SetNextItemWidth(
      std::min(gui::ScaledPx(300.0f),
               std::max(gui::ScaledPx(140.0f), work_sz.x * 0.45f)));
  ImGui::InputTextWithHint("##SheetPickerFilter",
                           tr("Filter sheet hex ($1A) or decimal..."),
                           filter_buf, sizeof(filter_buf));
  const std::string filter_lower = absl::AsciiStrToLower(filter_buf);

  if (allow_default_ff &&
      ImGui::Selectable(tr("$FF - World Default"), current_value == 0xFF)) {
    on_select(0xFF);
    ImGui::CloseCurrentPopup();
  }
  if (allow_inherit_00 && ImGui::Selectable(tr("$00 - Inherit Main Blockset"),
                                            current_value == 0x00)) {
    on_select(0x00);
    ImGui::CloseCurrentPopup();
  }
  if (allow_default_ff || allow_inherit_00) {
    ImGui::Separator();
  }

  const ImVec2 picker_sz(
      std::min(gui::ScaledPx(540.0f),
               std::max(gui::ScaledPx(240.0f), work_sz.x * 0.72f)),
      std::min(gui::ScaledPx(360.0f),
               std::max(gui::ScaledPx(180.0f), work_sz.y * 0.60f)));
  ImGui::BeginChild("##AreaGfxSheetPickerList", picker_sz,
                    ImGuiChildFlags_None);
  if (ImGui::BeginTable("##AreaGfxSheetPickerTable", 2,
                        ImGuiTableFlags_SizingStretchSame |
                            ImGuiTableFlags_BordersInnerV |
                            ImGuiTableFlags_RowBg)) {
    int col_index = 0;
    const int limit = zelda3::kNumGfxSheets;
    for (int id = 0; id < limit; ++id) {
      if (allow_inherit_00 && id == 0) {
        continue;
      }
      if (zelda3::GetGfxSheetStorageKind(static_cast<uint16_t>(id)) ==
          zelda3::GfxSheetStorageKind::kCompressed2bpp) {
        continue;
      }
      if (!data || data->GraphicsSheetPixels(id, world).size() != 0x1000) {
        continue;
      }
      if (!SheetMatchesFilter(id, filter_lower)) {
        continue;
      }
      if (col_index % 2 == 0) {
        ImGui::TableNextRow();
      }
      ImGui::TableNextColumn();
      ++col_index;
      gui::IdScope sheet_id(id);
      if (auto* preview = SyncSlotSheetPreview(data, static_cast<uint16_t>(id),
                                               slot_palette, world)) {
        if (auto* tex = preview->texture()) {
          const float thumb_w =
              std::min(gui::ScaledPx(160.0f),
                       std::max(gui::ScaledPx(80.0f),
                                ImGui::GetContentRegionAvail().x * 0.55f));
          ImGui::Image((ImTextureID)(intptr_t)tex,
                       ImVec2(thumb_w, thumb_w * 0.25f));
          ImGui::SameLine();
        }
      }
      const std::string label = absl::StrFormat("$%02X (%d)", id, id);
      if (ImGui::Selectable(label.c_str(), current_value == id)) {
        on_select(static_cast<uint8_t>(id));
        ImGui::CloseCurrentPopup();
      }
    }
    ImGui::EndTable();
  }
  ImGui::EndChild();
  ImGui::EndPopup();
}

// Edit Area Palette swatch picker. Same gesture as the dungeon room palette:
// hover previews on the open area, Space / Hold original compares, Esc or
// closing cancels (no dirty, no undo), a click applies once.
constexpr const char* kAreaPalettePopup = "OwAreaPalettePicker";

void DrawAreaPalettePicker(AreaPalettePreview& preview, bool can_edit,
                           const std::function<AreaPaletteScope()>& make_scope,
                           int map_id, int stored_value, absl::Status* status) {
  // The editor restores the baseline if this function stops running (panel
  // hidden, tab switched); this marks the frame as drawn.
  preview.NoteDrawn();
  const bool popup_open = ImGui::IsPopupOpen(kAreaPalettePopup);
  // Popup closed (click away) or target switched: restore. A failed restore
  // keeps the session active and is retried next frame, never silently lost.
  if (preview.active() && (!popup_open || preview.map() != map_id)) {
    const absl::Status restored = preview.Cancel();
    if (!restored.ok() && status != nullptr)
      status->Update(restored);
  }
  {
    gui::DisabledScope disabled(!can_edit);
    if (ImGui::Button(CurrentOverworldLayout().graphics.palette_labels
                          ? "Pick###OwAreaPalPick"
                          : ICON_MD_COLOR_LENS "###OwAreaPalPick")) {
      ImGui::OpenPopup(kAreaPalettePopup);
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", can_edit ? "Hover swatches to preview this "
                                       "area's palette set"
                                     : "Area palette edits are unavailable "
                                       "for this map");
  }
  if (!ImGui::BeginPopup(kAreaPalettePopup))
    return;
  // Scope scan runs only while the picker is open, never per panel frame.
  const AreaPaletteScope scope = make_scope();
  if (!scope.blocked.empty()) {
    ImGui::TextColored(gui::GetWarningColor(), "%s", scope.blocked.c_str());
    ImGui::EndPopup();
    return;
  }

  if (!preview.active() || preview.map() != map_id) {
    if (preview.Open(map_id, stored_value) == 0) {
      if (status != nullptr)
        status->Update(preview.last_error());
      ImGui::TextColored(gui::GetWarningColor(),
                         "Could not restore the earlier palette preview");
      ImGui::EndPopup();
      return;
    }
  }
  const uint32_t session = preview.session();
  const int original = preview.original();

  const bool compare_down =
      ImGui::IsKeyDown(ImGuiKey_Space) && !ImGui::GetIO().WantTextInput;
  ImGui::SmallButton(ICON_MD_COMPARE " Hold original##OwAreaPalHold");
  const bool compare = compare_down || ImGui::IsItemActive();
  preview.SetCompare(compare);
  ImGui::SameLine();
  ImGui::TextDisabled("%s", compare ? "Showing original"
                                    : "Hover to preview. Hold Space to "
                                      "compare. Esc cancels.");

  const int cells = std::max(0x40, original + 1);
  int hovered = -1;
  bool applied = false;
  for (int v = 0; v < cells; ++v) {
    if (v % 8 != 0)
      ImGui::SameLine();
    const bool is_original = v == original;
    const bool is_shown = v == preview.shown();
    if (is_original) {
      // yaze-lint: allow-color: Theme color.
      ImGui::PushStyleColor(ImGuiCol_Button, gui::GetSuccessColor());
    } else if (is_shown) {
      // yaze-lint: allow-color: Theme color.
      ImGui::PushStyleColor(ImGuiCol_Button, gui::GetInfoColor());
    }
    const bool clicked =
        ImGui::Button(absl::StrFormat("%02X##OwAreaPalSwatch%d", v, v).c_str(),
                      ImVec2(gui::ScaledPx(30.0f), 0));
    if (is_original || is_shown)
      ImGui::PopStyleColor();
    if (ImGui::IsItemHovered())
      hovered = v;
    if (clicked && !preview.comparing()) {
      if (status != nullptr)
        status->Update(preview.Apply(session, v));
      applied = true;
      break;
    }
  }
  if (!applied && hovered >= 0 && !preview.Hover(session, hovered) &&
      !preview.last_error().ok() && status != nullptr) {
    status->Update(preview.last_error());
  }

  ImGui::Separator();
  ImGui::TextWrapped(
      "%s", scope.Summary(applied ? original : preview.shown()).c_str());
  if (!scope.sharing_maps.empty()) {
    std::string list;
    int shown_count = 0;
    for (int id : scope.sharing_maps) {
      if (shown_count++ >= 8) {
        list += " ...";
        break;
      }
      list += absl::StrFormat("$%02X ", id);
    }
    ImGui::TextDisabled("Also uses set $%02X: %s", original, list.c_str());
  }
  ImGui::TextDisabled("Click assigns to this area only (one undo).");

  if (applied) {
    ImGui::CloseCurrentPopup();
  } else if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    const absl::Status restored = preview.Cancel();
    if (!restored.ok() && status != nullptr)
      status->Update(restored);
    if (restored.ok())
      ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}
int PresetWorld(const zelda3::GameData& data, int id) {
  const auto world = data.OverworldMapWindowWorld(id);
  return world ? static_cast<int>(*world) : -1;
}

struct PresetEnv {
  bool phased;
  bool SharedEnemyPhase(int id) const {
    return !phased && id >= 0x80 && id < 0xA0;
  }
  zelda3::GameData* data;
  const zelda3::OverworldMap* background;
  const zelda3::OverworldMap* enemy_owner;
  int selected_screen;
  std::string path;
  std::function<absl::Status(const OverworldPropertyEdit&)> check;
  std::function<absl::Status(const std::vector<OverworldPropertyEdit>&)> apply;
  std::function<void(const absl::Status&)> report;

  const zelda3::OverworldMap* Target(bool enemies) const {
    return enemies ? enemy_owner : background;
  }
};

// Preview changed fields. Apply validates each one before any mutation.
absl::Status BuildPresetEdits(const PresetEnv& e, const RegionalPreset& p,
                              bool colors,
                              std::vector<OverworldPropertyEdit>& edits,
                              std::vector<std::string>& lines) {
  using Field = OverworldPropertyField;
  const auto* d = e.Target(p.enemies);
  if (!d)
    return absl::FailedPreconditionError(tr("Area unavailable."));
  const int t = d->index();
  if (p.world != PresetWorld(*e.data, t))
    return absl::FailedPreconditionError(tr("Different sheet banks."));
  if ((p.source_map >> 6) != (t >> 6))
    return absl::FailedPreconditionError(
        tr("Preset is for another map group."));
  bool bad = false;
  auto add = [&](Field f, int idx, int now, int want, const char* label) {
    if (want < 0 || want > (f == Field::kAreaSpecificBgColor ? 0xFFFF : 0xFF))
      bad = true;
    if (bad || now == want)
      return;
    lines.push_back(
        absl::StrFormat("%s %d   $%02X → $%02X", label, idx, now, want));
    edits.push_back({t, f, idx, want});
  };
  if (!p.enemies) {
    const auto to = d->area_render_properties();
    for (int s = 0; s < 8; ++s)
      add(Field::kCustomTileset, s, to.custom_gfx_ids[s], p.sheets[s], "Slot");
    if (p.animated_gfx >= 0)
      add(Field::kAnimatedGraphics, 0, d->animated_gfx(), p.animated_gfx,
          "Anim GFX");
    if (colors) {
      add(Field::kMainPalette, 0, to.main_palette, p.main_palette, "Main");
      add(Field::kAreaPalette, 0, d->area_palette(), p.area_palette, "Area");
      add(Field::kAreaSpecificBgColor, 0, to.area_specific_bg_color, p.backdrop,
          "Backdrop");
    }
  } else {
    if (e.SharedEnemyPhase(t) &&
        (p.sprite_graphics[0] != p.sprite_graphics[1] ||
         p.sprite_graphics[0] != p.sprite_graphics[2] ||
         p.sprite_palettes[0] != p.sprite_palettes[1] ||
         p.sprite_palettes[0] != p.sprite_palettes[2]))
      return absl::FailedPreconditionError(
          tr("This map shares one enemy set across phases."));
    for (int ph = 0; ph < (e.SharedEnemyPhase(t) ? 1 : 3); ++ph) {
      add(Field::kSpriteGraphics, ph, d->sprite_graphics(ph),
          p.sprite_graphics[ph], "Spriteset P");
      add(Field::kSpritePalette, ph, d->sprite_palette(ph),
          p.sprite_palettes[ph], "Spr Pal P");
    }
  }
  if (bad)
    return absl::InvalidArgumentError(
        tr("Preset holds an out-of-range value."));

  return absl::OkStatus();
}

void DrawRegionalPresets(const PresetEnv& e) {
  static RegionalPresets presets;
  static std::map<std::string, std::array<char, 64>> name_bufs;  // per project
  static std::map<std::string, std::string> selected;            // per project
  ImGui::PushID(e.path.c_str());
  auto* state = ImGui::GetStateStorage();
  if (const auto st = presets.Load(e.path); !st.ok()) {
    ImGui::TextWrapped("%s", st.ToString().c_str());
    ImGui::PopID();
    return;
  }
  const auto& list = presets.entries();
  const auto kind_key = ImGui::GetID("Kind");
  int kind = state->GetInt(kind_key, 0);
  if (ImGui::RadioButton(tr("Backgrounds"), kind == 0))
    kind = 0;
  ImGui::SameLine();
  if (ImGui::RadioButton(tr("Enemy sets"), kind == 1))
    kind = 1;
  state->SetInt(kind_key, kind);
  const bool enemies = kind == 1;
  const auto* d = e.Target(enemies);
  if (!d || (enemies && d->parent() != d->index())) {
    ImGui::TextDisabled("%s", tr("Area unavailable."));
    ImGui::PopID();
    return;
  }
  // Screen appearance can be local. Enemy selectors always belong to the
  // parent, including when this child has its own background.
  bool phases_match = true;
  absl::Status target_status;
  if (enemies) {
    target_status =
        e.check({d->index(), OverworldPropertyField::kSpriteGraphics, 0,
                 d->sprite_graphics(0)});
    if (!target_status.ok())
      ImGui::TextWrapped("%s", target_status.ToString().c_str());
  }
  if (enemies) {
    ImGui::TextWrapped(tr("Screen $%02X uses enemy settings for area $%02X. "
                          "Placements stay put."),
                       e.selected_screen, d->index());
    if (e.SharedEnemyPhase(d->index())) {
      for (int ph = 1; ph < 3; ++ph) {
        if (d->sprite_graphics(ph) != d->sprite_graphics(0) ||
            d->sprite_palette(ph) != d->sprite_palette(0)) {
          ImGui::TextWrapped("%s",
                             tr("Stored enemy phases differ. Resolve them "
                                "before using a shared preset."));
          phases_match = false;
          break;
        }
      }
      if (phases_match)
        ImGui::TextDisabled("%s", tr("All phases share this set."));
    }
  } else {
    ImGui::Text(tr("Background target $%02X"), d->index());
  }
  const auto key = e.path + (enemies ? "/enemies" : "/backgrounds");
  auto& buf = name_bufs[key];
  auto& sel = selected[key];
  std::optional<RegionalPreset> chosen;
  bool available = false;
  for (const auto& p : list) {
    if (p.enemies != enemies)
      continue;
    available = true;
    gui::IdScope id(static_cast<int>(&p - list.data()));
    if (ImGui::Selectable(
            absl::StrFormat("%s  (src $%02X)", p.name, p.source_map).c_str(),
            sel == p.name))
      sel = p.name;
  }
  for (const auto& p : list)
    if (p.enemies == enemies && p.name == sel)
      chosen = p;
  if (!available)
    ImGui::TextDisabled("%s", tr("No presets yet"));
  const auto colors_key = ImGui::GetID("Colors");
  bool colors = !enemies && state->GetBool(colors_key, false);
  if (!enemies && ImGui::Checkbox(tr("Include map colors"), &colors))
    state->SetBool(colors_key, colors);
  const auto confirm_key =
      ImGui::GetID((std::string(enemies ? "Enemies/" : "Background/") + sel +
                    "/" + buf.data())
                       .c_str());
  bool confirm = state->GetBool(confirm_key, false);
  if (chosen && phases_match) {
    std::vector<OverworldPropertyEdit> edits;
    std::vector<std::string> lines;
    auto st = BuildPresetEdits(e, *chosen, colors, edits, lines);
    if (st.ok() && target_status.ok()) {
      for (const auto& edit : edits) {
        st = e.check(edit);
        if (!st.ok())
          break;
      }
    }
    for (const auto& l : lines)
      ImGui::TextUnformatted(l.c_str());
    if (!st.ok())
      ImGui::TextWrapped("%s", st.ToString().c_str());
    else if (target_status.ok() && edits.empty())
      ImGui::TextDisabled("%s", tr("Already matches"));
    {
      gui::DisabledScope off(!target_status.ok() || !st.ok() || edits.empty());
      if (ImGui::Button(tr("Apply preset"))) {
        auto apply = [&]() -> absl::Status {
          for (const auto& edit : edits)
            RETURN_IF_ERROR(e.check(edit));
          return e.apply(edits);
        };
        e.report(apply());
      }
    }
  }
  ImGui::Separator();
  ImGui::SetNextItemWidth(gui::ScaledPx(160.0f));
  if (ImGui::InputTextWithHint("##PresetName", tr("Preset name"), buf.data(),
                               buf.size())) {
    confirm = false;
    state->SetBool(confirm_key, false);
  }
  const std::string name = std::string(absl::StripAsciiWhitespace(buf.data()));
  const bool exists = std::any_of(list.begin(), list.end(), [&](const auto& p) {
    return p.enemies == enemies && p.name == name;
  });
  if (exists || chosen) {
    if (ImGui::Checkbox(tr("Allow changes to saved presets"), &confirm))
      state->SetBool(confirm_key, confirm);
  }
  {
    gui::DisabledScope off(!phases_match || name.empty() ||
                           (exists && !confirm));
    if (ImGui::Button(exists ? tr("Replace") : tr("Save current"))) {
      RegionalPreset np;
      np.name = name;
      np.enemies = enemies;
      np.source_map = d->index();
      np.world = PresetWorld(*e.data, np.source_map);
      const auto from = d->area_render_properties();
      for (int s = 0; s < 8; ++s)
        np.sheets[s] = from.custom_gfx_ids[s];
      np.animated_gfx = d->animated_gfx();
      np.main_palette = from.main_palette;
      np.area_palette = d->area_palette();
      np.backdrop = from.area_specific_bg_color;
      for (int ph = 0; ph < 3; ++ph) {
        const int phase = e.SharedEnemyPhase(np.source_map) ? 0 : ph;
        np.sprite_graphics[ph] = d->sprite_graphics(phase);
        np.sprite_palettes[ph] = d->sprite_palette(phase);
      }
      auto status = presets.Save(np, exists);
      if (status.ok()) {
        sel = name;
        buf.fill(0);
        state->SetBool(confirm_key, false);
      }
      e.report(status);
      ImGui::PopID();
      return;
    }
  }
  if (chosen) {
    {
      gui::DisabledScope off(!confirm || name.empty() || exists);
      if (ImGui::Button(tr("Rename"))) {
        auto st = presets.Rename(chosen->name, enemies, name);
        if (st.ok())
          sel = name;
        e.report(st);
      }
    }
    ImGui::SameLine();
    gui::DisabledScope off(!confirm);
    if (ImGui::Button(tr("Delete"))) {
      e.report(presets.Remove(chosen->name, enemies));
      sel.clear();
      state->SetBool(confirm_key, false);
    }
  }
  ImGui::PopID();
}

}  // namespace

void DrawAreaGraphicsControls(OverworldEditor* editor,
                              const std::function<void()>& draw_tile8_tab) {
  if (!editor || !editor->rom_ || !editor->rom_->is_loaded() ||
      !editor->overworld_.is_loaded()) {
    ImGui::TextDisabled("%s",
                        tr("Load an overworld ROM to inspect area graphics."));
    return;
  }

  const int selected_map = editor->current_map_;
  const auto* selected = editor->overworld_.overworld_map(selected_map);
  const int property_map =
      selected && !selected->uses_native_screen_appearance()
          ? selected->parent()
          : selected_map;
  const auto* map = editor->overworld_.overworld_map(property_map);
  if (!map) {
    ImGui::TextDisabled("%s", tr("Current overworld map not loaded."));
    return;
  }

  const auto version =
      zelda3::OverworldVersionHelper::GetVersion(*editor->rom_);
  const bool supports_v2 =
      zelda3::OverworldVersionHelper::SupportsCustomBGColors(version);
  const bool supports_v3 =
      zelda3::OverworldVersionHelper::SupportsCustomTileGFX(version);
  const bool custom_main_pal =
      supports_v2 &&
      editor->rom_->size() > zelda3::OverworldCustomMainPaletteEnabled &&
      (*editor->rom_)[zelda3::OverworldCustomMainPaletteEnabled] != 0;
  const auto roomset_source = map->roomset_source();
  const bool custom_tile_gfx =
      roomset_source == zelda3::OverworldRoomsetSource::kCustomTileGroups;
  const auto can_edit = [&](OverworldPropertyField field, int index = 0) {
    if (!editor->map_properties_system_) {
      return false;
    }
    return editor->map_properties_system_
        ->CheckPropertyEditSupported({property_map, field, index, 0})
        .ok();
  };

  const bool native_layout = rom::IsNativeSpecialOverworldLayout(
      editor->overworld_.resolved_layout().lyra_layout);
  // The layout admits custom slot assignments as one field family.
  // Validate the exact slot and value again at edit time.
  const bool slots_allowed =
      custom_tile_gfx && can_edit(OverworldPropertyField::kCustomTileset, 0);
  const bool native_descriptor =
      native_layout || map->uses_native_screen_appearance() ||
      (supports_v3 && !can_edit(OverworldPropertyField::kCustomTileset, 0));

  auto apply_prop = [&](OverworldPropertyField field, int index, int value) {
    editor->status_.Update(editor->ApplyOverworldPropertyEdit(
        {property_map, field, index, value}));
  };

  const bool shared_group =
      !custom_tile_gfx && !native_descriptor &&
      roomset_source == zelda3::OverworldRoomsetSource::kSharedSessionGroup &&
      editor->game_data_ && editor->game_data_->gfx_groups_loaded;
  uint8_t area_gfx = map->area_graphics();
  const bool group_editable =
      shared_group && area_gfx < editor->game_data_->room_blockset_ids.size();
  // Parent owns property edits. The canvas resolves the selected screen's
  // world window, project transfers and live edits before drawing this panel.
  const auto* display_map = selected ? selected : map;
  const gfx::SnesPalette& map_palette = display_map->current_palette();

  const std::string mode_badge =
      custom_tile_gfx ? std::string(tr("Custom"))
      : roomset_source == zelda3::OverworldRoomsetSource::kSharedSessionGroup
          ? absl::StrFormat("%s $%02X", tr("Group"), area_gfx)
          : std::string(tr("Native"));
  const std::string banner_text =
      selected_map != property_map
          ? absl::StrFormat("Area $%02X (Map $%02X) · %s", property_map,
                            selected_map, mode_badge)
          : absl::StrFormat("Area $%02X · %s", property_map, mode_badge);

  const bool show_enable_gfx_save =
      group_editable && !core::FeatureFlags::get().kSaveGfxGroups;
  const bool has_win_mgr = editor->dependencies_.window_manager != nullptr;
  const bool has_project = editor->dependencies_.project != nullptr;
  const bool show_hover_details = editor->show_tile_hover_tooltips();
  const auto& style = ImGui::GetStyle();
  const float icon_btn_size = ImGui::GetFrameHeight();

  // The area heading itself discloses the sheet controls.
  const bool settings_open = ImGui::TreeNodeEx(
      "##AreaGfxSettings",
      ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth |
          ImGuiTreeNodeFlags_FramePadding,
      "%s", banner_text.c_str());
  ImGui::SetItemTooltip("%s", tr("Sheet size, assignments and presets"));
  const bool has_copy_sheet_set =
      slots_allowed && editor->game_data_ && native_layout;
  const bool has_regional_presets =
      custom_tile_gfx && native_layout && editor->game_data_ && has_project &&
      !editor->dependencies_.project->filepath.empty();
  const bool has_custom_gfx_toggle = supports_v3 && !native_descriptor;
  const bool has_anim_gfx =
      custom_tile_gfx && (!native_descriptor || native_layout);
  const bool has_area_group = !has_anim_gfx && !native_descriptor;
  const bool has_tools = has_copy_sheet_set || has_regional_presets ||
                         has_custom_gfx_toggle || has_anim_gfx ||
                         has_area_group;

  auto* storage = ImGui::GetStateStorage();
  const auto size_key = ImGui::GetID("##OwPreferredSheetWidth");
  const auto fit_key = ImGui::GetID("##OwFitSheetWidth");
  bool fit = storage->GetBool(fit_key, true);

  const float gfx_byte_w =
      std::max(gui::ScaledPx(52.0f), ImGui::CalcTextSize("FF").x +
                                         style.FramePadding.x * 2.0f +
                                         gui::ScaledPx(8.0f));
  int sheet_width = storage->GetInt(size_key, 144);
  if (settings_open) {
    if (ImGui::Checkbox(tr("Fit sheets to panel"), &fit))
      storage->SetBool(fit_key, fit);
    if (!fit) {
      ImGui::SetNextItemWidth(
          std::min(gui::ScaledPx(320.0f), ImGui::GetContentRegionAvail().x));
      if (ImGui::SliderInt("##OwSheetSize", &sheet_width, 96, 384,
                           tr("Sheet size  %d px"),
                           ImGuiSliderFlags_AlwaysClamp)) {
        storage->SetInt(size_key, sheet_width);
      }
    }

    if (has_tools) {
      ImGui::Separator();
      gui::IdScope tools_scope("OwAreaGfxToolsBody");

      // A session-local donor, not a new ROM graphics group. Read its
      // assignments again at Apply so a changed map cannot paste stale IDs.
      if (has_copy_sheet_set && ImGui::TreeNode(tr("Copy sheet set"))) {
        ImGui::PushID(editor->game_data_);
        auto* state = ImGui::GetStateStorage();
        const auto source_key = ImGui::GetID("SheetSetSource");
        int donor = state->GetInt(source_key, selected_map);
        if (ImGui::SmallButton(tr("Use this map"))) {
          donor = selected_map;
          state->SetBool(ImGui::GetID("SheetSetColors"), false);
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(gui::ScaledPx(58.0f));
        ImGui::InputScalar("##SheetSetMap", ImGuiDataType_S32, &donor, nullptr,
                           nullptr, "%02X",
                           ImGuiInputTextFlags_CharsHexadecimal);
        state->SetInt(source_key, donor);
        const auto* src =
            donor >= 0 && donor < editor->overworld_.materialized_map_count()
                ? editor->overworld_.overworld_map(donor)
                : nullptr;
        const auto* dst =
            display_map->uses_native_screen_appearance() ? display_map : map;
        const int target = dst->index();
        const auto* data = editor->game_data_;
        if (!src || src->roomset_source() !=
                        zelda3::OverworldRoomsetSource::kCustomTileGroups) {
          ImGui::TextWrapped("%s", tr("Choose a map with custom sheets."));
        } else if (src->parent() == dst->parent() &&
                   !src->uses_native_screen_appearance() &&
                   !dst->uses_native_screen_appearance()) {
          ImGui::TextWrapped("%s", tr("Select another area to use this set."));
        } else if (data->OverworldMapWindowWorld(donor) !=
                       data->OverworldMapWindowWorld(target) ||
                   (donor >> 6) != (target >> 6)) {
          ImGui::TextWrapped("%s", tr("Different sheet banks. Matching IDs "
                                      "may show different art."));
        } else {
          ImGui::Text(tr("Source $%02X → target $%02X"), donor, target);
          ImGui::TextWrapped(
              "%s", tr("Background IDs only. $FF inherits the world default."));
          const auto from = src->area_render_properties();
          const auto to = dst->area_render_properties();
          using Field = OverworldPropertyField;
          std::vector<OverworldPropertyEdit> edits;
          for (int s = 0; s < 8; ++s) {
            if (from.custom_gfx_ids[s] == to.custom_gfx_ids[s])
              continue;
            ImGui::Text(tr("Slot %d   $%02X → $%02X"), s, to.custom_gfx_ids[s],
                        from.custom_gfx_ids[s]);
            edits.push_back(
                {target, Field::kCustomTileset, s, from.custom_gfx_ids[s]});
          }
          if (edits.empty())
            ImGui::TextDisabled("%s", tr("Sheet IDs match"));
          const auto colors_key = ImGui::GetID("SheetSetColors");
          bool colors = state->GetBool(colors_key, false);
          if (ImGui::Checkbox(tr("Include map colors"), &colors))
            state->SetBool(colors_key, colors);
          if (colors) {
            const auto add = [&](Field field, const char* label, int before,
                                 int after) {
              if (before == after)
                return;
              ImGui::Text("%s   $%02X → $%02X", label, before, after);
              edits.push_back({target, field, 0, after});
            };
            add(Field::kMainPalette, tr("Main"), to.main_palette,
                from.main_palette);
            add(Field::kAreaPalette, tr("Area"), dst->area_palette(),
                src->area_palette());
            add(Field::kAreaSpecificBgColor, tr("Backdrop"),
                to.area_specific_bg_color, from.area_specific_bg_color);
          }
          if (src->HasGraphicsPreview() || src->HasGraphicsDisplayOverride() ||
              dst->HasGraphicsPreview() || dst->HasGraphicsDisplayOverride())
            ImGui::TextWrapped(
                "%s", tr("Project art stays local. Only sheet assignments "
                         "and selected colors transfer."));
          if (from.appearance_flags || to.appearance_flags)
            ImGui::TextWrapped("%s",
                               tr("Screen overrides may change the result."));
          if (!edits.empty() && ImGui::Button(tr("Apply sheet set"))) {
            auto apply_set = [&]() -> absl::Status {
              if (!editor->map_properties_system_)
                return absl::FailedPreconditionError(
                    "Map properties unavailable");
              for (const auto& edit : edits) {
                RETURN_IF_ERROR(
                    editor->map_properties_system_->CheckPropertyEditSupported(
                        edit));
              }
              return editor->ApplyOverworldPropertyEdits(edits,
                                                         "Copy sheet set");
            };
            editor->status_.Update(apply_set());
          }
        }
        ImGui::PopID();
        ImGui::TreePop();
      }

      if (has_regional_presets && ImGui::TreeNode(tr("Regional presets"))) {
        const auto* dst =
            display_map->uses_native_screen_appearance() ? display_map : map;
        gui::DisabledScope preview_busy(editor->area_palette_preview_.active());
        DrawRegionalPresets(PresetEnv{
            editor->overworld_.resolved_layout().lyra_layout.revision == 5,
            editor->game_data_, dst,
            editor->overworld_.overworld_map(display_map->parent()),
            selected_map, editor->dependencies_.project->filepath,
            [editor](const OverworldPropertyEdit& edit) -> absl::Status {
              if (!editor->map_properties_system_)
                return absl::FailedPreconditionError(
                    "Map properties unavailable");
              return editor->map_properties_system_->CheckPropertyEditSupported(
                  edit);
            },
            [editor](const std::vector<OverworldPropertyEdit>& edits) {
              return editor->ApplyOverworldPropertyEdits(edits,
                                                         "Regional preset");
            },
            [editor](const absl::Status& st) { editor->status_.Update(st); }});
        ImGui::TreePop();
      }

      if (has_custom_gfx_toggle) {
        bool custom_gfx_enabled = custom_tile_gfx;
        if (ImGui::Checkbox(tr("Custom GFX"), &custom_gfx_enabled)) {
          editor->status_.Update(
              editor->SetZSCustomTileGfxGroupsEnabled(custom_gfx_enabled));
        }
        if (has_anim_gfx || has_area_group) {
          ImGui::SameLine();
        }
      }
      if (has_anim_gfx) {
        uint8_t anim = map->animated_gfx();
        const bool can_anim =
            can_edit(OverworldPropertyField::kAnimatedGraphics);
        {
          gui::DisabledScope disabled(!can_anim);
          if (SheetByte(tr("Anim GFX"), &anim, 0xFF, gfx_byte_w)) {
            apply_prop(OverworldPropertyField::kAnimatedGraphics, 0, anim);
          }
        }
        ImGui::SameLine();
        const uint8_t anim_sheet = map->animated_sheet();
        if (ImGui::SmallButton(absl::StrFormat(ICON_MD_EDIT
                                               " Anim $%02X##EditAnimSheet",
                                               anim_sheet)
                                   .c_str())) {
          OpenGraphicsSheetRequestEvent req;
          req.sheet_id = static_cast<int>(anim_sheet);
          req.palette = MakeOverworldSlotPaletteSelection(*map, 7);
          req.oosg_world =
              editor->game_data_
                  ? editor->game_data_->OverworldMapWindowWorld(selected_map)
                  : zelda3::WindowWorldForOverworldMap(selected_map);
          req.switch_to_graphics = true;
          req.open_pixel_editor = true;
          if (auto* bus = ContentRegistry::Context::event_bus()) {
            bus->Publish(req);
          } else {
            editor->status_.Update(
                editor->OpenSheetInGraphicsEditor(anim_sheet));
          }
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              "Edit animated sheet $%02X in Pixel Editor (Anim GFX $%02X)",
              anim_sheet, anim);
        }
      } else if (has_area_group) {
        const bool can_area_gfx =
            can_edit(OverworldPropertyField::kAreaGraphics);
        {
          gui::DisabledScope disabled(!can_area_gfx);
          if (SheetByte(tr("Area Group"), &area_gfx, 0xFF, gfx_byte_w)) {
            apply_prop(OverworldPropertyField::kAreaGraphics, 0, area_gfx);
          }
        }
      }
    }
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_MD_PALETTE " Open Palette Editor")) {
      if (auto* mgr =
              static_cast<EditorManager*>(editor->dependencies_.custom_data)) {
        (void)mgr->EnsureEditorAssetsLoaded(EditorType::kPalette);
        mgr->SwitchToEditor(EditorType::kPalette, true);
      }
    }
    if (has_win_mgr && ImGui::MenuItem(ICON_MD_LAYERS " Open GFX Groups")) {
      editor->dependencies_.window_manager->OpenWindow(
          OverworldPanelIds::kGfxGroups);
    }
    if (has_project &&
        ImGui::MenuItem(ICON_MD_IMAGE " Import Project Graphics...")) {
      editor->status_.Update(editor->OpenProjectGraphicsSource());
    }
    if (show_enable_gfx_save) {
      ImGui::Separator();
      if (ImGui::MenuItem(ICON_MD_WARNING " Enable Gfx Save")) {
        core::FeatureFlags::get().kSaveGfxGroups = true;
      }
    }
    ImGui::Separator();
  }

  const auto& layout = CurrentOverworldLayout().graphics;
  if (ImGui::BeginTabBar("##OverworldAreaGraphicsTabs")) {
    for (const auto& tab : layout.tabs) {
      if (tab == "sheets") {
        if (ImGui::BeginTabItem(tr("Sheets & Palettes"))) {
          const auto rows =
              OverworldPagePaletteRows(editor->overworld_, selected_map);
          const auto world =
              editor->game_data_
                  ? editor->game_data_->OverworldMapWindowWorld(selected_map)
                  : zelda3::WindowWorldForOverworldMap(selected_map);
          // Count materialized overworld maps referencing each BG sheet (blast radius).
          std::array<int, zelda3::kNumGfxSheets> bg_sheet_map_counts{};
          const auto* graphics = editor->game_data_;
          const auto plane =
              graphics ? graphics->OverworldMapWindowWorld(selected_map)
                       : zelda3::WindowWorldForOverworldMap(selected_map);
          auto world_sheet = [&](uint16_t id, const auto& world) {
            if (!graphics || !world)
              return false;
            return graphics->gfx_sheet_window
                       ? graphics->gfx_sheet_window->ContainsSheet(id)
                       : graphics->HasSourceWorldSheetForWorld(id, *world);
          };
          const auto render_props = display_map->area_render_properties();
          const int total_ow_maps = editor->overworld_.materialized_map_count();
          for (int mid = 0; mid < total_ow_maps; ++mid) {
            const auto* om = editor->overworld_.overworld_map(mid);
            if (!om)
              continue;
            const auto other = graphics
                                   ? graphics->OverworldMapWindowWorld(mid)
                                   : zelda3::WindowWorldForOverworldMap(mid);
            std::array<bool, zelda3::kNumGfxSheets> seen_in_map{};
            for (int s = 0; s < 8; ++s) {
              const uint8_t sh = om->static_graphics(s);
              if (!om->GraphicsSlotHasSource(s))
                continue;
              if (plane != other &&
                  (world_sheet(sh, plane) || world_sheet(sh, other)))
                continue;
              if (sh < zelda3::kNumGfxSheets && !seen_in_map[sh]) {
                seen_in_map[sh] = true;
                ++bg_sheet_map_counts[sh];
              }
            }
          }

          const float fit_w =
              std::clamp(ImGui::GetContentRegionAvail().x * 0.5f -
                             2.0f * style.CellPadding.x - 1.0f,
                         gui::ScaledPx(104.0f), gui::ScaledPx(192.0f));
          const float fit_preview_cap = gui::ScaledPx(layout.preview);
          const float target_w =
              fit ? fit_w : gui::ScaledPx(static_cast<float>(sheet_width));
          const float hex_w =
              std::max(gui::ScaledPx(36.0f), ImGui::CalcTextSize("FF").x +
                                                 2.0f * style.FramePadding.x);
          const float actions_w = icon_btn_size * 2 + style.ItemInnerSpacing.x;
          const float cell_w =
              std::max(target_w, hex_w + style.ItemInnerSpacing.x + actions_w) +
              2.0f * style.CellPadding.x + 1.0f;
          const auto sheet_columns = [cell_w](int slots) {
            return std::clamp(
                static_cast<int>(ImGui::GetContentRegionAvail().x / cell_w), 1,
                slots);
          };
          const auto position_preview = [fit, fit_preview_cap, target_w]() {
            const float available = ImGui::GetContentRegionAvail().x;
            const float desired =
                fit ? std::min(available, fit_preview_cap) : target_w;
            const float width =
                std::max(1.0f, std::floor(std::min(available, desired)));
            if (available > width) {
              ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                                   std::floor((available - width) * 0.5f));
            }
            return width;
          };
          const int columns =
              layout.columns == 0
                  ? sheet_columns(8)
                  : std::clamp(
                        static_cast<int>(ImGui::GetContentRegionAvail().x /
                                         (hex_w + actions_w +
                                          style.ItemInnerSpacing.x +
                                          2 * style.CellPadding.x + 1)),
                        1, layout.columns);
          gui::StyleVarGuard slot_spacing(
              ImGuiStyleVar_ItemSpacing,
              ImVec2(style.ItemSpacing.x,
                     std::max(2.0f, std::floor(style.ItemSpacing.y * 0.5f))));
          gui::StyleVarGuard slot_cell_pad(
              ImGuiStyleVar_CellPadding,
              ImVec2(style.CellPadding.x, gui::ScaledPx(layout.gap)));
          for (const auto& section : layout.sections) {
            if (section == "tiles") {
              if (ImGui::BeginTable("##OwSheetSlotGrid", columns,
                                    ImGuiTableFlags_SizingStretchSame |
                                        ImGuiTableFlags_BordersInnerV |
                                        ImGuiTableFlags_RowBg |
                                        ImGuiTableFlags_NoPadOuterX)) {
                for (int slot = 0; slot < 8; ++slot) {
                  if (slot % columns == 0) {
                    ImGui::TableNextRow();
                  }
                  ImGui::TableNextColumn();
                  gui::IdScope slot_id(slot);
                  const uint16_t resolved = display_map->static_graphics(slot);
                  const int preview_row = rows[slot];
                  const gfx::SnesPalette slot_palette =
                      OverworldSlotPreviewPalette(map_palette, slot,
                                                  preview_row);

                  auto open_slot_in_graphics = [editor, map = display_map, slot,
                                                preview_row,
                                                world](uint16_t sheet_id) {
                    if (sheet_id == 0xFF || sheet_id >= zelda3::kNumGfxSheets) {
                      return;
                    }
                    const zelda3::GameData* owner = editor->game_data_;
                    const int source_map_id = map->index();
                    auto pal = MakeOverworldSlotPaletteSelection(*map, slot,
                                                                 preview_row);
                    auto ctx_or = MakeOverworldSlotGraphicsEditContext(
                        *map, slot, owner, preview_row);
                    if (ctx_or.ok()) {
                      auto preview_map =
                          std::make_shared<zelda3::OverworldMap>(*map);
                      ctx_or->refresh_palettes =
                          [editor, owner, source_map_id, slot](
                              GraphicsEditContext& target_ctx) -> absl::Status {
                        if (editor->game_data_ != owner ||
                            !editor->overworld_.is_loaded()) {
                          return absl::FailedPreconditionError(
                              "Overworld graphics source session has changed");
                        }
                        const auto* live_map =
                            editor->overworld_.overworld_map(source_map_id);
                        if (live_map == nullptr) {
                          return absl::FailedPreconditionError(
                              "Overworld source map is unavailable");
                        }
                        auto refreshed = MakeOverworldSlotGraphicsEditContext(
                            *live_map, slot, owner,
                            OverworldPagePaletteRows(editor->overworld_,
                                                     source_map_id)[slot]);
                        if (!refreshed.ok()) {
                          return refreshed.status();
                        }
                        return UpdateGraphicsContextPalettes(
                            target_ctx, std::move(*refreshed));
                      };
                      ctx_or->resolve_live_source = ctx_or->refresh_palettes;
                      ctx_or->preview_revision =
                          [editor, owner,
                           source_map_id]() -> absl::StatusOr<uint64_t> {
                        if (editor->game_data_ != owner ||
                            !editor->overworld_.is_loaded()) {
                          return absl::FailedPreconditionError(
                              "Overworld source session changed");
                        }
                        const auto* live_map =
                            editor->overworld_.overworld_map(source_map_id);
                        if (live_map == nullptr) {
                          return absl::FailedPreconditionError(
                              "Overworld source map unavailable");
                        }
                        constexpr uint64_t kPrime = 1099511628211ULL;
                        uint64_t hash = 1469598103934665603ULL;
                        auto add = [&](uint64_t value) {
                          hash = (hash ^ value) * kPrime;
                        };
                        for (int s = 0; s < 8; ++s) {
                          add(live_map->static_graphics(s));
                        }
                        for (const auto& tile :
                             editor->overworld_.Tiles16ForMap(source_map_id)) {
                          for (const auto& quadrant : tile.tiles_info) {
                            add(gfx::TileInfoToWord(quadrant));
                          }
                        }
                        const auto& placements = editor->overworld_.GetMapTiles(
                            zelda3::WorldForOverworldMap(source_map_id));
                        const int local =
                            source_map_id -
                            zelda3::WorldForOverworldMap(source_map_id) * 0x40;
                        const int x0 = (local % 8) * 32;
                        const int y0 = (local / 8) * 32;
                        for (int x = x0; x < x0 + 32; ++x) {
                          if (x >= static_cast<int>(placements.size()) ||
                              y0 + 32 >
                                  static_cast<int>(placements[x].size())) {
                            return absl::FailedPreconditionError(
                                "Overworld source grid changed");
                          }
                          for (int y = y0; y < y0 + 32; ++y) {
                            add(placements[x][y]);
                          }
                        }
                        return hash;
                      };
                      ctx_or->render_preview = [editor, preview_map, owner,
                                                source_map_id]()
                          -> absl::StatusOr<usage_preview::PreviewImage> {
                        if (editor->game_data_ != owner ||
                            !editor->overworld_.is_loaded()) {
                          return absl::FailedPreconditionError(
                              "Overworld graphics source session has changed");
                        }
                        std::set<uint16_t> ids;
                        for (int s = 0; s < 8; ++s) {
                          ids.insert(preview_map->static_graphics(s));
                        }
                        ids.insert(preview_map->animated_sheet());
                        preview_map->SetGraphicsSheetOverrides(
                            usage_preview::SnapshotSessionSheets(ids, owner));
                        if (const auto* live_map =
                                editor->overworld_.overworld_map(
                                    source_map_id)) {
                          preview_map->SetGraphicsPreview(
                              live_map->graphics_preview());
                          preview_map->SetGraphicsDisplayOverride(
                              live_map->graphics_display_override());
                        }
                        RETURN_IF_ERROR(preview_map->BuildTileset());
                        auto definitions =
                            editor->overworld_.Tiles16ForMap(source_map_id);
                        RETURN_IF_ERROR(preview_map->BuildTiles16Gfx(
                            definitions, static_cast<int>(definitions.size())));
                        const int world =
                            zelda3::WorldForOverworldMap(source_map_id);
                        RETURN_IF_ERROR(preview_map->BuildBitmap(
                            editor->overworld_.GetMapTiles(world)));
                        usage_preview::PreviewImage image;
                        image.width = 512;
                        image.height = 512;
                        image.pixels = preview_map->bitmap_data();
                        image.index0_transparent = false;
                        const auto& palette = preview_map->current_palette();
                        for (size_t i = 0;
                             i < palette.size() && i < image.colors.size();
                             ++i) {
                          const auto rgb = palette[i].rgb();
                          image.colors[i] =
                              SDL_Color{static_cast<uint8_t>(rgb.x),
                                        static_cast<uint8_t>(rgb.y),
                                        static_cast<uint8_t>(rgb.z), 255};
                        }
                        return image;
                      };
                      auto* mgr = static_cast<EditorManager*>(
                          editor->dependencies_.custom_data);
                      ctx_or->return_to_source = [editor, mgr,
                                                  source_map_id]() {
                        if (mgr != nullptr) {
                          mgr->SwitchToEditor(EditorType::kOverworld, true);
                          editor->SelectMapForEditing(source_map_id, false);
                          if (editor->dependencies_.window_manager) {
                            editor->dependencies_.window_manager->OpenWindow(
                                OverworldPanelIds::kAreaGraphics);
                          }
                        } else if (auto* bus =
                                       ContentRegistry::Context::event_bus()) {
                          bus->Publish(
                              JumpToMapRequestEvent::Create(source_map_id));
                        }
                      };
                    }

                    OpenGraphicsSheetRequestEvent req;
                    req.sheet_id = static_cast<int>(sheet_id);
                    req.palette = std::move(pal);
                    if (ctx_or.ok()) {
                      req.source_context = std::move(*ctx_or);
                    }
                    req.oosg_world = world;
                    req.switch_to_graphics = true;
                    req.open_pixel_editor = true;

                    if (auto* bus = ContentRegistry::Context::event_bus()) {
                      bus->Publish(req);
                      return;
                    }
                    if (auto* mgr = static_cast<EditorManager*>(
                            editor->dependencies_.custom_data)) {
                      const auto loaded =
                          mgr->EnsureEditorAssetsLoaded(EditorType::kGraphics);
                      if (!loaded.ok()) {
                        editor->status_.Update(loaded);
                        return;
                      }
                      if (auto* ed_set = mgr->GetCurrentEditorSet();
                          ed_set && ed_set->GetGraphicsEditor()) {
                        if (req.oosg_world.has_value()) {
                          ed_set->GetGraphicsEditor()->SetOosgEditWorld(
                              *req.oosg_world);
                        }
                        const auto opened =
                            ed_set->GetGraphicsEditor()->OpenSheet(
                                req.sheet_id, std::move(req.palette),
                                std::move(req.source_context),
                                req.open_pixel_editor);
                        editor->status_.Update(opened);
                        if (opened.ok() && req.switch_to_graphics) {
                          mgr->SwitchToEditor(EditorType::kGraphics, true);
                        }
                        return;
                      }
                    }
                    editor->status_.Update(
                        editor->OpenSheetInGraphicsEditor(sheet_id));
                  };

                  const bool is_unused =
                      resolved == 0xFF ||
                      !display_map->GraphicsSlotHasSource(slot);
                  const bool is_shared_global =
                      !is_unused && !world_sheet(resolved, plane);
                  const int consumer_maps =
                      (!is_unused && resolved < zelda3::kNumGfxSheets)
                          ? bg_sheet_map_counts[resolved]
                          : 0;
                  const bool is_source_backed =
                      !is_unused && is_shared_global &&
                      editor->game_data_ != nullptr &&
                      editor->game_data_->gfx_sheet_source &&
                      editor->game_data_->gfx_sheet_source->sheets().contains(
                          resolved);
                  const std::string sheet_label =
                      (!is_unused && editor->dependencies_.project != nullptr)
                          ? core::GetGraphicsSheetLabel(
                                *editor->dependencies_.project, resolved)
                          : std::string{};
                  const float slot_w = ImGui::GetContentRegionAvail().x;
                  const char* header = tr(kSlotHeaders[slot]);
                  // Keep the resolved bank and impact visible even with hover previews off.
                  const std::string bank =
                      is_unused          ? tr("Empty")
                      : is_source_backed ? tr("Source")
                      : is_shared_global ? tr("Shared")
                      : plane
                          ? std::string(zelda3::GfxSheetWindowWorldName(*plane))
                          : tr("Unknown");
                  const std::string badge =
                      is_unused ? std::string("—")
                      : is_source_backed
                          ? absl::StrFormat("Src%d", consumer_maps)
                      : is_shared_global
                          ? absl::StrFormat("S%d", consumer_maps)
                          : absl::StrFormat("%dm", consumer_maps);
                  const std::string title =
                      absl::StrFormat("%s $%02X", header, resolved);
                  const auto show_source = [&]() {
                    if (!ImGui::BeginItemTooltip())
                      return;
                    ImGui::Text("%s · %s", title.c_str(), bank.c_str());
                    const auto active_name =
                        plane && world_sheet(resolved, plane)
                            ? core::GraphicsSheetLabelForWorld(
                                  sheet_label, static_cast<int>(*plane))
                            : sheet_label;
                    if (!active_name.empty())
                      ImGui::TextUnformatted(active_name.c_str());
                    if (custom_tile_gfx)
                      ImGui::TextUnformatted(
                          render_props.custom_gfx_ids[slot] == 0xFF
                              ? tr("World default")
                              : tr("Explicit assignment"));
                    if (is_unused) {
                      ImGui::TextUnformatted(tr("No source"));
                    } else {
                      ImGui::Text(
                          tr("Shared %dm (%s) · Used by %d overworld maps"),
                          consumer_maps, bank.c_str(), consumer_maps);
                      if (is_source_backed)
                        ImGui::TextUnformatted(tr(
                            "Saving publishes edits to project source files."));
                      if (is_shared_global)
                        ImGui::TextUnformatted(
                            tr("Edits affect every area and blockset using "
                               "this sheet."));
                      else
                        ImGui::TextUnformatted(
                            tr("Scoped to this world's OOSG bank."));
                    }
                    ImGui::EndTooltip();
                  };
                  const float title_w = ImGui::CalcTextSize(title.c_str()).x;
                  const float pill_w = ImGui::CalcTextSize(badge.c_str()).x;
                  if (title_w + style.ItemInnerSpacing.x + pill_w <= slot_w)
                    ImGui::TextUnformatted(title.c_str());
                  else
                    ImGui::Text("S%d $%02X", slot, resolved);
                  show_source();
                  if (ImGui::GetItemRectSize().x + style.ItemInnerSpacing.x +
                          pill_w <=
                      slot_w) {
                    ImGui::SameLine(0, 0);
                    const float pad_x = std::max(
                        0.0f, slot_w - ImGui::GetItemRectSize().x - pill_w);
                    if (pad_x > style.ItemInnerSpacing.x) {
                      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad_x);
                    } else {
                      ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                                           style.ItemInnerSpacing.x);
                    }
                  }
                  if (is_unused)
                    ImGui::TextDisabled("%s", badge.c_str());
                  else
                    ImGui::TextColored(is_shared_global ? gui::GetWarningColor()
                                                        : gui::GetInfoColor(),
                                       "%s", badge.c_str());
                  show_source();

                  const float preview_w = position_preview();
                  const float preview_h = preview_w * (32.0f / 128.0f);
                  auto* preview = SyncSlotSheetPreview(
                      editor->game_data_, resolved, slot_palette, world);
                  const bool ready = preview && preview->texture();
                  auto draw_slot = [&](ImVec2 size) {
                    ImGui::Image((ImTextureID)(intptr_t)preview->texture(),
                                 size);
                  };
                  if (ready) {
                    ImGui::Image((ImTextureID)(intptr_t)preview->texture(),
                                 ImVec2(preview_w, preview_h));
                  } else {
                    const ImVec2 origin = ImGui::GetCursorScreenPos();
                    ImGui::Dummy(ImVec2(preview_w, preview_h));
                    ImGui::GetWindowDrawList()->AddRect(
                        origin,
                        ImVec2(origin.x + preview_w, origin.y + preview_h),
                        ImGui::GetColorU32(ImGuiCol_Border));
                  }
                  const bool custom_slot =
                      custom_tile_gfx &&
                      (native_layout || !native_descriptor) &&
                      can_edit(OverworldPropertyField::kCustomTileset, slot);
                  const bool group_slot =
                      group_editable && slot >= 3 && slot <= 6;
                  gui::GfxSheetDragPayload drop{};
                  if ((custom_slot || group_slot) &&
                      gui::AcceptGfxSheetDrop(&drop) &&
                      drop.owner == editor->game_data_ && editor->game_data_ &&
                      editor->game_data_
                              ->GraphicsSheetPixels(
                                  drop.sheet_id,
                                  editor->game_data_->OverworldMapWindowWorld(
                                      selected_map))
                              .size() == 0x1000 &&
                      zelda3::GetGfxSheetStorageKind(drop.sheet_id) !=
                          zelda3::GfxSheetStorageKind::kCompressed2bpp) {
                    if (custom_slot)
                      apply_prop(OverworldPropertyField::kCustomTileset, slot,
                                 drop.sheet_id);
                    else
                      editor->status_.Update(
                          editor->EditVanillaAreaGfxGroupSlot(
                              area_gfx, slot - 3, drop.sheet_id));
                  }
                  if (ImGui::IsItemHovered()) {
                    if (gui::TileSelectorWidget::ShouldShowHoverTooltip(
                            show_hover_details, ImGui::GetIO().KeyAlt)) {
                      ImGui::BeginTooltip();
                      if (ready) {
                        draw_slot(gui::ScaledSize(256.0f, 64.0f));
                      }
                      ImGui::Text(
                          tr("Sheet $%02X, palette row %d %s"), resolved,
                          preview_row,
                          zelda3::OverworldMap::SlotUsesHighPaletteHalf(slot)
                              ? tr("high")
                              : tr("low"));
                      ImGui::TextDisabled(tr("Double-click thumbnail to edit"));
                      ImGui::EndTooltip();
                    }
                    if (!is_unused &&
                        ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                      open_slot_in_graphics(resolved);
                    }
                  }

                  const bool inline_actions =
                      slot_w >= hex_w + style.ItemInnerSpacing.x + actions_w;
                  const float input_w = std::max(
                      1.0f, slot_w - (inline_actions
                                          ? style.ItemInnerSpacing.x + actions_w
                                          : 0.0f));
                  auto draw_edit_slot_tooltip = [&]() {
                    if (!ImGui::IsItemHovered(
                            ImGuiHoveredFlags_AllowWhenDisabled)) {
                      return;
                    }
                    if (is_unused) {
                      ImGui::SetTooltip("%s",
                                        tr("Assign a sheet before editing"));
                      return;
                    }
                    const std::string tip =
                        absl::StrFormat("Edit Sheet $%02X %s", resolved,
                                        tr("in Graphics Editor (keeps map "
                                           "palette & live preview)"));
                    ImGui::SetTooltip("%s", tip.c_str());
                  };
                  auto draw_edit_slot_button = [&](const char* btn_id_suffix) {
                    gui::DisabledScope disabled(is_unused);
                    const std::string btn_label = absl::StrFormat(
                        ICON_MD_EDIT "##%s_%d", btn_id_suffix, slot);
                    if (gui::CenteredIconButton(btn_label.c_str(),
                                                icon_btn_size)) {
                      open_slot_in_graphics(resolved);
                    }
                    draw_edit_slot_tooltip();
                  };
                  if (slot == 0 && custom_tile_gfx && !custom_slot &&
                      editor->map_properties_system_) {
                    const auto reason =
                        editor->map_properties_system_
                            ->CheckPropertyEditSupported(
                                {property_map,
                                 OverworldPropertyField::kCustomTileset, slot,
                                 0});
                    if (!reason.ok())
                      ImGui::TextWrapped("%s", reason.ToString().c_str());
                  }
                  if (custom_slot) {
                    uint8_t raw_val = map->custom_tileset(slot);
                    if (SheetByte("##SlotVal", &raw_val, 0xFF, input_w)) {
                      apply_prop(OverworldPropertyField::kCustomTileset, slot,
                                 raw_val);
                    }
                    if (inline_actions) {
                      ImGui::SameLine(0, style.ItemInnerSpacing.x);
                    }
                    if (gui::CenteredIconButton(ICON_MD_SEARCH
                                                "##CustomSlotSearch",
                                                icon_btn_size)) {
                      ImGui::OpenPopup("##CustomSlotSheetPicker");
                    }
                    if (ImGui::IsItemHovered()) {
                      ImGui::SetTooltip(
                          tr("Choose sheet for slot %d ($FF uses the "
                             "world default, now $%02X)"),
                          slot, resolved);
                    }
                    if (slot_w >= actions_w) {
                      ImGui::SameLine(0, style.ItemInnerSpacing.x);
                    }
                    draw_edit_slot_button("CustomSlotOpen");
                    DrawSheetPickerPopup(
                        "##CustomSlotSheetPicker", raw_val,
                        /*allow_default_ff=*/true,
                        /*allow_inherit_00=*/false, editor->game_data_,
                        slot_palette, world, [&](uint8_t picked) {
                          apply_prop(OverworldPropertyField::kCustomTileset,
                                     slot, picked);
                        });
                  } else if (group_slot) {
                    uint8_t group_val =
                        editor->game_data_
                            ->room_blockset_ids[area_gfx][slot - 3];
                    if (SheetByte("##GroupSlotVal", &group_val, 0xFE,
                                  input_w)) {
                      editor->status_.Update(
                          editor->EditVanillaAreaGfxGroupSlot(
                              area_gfx, slot - 3, group_val));
                    }
                    if (inline_actions) {
                      ImGui::SameLine(0, style.ItemInnerSpacing.x);
                    }
                    if (gui::CenteredIconButton(ICON_MD_SEARCH
                                                "##GroupSlotSearch",
                                                icon_btn_size)) {
                      ImGui::OpenPopup("##VanillaSlotSheetPicker");
                    }
                    if (ImGui::IsItemHovered()) {
                      ImGui::SetTooltip(tr("Choose the shared group sheet for "
                                           "slot %d ($00 inherits "
                                           "main, now $%02X)"),
                                        slot, resolved);
                    }
                    if (slot_w >= actions_w) {
                      ImGui::SameLine(0, style.ItemInnerSpacing.x);
                    }
                    draw_edit_slot_button("GroupSlotOpen");
                    DrawSheetPickerPopup(
                        "##VanillaSlotSheetPicker", group_val,
                        /*allow_default_ff=*/false, /*allow_inherit_00=*/true,
                        editor->game_data_, slot_palette, world,
                        [&](uint8_t picked) {
                          editor->status_.Update(
                              editor->EditVanillaAreaGfxGroupSlot(
                                  area_gfx, slot - 3, picked));
                        });
                  } else {
                    draw_edit_slot_button("StaticSlotOpen");
                  }
                }
                ImGui::EndTable();
              }
              if (editor->renderer_) {
                gfx::Arena::Get().ProcessTextureQueue(editor->renderer_);
              }

            } else if (section == "sprites") {
              // Active Scene Sprite Sheets (Spr0–Spr3) for the current game phase.
              if (editor->game_data_ != nullptr) {
                const int spr_phase = std::clamp(editor->game_state_, 0, 2);
                uint8_t spr_gfx = map->sprite_graphics(spr_phase);
                const std::string spr_hdr = absl::StrFormat(
                    "Sprite Sheets (P%d · Set $%02X)###OwAreaSpriteSheets",
                    spr_phase, spr_gfx);
                ImGui::Separator();
                if (ImGui::CollapsingHeader(spr_hdr.c_str())) {
                  const bool can_spr_gfx = can_edit(
                      OverworldPropertyField::kSpriteGraphics, spr_phase);
                  {
                    gui::DisabledScope disabled(!can_spr_gfx);
                    if (SheetByte(
                            absl::StrFormat("Spriteset P%d", spr_phase).c_str(),
                            &spr_gfx, 0xFF, gfx_byte_w)) {
                      apply_prop(OverworldPropertyField::kSpriteGraphics,
                                 spr_phase, spr_gfx);
                    }
                  }
                  const int spr_cols = sheet_columns(4);
                  // OBJ palettes belong to OAM entries, not CHR sheets. Prefer the
                  // row covering most tiles of this slot in the selected phase.
                  std::array<std::array<int, 8>, 4> votes{};
                  const std::string hack_name =
                      editor->project()
                          ? editor->project()->hack_manifest.hack_name()
                          : std::string{};
                  if (const auto* sprites =
                          editor->overworld_.mutable_sprites(spr_phase)) {
                    for (const auto& sprite : *sprites) {
                      if (sprite.deleted() || sprite.map_id() != map->parent())
                        continue;
                      const auto* layout =
                          zelda3::SpriteOamRegistry::ResolvePreviewLayout(
                              sprite.id(), hack_name,
                              {zelda3::SpritePreviewScope::kOverworld,
                               std::nullopt,
                               static_cast<uint16_t>(map->parent()),
                               std::pair{int{sprite.nx()}, int{sprite.ny()}}});
                      if (!layout || layout->NeedsArt())
                        continue;
                      for (const auto& tile : layout->tiles) {
                        if (tile.tile_id > 0x1FF || tile.palette >= 8)
                          continue;
                        const int slot =
                            zelda3::SpriteSlotForTile(tile.tile_id) - 4;
                        if (slot >= 0)
                          votes[slot][tile.palette] += tile.size_16x16 ? 4 : 1;
                      }
                    }
                  }
                  if (spr_gfx < editor->game_data_->spriteset_ids.size() &&
                      ImGui::BeginTable("##OwSpriteSlotGrid", spr_cols,
                                        ImGuiTableFlags_SizingStretchSame |
                                            ImGuiTableFlags_BordersInnerV |
                                            ImGuiTableFlags_NoPadOuterX)) {
                    const auto& set_slots =
                        editor->game_data_->spriteset_ids[spr_gfx];
                    for (int ss = 0; ss < 4; ++ss) {
                      if (ss % spr_cols == 0) {
                        ImGui::TableNextRow();
                      }
                      ImGui::TableNextColumn();
                      gui::IdScope ss_id(ss);
                      const uint8_t raw_id = set_slots[ss];
                      const uint16_t resolved_spr =
                          raw_id == 0xFF
                              ? 0xFF
                              : static_cast<uint16_t>(
                                    raw_id >= 0xDF ? raw_id : 115 + raw_id);
                      ImGui::TextDisabled("Spr%d", ss);
                      ImGui::SameLine();
                      if (resolved_spr == 0xFF ||
                          resolved_spr >= zelda3::kNumGfxSheets) {
                        ImGui::TextDisabled("Empty");
                      } else {
                        ImGui::Text("$%02X", resolved_spr);
                        const auto& counts = votes[ss];
                        const auto best =
                            std::max_element(counts.begin(), counts.end());
                        const int obj =
                            *best ? static_cast<int>(best - counts.begin())
                                  : (ss < 2 ? 5 : 6);
                        GraphicsPaletteSelection selection;
                        selection.row = 8 + obj;
                        selection.custom_palette = map_palette;
                        selection.label =
                            absl::StrFormat("Map %02X P%d OBJ %d", map->index(),
                                            spr_phase, obj);
                        gfx::SnesPalette spr_pal_preview;
                        if (map_palette.size() >= (selection.row + 1) * 16) {
                          for (int c = 0; c < 16; ++c)
                            spr_pal_preview.AddColor(
                                map_palette[selection.row * 16 + c]);
                        }
                        const auto* data = editor->game_data_;
                        const auto world =
                            data->OverworldMapWindowWorld(selected_map);
                        const auto pixels =
                            data->GraphicsSheetPixels(resolved_spr, world);
                        auto key = MakeOverworldSheetPreviewKey(
                            resolved_spr,
                            data->GraphicsSheetRevision(resolved_spr, world),
                            spr_pal_preview);
                        // A shared sheet number can refer to distinct window pages.
                        if (world)
                          key.palette_hash ^=
                              (1ull + static_cast<uint64_t>(*world)) << 56;
                        auto* preview =
                            spr_pal_preview.empty() || pixels.empty()
                                ? nullptr
                                : SheetPreviewCache().Sync(key, pixels,
                                                           spr_pal_preview);
                        if (ImGui::GetContentRegionAvail().x >=
                            ImGui::CalcTextSize("Spr0 $FF").x +
                                style.ItemInnerSpacing.x + icon_btn_size) {
                          ImGui::SameLine(0, style.ItemInnerSpacing.x);
                        }
                        if (gui::CenteredIconButton(
                                absl::StrFormat(ICON_MD_EDIT "##OwSprEdit_%d",
                                                ss)
                                    .c_str(),
                                icon_btn_size)) {
                          OpenGraphicsSheetRequestEvent req;
                          req.sheet_id = static_cast<int>(resolved_spr);
                          if (!spr_pal_preview.empty())
                            req.palette = selection;
                          req.oosg_world = world;
                          req.switch_to_graphics = true;
                          req.open_pixel_editor = true;
                          if (auto* bus =
                                  ContentRegistry::Context::event_bus()) {
                            bus->Publish(req);
                          } else {
                            editor->status_.Update(
                                editor->OpenSheetInGraphicsEditor(
                                    resolved_spr));
                          }
                        }
                        if (ImGui::IsItemHovered()) {
                          ImGui::SetTooltip(
                              tr("Edit sprite sheet $%02X in Graphics Editor"),
                              resolved_spr);
                        }
                        if (preview && preview->texture()) {
                          const float pw = position_preview();
                          ImGui::Image(
                              (ImTextureID)(intptr_t)preview->texture(),
                              ImVec2(pw, pw * (32.0f / 128.0f)));
                        }
                      }
                    }
                    ImGui::EndTable();
                  }
                  if (editor->renderer_) {
                    gfx::Arena::Get().ProcessTextureQueue(editor->renderer_);
                  }
                }
              }

            } else {
              ImGui::Separator();
              if (layout.palettes_inline ||
                  ImGui::CollapsingHeader(tr("Palettes"),
                                          ImGuiTreeNodeFlags_DefaultOpen)) {
                const float pal_byte_w = std::max(
                    gui::ScaledPx(52.0f), ImGui::CalcTextSize("FF").x +
                                              style.FramePadding.x * 2.0f +
                                              gui::ScaledPx(8.0f));
                const float pal_col_min_w =
                    ImGui::CalcTextSize("Spr Pal P0").x + pal_byte_w +
                    2.0f *
                        (ImGui::GetFrameHeight() + style.ItemInnerSpacing.x) +
                    style.ItemSpacing.x + style.CellPadding.x * 2.0f +
                    gui::ScaledPx(12.0f);
                const int pal_cols =
                    ImGui::GetContentRegionAvail().x >= pal_col_min_w * 2.0f
                        ? 2
                        : 1;
                if (ImGui::BeginTable("##OwAreaPaletteTable", pal_cols,
                                      ImGuiTableFlags_SizingStretchSame)) {
                  ImGui::TableNextRow();
                  ImGui::TableNextColumn();
                  uint8_t area_pal = map->area_palette();
                  const bool can_area_pal =
                      can_edit(OverworldPropertyField::kAreaPalette);
                  {
                    gui::DisabledScope disabled(!can_area_pal);
                    if (SheetByte(tr("Area Pal"), &area_pal, 0xFF,
                                  pal_byte_w)) {
                      apply_prop(OverworldPropertyField::kAreaPalette, 0,
                                 area_pal);
                    }
                  }
                  ImGui::SameLine();
                  if (ImGui::Button(layout.palette_labels
                                        ? "Edit###EditOwPalSet"
                                        : ICON_MD_EDIT "###EditOwPalSet")) {
                    if (auto* bus = ContentRegistry::Context::event_bus()) {
                      OpenPalettesetRequestEvent req;
                      req.overworld = true;
                      req.palette_set_id = area_pal;
                      req.switch_to_graphics = false;
                      bus->Publish(req);
                    }
                  }
                  if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(tr("Open Overworld PaletteSet $%02X "
                                         "(Aux1/Aux2/Anim colors & "
                                         "1-click extended clone)"),
                                      area_pal);
                  }
                  ImGui::SameLine();
                  editor->ConfigureAreaPalettePreview();
                  DrawAreaPalettePicker(
                      editor->area_palette_preview_, can_area_pal,
                      [&]() {
                        return editor->AreaPaletteScopeFor(property_map);
                      },
                      property_map, map->area_palette(), &editor->status_);

                  uint8_t main_pal = map->render_main_palette();
                  const bool can_main_pal =
                      custom_main_pal &&
                      can_edit(OverworldPropertyField::kMainPalette);
                  {
                    gui::DisabledScope disabled(!can_main_pal);
                    if (SheetByte(tr("Main Pal"), &main_pal, 0xFF,
                                  pal_byte_w)) {
                      apply_prop(OverworldPropertyField::kMainPalette, 0,
                                 main_pal);
                    }
                  }
                  if (!can_main_pal && supports_v2 && !custom_main_pal &&
                      ImGui::IsItemHovered(
                          ImGuiHoveredFlags_AllowWhenDisabled)) {
                    ImGui::SetTooltip(
                        tr("Enable Custom Main to edit per-area main palette"));
                  }

                  if (pal_cols == 2) {
                    ImGui::TableNextColumn();
                  } else {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                  }
                  const int phase = std::clamp(editor->game_state_, 0, 2);
                  uint8_t spr_pal = map->sprite_palette(phase);
                  const bool can_spr_pal =
                      can_edit(OverworldPropertyField::kSpritePalette, phase);
                  {
                    gui::DisabledScope disabled(!can_spr_pal);
                    if (SheetByte(
                            absl::StrFormat("%s P%d", tr("Spr Pal"), phase)
                                .c_str(),
                            &spr_pal, 0xFF, pal_byte_w)) {
                      apply_prop(OverworldPropertyField::kSpritePalette, phase,
                                 spr_pal);
                    }
                  }

                  if (supports_v2) {
                    bool mp_enabled = custom_main_pal;
                    if (ImGui::Checkbox(tr("Custom Main"), &mp_enabled)) {
                      editor->status_.Update(
                          editor->SetZSCustomMainPaletteEnabled(mp_enabled));
                    }
                  }
                  ImGui::EndTable();
                }
                if (ImGui::TreeNode(tr("Palette Swatches"))) {
                  DrawPaletteStrip(map->current_palette(), show_hover_details);
                  ImGui::TreePop();
                }
              }
            }
          }
          ImGui::EndTabItem();
        }

      } else if (ImGui::BeginTabItem(tr("Tile8 Grid"))) {
        if (draw_tile8_tab) {
          draw_tile8_tab();
        } else {
          ImGui::TextDisabled("%s", tr("Tile8 grid unavailable."));
        }
        ImGui::EndTabItem();
      }
    }
    ImGui::EndTabBar();
  }
}

}  // namespace yaze::editor
