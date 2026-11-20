#include "app/editor/overworld/ui/tiles/area_graphics_controls.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "app/editor/overworld/ui/tiles/overworld_sheet_preview.h"

#include "absl/strings/str_format.h"
#include "app/editor/editor_manager.h"
#include "app/editor/overworld/maps/map_properties.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "core/features.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze::editor {
namespace {

void DrawPaletteStrip(const gfx::SnesPalette& palette) {
  if (palette.empty()) {
    ImGui::TextDisabled(tr("Palette not loaded."));
    return;
  }
  const int color_count = static_cast<int>(palette.size());
  const int rows = std::min(8, (color_count + 15) / 16);
  const float cell = 12.0f;
  const float pad = 1.0f;
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const ImU32 border = ImGui::GetColorU32(ImGuiCol_Border);

  for (int row = 0; row < rows; ++row) {
    for (int col = 0; col < 16; ++col) {
      const int idx = row * 16 + col;
      if (idx >= color_count) {
        break;
      }
      const ImVec2 p0(origin.x + col * (cell + pad),
                      origin.y + row * (cell + pad));
      const ImVec2 p1(p0.x + cell, p0.y + cell);
      const auto& color = palette[idx];
      const ImVec4 rgba(color.rgb().x / 255.0f, color.rgb().y / 255.0f,
                        color.rgb().z / 255.0f, 1.0f);
      draw_list->AddRectFilled(p0, p1, ImGui::GetColorU32(rgba));
      draw_list->AddRect(p0, p1, border);
      if (ImGui::IsMouseHoveringRect(p0, p1)) {
        ImGui::BeginTooltip();
        ImGui::Text(tr("Row %d Col %X (#%02X): $%04X"), row, col, idx,
                    color.snes());
        ImGui::EndTooltip();
      }
    }
  }
  ImGui::Dummy(ImVec2(16 * (cell + pad), rows * (cell + pad) + 2.0f));
}

OverworldSheetPreviewCache& SheetPreviewCache() {
  static OverworldSheetPreviewCache cache;
  return cache;
}

gfx::Bitmap* SyncSlotSheetPreview(zelda3::GameData* data, uint16_t sheet,
                                  const gfx::SnesPalette& slot_palette) {
  if (!data || !data->sheet_store.HasSheet(sheet) || slot_palette.empty()) {
    return nullptr;
  }
  const auto pixels = data->sheet_store.Sheet(sheet);
  const auto key = MakeOverworldSheetPreviewKey(
      sheet, data->sheet_store.Revision(sheet), slot_palette);
  return SheetPreviewCache().Sync(key, pixels, slot_palette);
}

void DrawSheetPickerPopup(const char* popup_id, uint8_t current_value,
                          bool allow_default_ff, bool allow_inherit_00,
                          zelda3::GameData* data,
                          const gfx::SnesPalette& slot_palette,
                          const std::function<void(uint8_t)>& on_select) {
  if (!ImGui::BeginPopup(popup_id)) {
    return;
  }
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

  ImGui::BeginChild("##AreaGfxSheetPickerList", ImVec2(290.0f, 260.0f),
                    ImGuiChildFlags_None);
  const int limit = zelda3::kNumGfxSheets;
  for (int id = 0; id < limit; ++id) {
    if (allow_inherit_00 && id == 0) {
      continue;
    }
    if (zelda3::GetGfxSheetStorageKind(static_cast<uint16_t>(id)) ==
        zelda3::GfxSheetStorageKind::kCompressed2bpp) {
      continue;
    }
    if (!data || !data->sheet_store.HasSheet(static_cast<uint16_t>(id))) {
      continue;
    }
    gui::IdScope sheet_id(id);
    if (auto* preview = SyncSlotSheetPreview(data, static_cast<uint16_t>(id),
                                             slot_palette)) {
      if (auto* tex = preview->texture()) {
        ImGui::Image((ImTextureID)(intptr_t)tex, ImVec2(64.0f, 16.0f));
        ImGui::SameLine();
      }
    }
    const std::string label = absl::StrFormat("Sheet $%02X (%d)", id, id);
    if (ImGui::Selectable(label.c_str(), current_value == id)) {
      on_select(static_cast<uint8_t>(id));
      ImGui::CloseCurrentPopup();
    }
  }
  ImGui::EndChild();
  ImGui::EndPopup();
}

}  // namespace

void DrawAreaGraphicsControls(OverworldEditor* editor) {
  if (!editor || !editor->rom_ || !editor->rom_->is_loaded() ||
      !editor->overworld_.is_loaded()) {
    ImGui::TextDisabled(tr("Load an overworld ROM to inspect area graphics."));
    return;
  }

  const int selected_map = editor->current_map_;
  const auto* selected = editor->overworld_.overworld_map(selected_map);
  const int property_map = selected ? selected->parent() : selected_map;
  const auto* map = editor->overworld_.overworld_map(property_map);
  if (!map) {
    ImGui::TextDisabled(tr("Current overworld map not loaded."));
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

  const bool native_descriptor =
      map->uses_native_screen_appearance() ||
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
  const gfx::SnesPalette& map_palette = map->current_palette();

  const float grid_width = ImGui::GetContentRegionAvail().x;
  const int columns = grid_width < 520.0f ? 2 : 4;
  if (ImGui::BeginTable(
          "##OwSheetSlotGrid", columns,
          ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_PadOuterX)) {
    for (int slot = 0; slot < 8; ++slot) {
      if (slot % columns == 0) {
        ImGui::TableNextRow();
      }
      ImGui::TableNextColumn();
      gui::IdScope slot_id(slot);
      const uint16_t resolved = map->static_graphics(slot);
      const gfx::SnesPalette slot_palette =
          OverworldSlotPreviewPalette(map_palette, slot);
      ImGui::Text(tr("Slot %d"), slot);
      const float preview_w = std::max(48.0f, ImGui::GetContentRegionAvail().x);
      const float preview_h = preview_w * (32.0f / 128.0f);
      auto* preview =
          SyncSlotSheetPreview(editor->game_data_, resolved, slot_palette);
      if (preview && preview->texture()) {
        ImGui::Image((ImTextureID)(intptr_t)preview->texture(),
                     ImVec2(preview_w, preview_h));
      } else {
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(preview_w, preview_h));
        ImGui::GetWindowDrawList()->AddRect(
            origin, ImVec2(origin.x + preview_w, origin.y + preview_h),
            ImGui::GetColorU32(ImGuiCol_Border));
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(tr("Sheet $%02X, palette row %d %s"), resolved,
                          OverworldSlotPreviewRow(slot),
                          zelda3::OverworldMap::SlotUsesHighPaletteHalf(slot)
                              ? tr("high")
                              : tr("low"));
      }

      const bool custom_slot = custom_tile_gfx && !native_descriptor;
      const bool group_slot = group_editable && slot >= 3 && slot <= 6;
      if (custom_slot) {
        uint8_t raw_val = map->custom_tileset(slot);
        const float input_w =
            std::max(36.0f, ImGui::GetContentRegionAvail().x - 52.0f);
        if (gui::InputHexByte("##SlotVal", &raw_val, 0xFF, input_w)) {
          apply_prop(OverworldPropertyField::kCustomTileset, slot, raw_val);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(ICON_MD_SEARCH)) {
          ImGui::OpenPopup("##CustomSlotSheetPicker");
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(tr("Choose sheet for slot %d ($FF uses the world "
                               "default, now $%02X)"),
                            slot, resolved);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW)) {
          editor->status_.Update(editor->OpenSheetInGraphicsEditor(resolved));
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(tr("Open Sheet $%02X in Graphics Editor"),
                            resolved);
        }
        DrawSheetPickerPopup(
            "##CustomSlotSheetPicker", raw_val, /*allow_default_ff=*/true,
            /*allow_inherit_00=*/false, editor->game_data_, slot_palette,
            [&](uint8_t picked) {
              apply_prop(OverworldPropertyField::kCustomTileset, slot, picked);
            });
      } else if (group_slot) {
        uint8_t group_val =
            editor->game_data_->room_blockset_ids[area_gfx][slot - 3];
        const float input_w =
            std::max(36.0f, ImGui::GetContentRegionAvail().x - 52.0f);
        if (gui::InputHexByte("##GroupSlotVal", &group_val, 0xFE, input_w)) {
          editor->status_.Update(editor->EditVanillaAreaGfxGroupSlot(
              area_gfx, slot - 3, group_val));
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(ICON_MD_SEARCH)) {
          ImGui::OpenPopup("##VanillaSlotSheetPicker");
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              tr("Choose the shared group sheet for slot %d ($00 inherits "
                 "main, now $%02X)"),
              slot, resolved);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW)) {
          editor->status_.Update(editor->OpenSheetInGraphicsEditor(resolved));
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(tr("Open Sheet $%02X in Graphics Editor"),
                            resolved);
        }
        DrawSheetPickerPopup(
            "##VanillaSlotSheetPicker", group_val, /*allow_default_ff=*/false,
            /*allow_inherit_00=*/true, editor->game_data_, slot_palette,
            [&](uint8_t picked) {
              editor->status_.Update(editor->EditVanillaAreaGfxGroupSlot(
                  area_gfx, slot - 3, picked));
            });
      } else {
        ImGui::TextDisabled("$%02X", resolved);
        ImGui::SameLine();
        if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW)) {
          editor->status_.Update(editor->OpenSheetInGraphicsEditor(resolved));
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(tr("Open Sheet $%02X in Graphics Editor"),
                            resolved);
        }
      }
    }
    ImGui::EndTable();
  }
  if (editor->renderer_) {
    gfx::Arena::Get().ProcessTextureQueue(editor->renderer_);
  }

  if (ImGui::CollapsingHeader(tr("Palettes"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::TextDisabled(tr("Area $%02X (Map $%02X)"), property_map,
                        selected_map);
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Palette Editor"))) {
      if (auto* mgr =
              static_cast<EditorManager*>(editor->dependencies_.custom_data)) {
        (void)mgr->EnsureEditorAssetsLoaded(EditorType::kPalette);
        mgr->SwitchToEditor(EditorType::kPalette, true);
      }
    }

    uint8_t area_pal = map->area_palette();
    const bool can_area_pal = can_edit(OverworldPropertyField::kAreaPalette);
    {
      gui::DisabledScope disabled(!can_area_pal);
      if (gui::InputHexByte(tr("Area Pal"), &area_pal, 0xFF, 52.0f)) {
        apply_prop(OverworldPropertyField::kAreaPalette, 0, area_pal);
      }
    }

    if (supports_v2) {
      ImGui::SameLine();
      bool mp_enabled = custom_main_pal;
      if (ImGui::Checkbox(tr("Custom Main##AreaGfxCustomMainPal"),
                          &mp_enabled)) {
        editor->status_.Update(
            editor->SetZSCustomMainPaletteEnabled(mp_enabled));
      }
    }

    uint8_t main_pal = map->render_main_palette();
    const bool can_main_pal =
        custom_main_pal && can_edit(OverworldPropertyField::kMainPalette);
    {
      gui::DisabledScope disabled(!can_main_pal);
      if (gui::InputHexByte(tr("Main Pal"), &main_pal, 0xFF, 52.0f)) {
        apply_prop(OverworldPropertyField::kMainPalette, 0, main_pal);
      }
    }
    if (!can_main_pal) {
      if (supports_v2 && !custom_main_pal &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            tr("Enable Custom Main Palette to edit per-area main palette"));
      }
    }

    const int phase = std::clamp(editor->game_state_, 0, 2);
    uint8_t spr_pal = map->sprite_palette(phase);
    const bool can_spr_pal =
        can_edit(OverworldPropertyField::kSpritePalette, phase);
    ImGui::SameLine();
    {
      gui::DisabledScope disabled(!can_spr_pal);
      if (gui::InputHexByte(
              absl::StrFormat("%s P%d", tr("Spr Pal"), phase).c_str(), &spr_pal,
              0xFF, 52.0f)) {
        apply_prop(OverworldPropertyField::kSpritePalette, phase, spr_pal);
      }
    }

    DrawPaletteStrip(map->current_palette());
  }

  if (ImGui::CollapsingHeader(tr("Area Graphics & Sheets"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    const char* mode_label =
        custom_tile_gfx ? tr("Mode: ZSCustom Per-Map")
        : roomset_source == zelda3::OverworldRoomsetSource::kSharedSessionGroup
            ? tr("Mode: Vanilla / Group")
            : tr("Mode: Native / Independent");
    ImGui::TextDisabled("%s", mode_label);

    if (supports_v3 && !native_descriptor) {
      ImGui::SameLine();
      bool custom_gfx_enabled = custom_tile_gfx;
      if (ImGui::Checkbox(tr("Per-Map Custom GFX"), &custom_gfx_enabled)) {
        editor->status_.Update(
            editor->SetZSCustomTileGfxGroupsEnabled(custom_gfx_enabled));
      }
    }

    if (custom_tile_gfx && !native_descriptor) {
      uint8_t anim = map->animated_gfx();
      const bool can_anim = can_edit(OverworldPropertyField::kAnimatedGraphics);
      {
        gui::DisabledScope disabled(!can_anim);
        if (gui::InputHexByte(tr("Anim GFX"), &anim, 0xFF, 52.0f)) {
          apply_prop(OverworldPropertyField::kAnimatedGraphics, 0, anim);
        }
      }
      ImGui::SameLine();
      ImGui::TextDisabled(tr("-> $%02X"), map->animated_sheet());
    } else if (!native_descriptor) {
      const bool can_area_gfx = can_edit(OverworldPropertyField::kAreaGraphics);
      {
        gui::DisabledScope disabled(!can_area_gfx);
        if (gui::InputHexByte(tr("Area Group"), &area_gfx, 0xFF, 52.0f)) {
          apply_prop(OverworldPropertyField::kAreaGraphics, 0, area_gfx);
        }
      }

      if (editor->dependencies_.window_manager) {
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("GFX Groups"))) {
          editor->dependencies_.window_manager->OpenWindow(
              OverworldPanelIds::kGfxGroups);
        }
      }

      if (group_editable && !core::FeatureFlags::get().kSaveGfxGroups) {
        ImGui::TextColored(
            gui::GetWarningColor(),
            tr("Save Gfx Groups is off; group edits won't save yet."));
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Enable"))) {
          core::FeatureFlags::get().kSaveGfxGroups = true;
        }
      }
    } else {
      ImGui::TextDisabled(
          tr("Area graphics are driven by the native descriptor."));
    }
  }
}

}  // namespace yaze::editor
