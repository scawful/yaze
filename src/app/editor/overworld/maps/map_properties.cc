#include "app/editor/overworld/maps/map_properties.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "app/editor/overworld/maps/overworld_map_metadata.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/gfx/debug/performance/performance_profiler.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/popup_id.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "util/macro.h"
#include "zelda3/overworld/overworld_layout.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze {
namespace editor {

using ImGui::BeginTable;
// HOVER_HINT is defined in util/macro.h
using ImGui::Separator;
using ImGui::TableNextColumn;
using ImGui::Text;

// Using centralized UI constants
namespace {

bool IsValidMapId(int map_id, const zelda3::Overworld* overworld) {
  return overworld && map_id >= 0 &&
         map_id < overworld->materialized_map_count();
}

int EffectivePropertyMapId(
    zelda3::Overworld* overworld, int map_id,
    OverworldPropertyField field = OverworldPropertyField::kAreaSize) {
  if (!overworld || !IsValidMapId(map_id, overworld)) {
    return map_id;
  }
  auto* map = overworld->mutable_overworld_map(map_id);
  if (!map) {
    return map_id;
  }
  if (field == OverworldPropertyField::kScreenAppearance ||
      field == OverworldPropertyField::kScreenColor)
    return map_id;
  if (map->uses_native_screen_appearance()) {
    switch (field) {
      case OverworldPropertyField::kAreaGraphics:
      case OverworldPropertyField::kAreaPalette:
      case OverworldPropertyField::kMainPalette:
      case OverworldPropertyField::kAnimatedGraphics:
      case OverworldPropertyField::kCustomTileset:
      case OverworldPropertyField::kAreaSpecificBgColor:
      case OverworldPropertyField::kSubscreenOverlay:
      case OverworldPropertyField::kMosaicExpanded:
        return map_id;
      default:
        break;
    }
  }
  const int parent = map->parent();
  if (!IsValidMapId(parent, overworld)) {
    return map_id;
  }
  return parent;
}

absl::Status CheckFieldSupported(const Rom* rom,
                                 const zelda3::Overworld* overworld,
                                 const OverworldPropertyEdit& edit) {
  if (!rom || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM is not loaded");
  }
  const auto layout = zelda3::InspectOverworldLayout(
      *rom, overworld
                ? overworld->layout_inspect_options()
                : zelda3::OverworldLayoutOptions::WithProjectRomSettings());
  RETURN_IF_ERROR(layout.CheckOperation(
      zelda3::OverworldLayoutDomain::kMapProperties,
      zelda3::OverworldLayoutOperation::kMutateModel, edit.map_id, 0));
  if (edit.field == OverworldPropertyField::kScreenAppearance ||
      edit.field == OverworldPropertyField::kScreenColor) {
    RETURN_IF_ERROR(rom->CheckLayoutSaveable());
    if (!rom::IsNativeSpecialOverworldLayout(layout.lyra_layout) ||
        layout.lyra_layout.revision != 4 || edit.map_id < 0x80)
      return absl::FailedPreconditionError(
          "This ROM has no screen appearance source records");
    if (edit.field == OverworldPropertyField::kScreenAppearance) {
      if (edit.value != 0 && edit.value != 1 && edit.value != 3)
        return absl::InvalidArgumentError("Invalid screen appearance mode");
    } else if (edit.index < 0 || edit.index >= 128 || edit.value < 0 ||
               edit.value > 0x7FFF) {
      return absl::InvalidArgumentError(
          "Screen colors require a background index and BGR555 value");
    }
    return absl::OkStatus();
  }
  if (rom::IsNativeSpecialOverworldLayout(layout.lyra_layout)) {
    RETURN_IF_ERROR(rom->CheckLayoutSaveable());

    if (edit.field == OverworldPropertyField::kCustomTileset) {
      if (edit.index < 0 || edit.index >= 8 || edit.value < 0 ||
          edit.value > 255)
        return absl::InvalidArgumentError("Invalid graphics slot or sheet ID");
      const int source = EffectivePropertyMapId(
          const_cast<zelda3::Overworld*>(overworld), edit.map_id, edit.field);
      const auto row = rom::LyraLayoutRecord(layout.lyra_layout, rom->data(),
                                             rom->size(), 6, source);
      if (!row || row->size() < 8)
        return absl::FailedPreconditionError(
            "No native sheet assignments for this map");
      return absl::OkStatus();
    }
    if (edit.field == OverworldPropertyField::kMosaic)
      return absl::FailedPreconditionError(
          "Edit native mosaic quadrants instead of the legacy mosaic flag");
    const int owner = EffectivePropertyMapId(
        const_cast<zelda3::Overworld*>(overworld), edit.map_id, edit.field);
    const bool phased = layout.lyra_layout.revision == 5;
    if (owner < 128 &&
        (owner >= 64 || !phased ||
         edit.field == OverworldPropertyField::kSpritePalette) &&
        (edit.field == OverworldPropertyField::kSpriteGraphics ||
         edit.field == OverworldPropertyField::kSpritePalette))
      return absl::FailedPreconditionError(
          "Native light/dark world sprite selector editing is not available");
    if (owner >= 64 && owner < 160 &&
        edit.field == OverworldPropertyField::kMusic && edit.index != 0)
      return absl::FailedPreconditionError(
          "This map shares one music setting; edit phase 0");
    if (!phased && owner >= 128 && owner < 160 &&
        (edit.field == OverworldPropertyField::kSpriteGraphics ||
         edit.field == OverworldPropertyField::kSpritePalette) &&
        edit.index != 0)
      return absl::FailedPreconditionError(
          "This map shares one sprite setting; edit phase 0");
    const auto* map = overworld ? overworld->overworld_map(owner) : nullptr;
    if (map && owner < 160) {
      const int phases = edit.field == OverworldPropertyField::kMusic ? 4 : 3;
      for (int phase = 1; phase < phases; ++phase) {
        if ((edit.field == OverworldPropertyField::kMusic && owner >= 64 &&
             map->area_music(phase) != map->area_music(0)) ||
            (edit.field == OverworldPropertyField::kSpriteGraphics && !phased &&
             owner >= 128 &&
             map->sprite_graphics(phase) != map->sprite_graphics(0)) ||
            (edit.field == OverworldPropertyField::kSpritePalette && !phased &&
             owner >= 128 &&
             map->sprite_palette(phase) != map->sprite_palette(0)))
          return absl::FailedPreconditionError(
              "Stored phases differ; an explicit phase conversion is required");
      }
    }
  }
  const auto version = layout.version;
  const auto* map = overworld ? overworld->overworld_map(edit.map_id) : nullptr;
  const auto* data = map ? map->game_data() : nullptr;
  if (data && data->overworld_palette_layout &&
      data->overworld_palette_layout->has_any_extension()) {
    if (edit.field == OverworldPropertyField::kAreaPalette) {
      const int max_pal_set =
          data->overworld_palette_layout->MaxPaletteSetSelector();
      if (edit.value < 0 || edit.value > max_pal_set) {
        return absl::OutOfRangeError(absl::StrFormat(
            "Oracle palette set must be in 00–%02X", max_pal_set));
      }
    }
    if (edit.field == OverworldPropertyField::kMainPalette) {
      const int max_main = data->overworld_palette_layout->RecordCount(
          gfx::palette_group_internal::OverworldPaletteKind::kMain);
      if (edit.value < 0 || edit.value >= max_main) {
        return absl::OutOfRangeError(absl::StrFormat(
            "Oracle main palette must be in 00–%02X", max_main - 1));
      }
    }
  }
  switch (edit.field) {
    case OverworldPropertyField::kAreaSize:
      if ((edit.value == static_cast<int>(zelda3::AreaSizeEnum::WideArea) ||
           edit.value == static_cast<int>(zelda3::AreaSizeEnum::TallArea)) &&
          !zelda3::OverworldVersionHelper::SupportsAreaEnum(version)) {
        return absl::FailedPreconditionError(
            "Wide and Tall areas require ZSCustomOverworld v3+");
      }
      return absl::OkStatus();
    case OverworldPropertyField::kMainPalette:
    case OverworldPropertyField::kAreaSpecificBgColor:
    case OverworldPropertyField::kMosaicExpanded:
      if (!zelda3::OverworldVersionHelper::SupportsCustomBGColors(version)) {
        return absl::FailedPreconditionError(
            "This field requires ZSCustomOverworld v2+");
      }
      return absl::OkStatus();
    case OverworldPropertyField::kAnimatedGraphics:
      if (!zelda3::OverworldVersionHelper::SupportsAnimatedGFX(version)) {
        return absl::FailedPreconditionError(
            "Animated GFX requires ZSCustomOverworld v3+");
      }
      return absl::OkStatus();
    case OverworldPropertyField::kCustomTileset:
      if (!zelda3::OverworldVersionHelper::SupportsExpandedSpace(version)) {
        return absl::FailedPreconditionError(
            "Custom tile graphics require ZSCustomOverworld v1+");
      }
      return absl::OkStatus();
    case OverworldPropertyField::kSubscreenOverlay:
      if (version == zelda3::OverworldVersion::kVanilla) {
        return absl::FailedPreconditionError(
            "Subscreen layer editing requires ZSCustomOverworld v1+");
      }
      return absl::OkStatus();
    default:
      return absl::OkStatus();
  }
}

int MusicRomAddressForMapState(int map_id, int state) {
  if (map_id >= 0 && map_id < zelda3::kDarkWorldMapIdStart) {
    switch (state) {
      case 0:
        return zelda3::kOverworldMusicBeginning + map_id;
      case 1:
        return zelda3::kOverworldMusicZelda + map_id;
      case 2:
        return zelda3::kOverworldMusicMasterSword + map_id;
      case 3:
        return zelda3::kOverworldMusicAgahnim + map_id;
      default:
        return -1;
    }
  }
  if (map_id >= zelda3::kDarkWorldMapIdStart &&
      map_id < zelda3::kSpecialWorldMapIdStart && state == 0) {
    return zelda3::kOverworldMusicDarkWorld +
           (map_id - zelda3::kDarkWorldMapIdStart);
  }
  return -1;
}

bool WriteRomByteIfValid(Rom* rom, int address, uint8_t value) {
  if (!rom || address < 0 || static_cast<size_t>(address) >= rom->size()) {
    return false;
  }
  (*rom)[address] = value;
  return true;
}

void WriteRomWordIfValid(Rom* rom, int address, uint16_t value) {
  if (!rom || address < 0 || static_cast<size_t>(address + 1) >= rom->size()) {
    return;
  }
  (*rom)[address] = value & 0xFF;
  (*rom)[address + 1] = (value >> 8) & 0xFF;
}

OverworldMapMetadataClipboard CaptureMapMetadataClipboard(
    const zelda3::Overworld& overworld, int map_id) {
  OverworldMapMetadataClipboard clipboard;
  if (!IsValidMapId(map_id, &overworld)) {
    return clipboard;
  }

  const auto* selected_map = overworld.overworld_map(map_id);
  if (!selected_map) {
    return clipboard;
  }

  int source_map_id = map_id;
  if (IsValidMapId(selected_map->parent(), &overworld)) {
    source_map_id = selected_map->parent();
  }
  const auto* map = overworld.overworld_map(source_map_id);
  if (!map) {
    return clipboard;
  }

  clipboard.valid = true;
  clipboard.source_map_id = source_map_id;
  clipboard.area_size = static_cast<int>(map->area_size());
  clipboard.area_graphics = map->area_graphics();
  clipboard.area_palette = map->area_palette();
  clipboard.main_palette = map->main_palette();
  clipboard.animated_graphics = map->animated_gfx();
  clipboard.message_id = map->message_id();
  clipboard.subscreen_overlay = map->subscreen_overlay();
  clipboard.area_specific_bg_color = map->area_specific_bg_color();
  clipboard.mosaic = *const_cast<zelda3::OverworldMap*>(map)->mutable_mosaic();
  clipboard.mosaic_expanded = map->mosaic_expanded();
  for (int i = 0; i < 3; ++i) {
    clipboard.sprite_graphics[i] = map->sprite_graphics(i);
    clipboard.sprite_palette[i] = map->sprite_palette(i);
  }
  for (int i = 0; i < 4; ++i) {
    clipboard.music[i] = map->area_music(i);
  }
  for (int i = 0; i < 8; ++i) {
    clipboard.custom_tilesets[i] = map->custom_tileset(i);
  }
  return clipboard;
}

}  // namespace

int MapPropertiesSystem::CurrentGameState() const {
  return CurrentGameState(local_game_state_);
}

int MapPropertiesSystem::CurrentGameState(int fallback) const {
  return std::clamp(game_state_ ? *game_state_ : fallback, 0, 2);
}

void MapPropertiesSystem::SetCurrentGameState(int game_state) {
  const int clamped_state = std::clamp(game_state, 0, 2);
  local_game_state_ = clamped_state;
  if (game_state_) {
    *game_state_ = clamped_state;
  }
}

void MapPropertiesSystem::PrepareMapForGraphicsRefresh(int map_index) {
  if (!overworld_ || map_index < 0 ||
      map_index >= overworld_->materialized_map_count()) {
    return;
  }
  auto* map = overworld_->mutable_overworld_map(map_index);
  if (!map) {
    return;
  }
  map->set_game_state(CurrentGameState(map->game_state()));
}

void MapPropertiesSystem::DrawCustomBackgroundColorEditor(
    int current_map, bool& show_custom_bg_color_editor) {
  (void)show_custom_bg_color_editor;  // Used by caller for window state
  if (!overworld_->is_loaded()) {
    Text(tr("No overworld loaded"));
    return;
  }

  auto rom_version = zelda3::OverworldVersionHelper::GetVersion(*rom_);
  if (!zelda3::OverworldVersionHelper::SupportsCustomBGColors(rom_version)) {
    Text(tr("Custom background colors require ZSCustomOverworld v2+"));
    return;
  }

  Text(tr("Custom Background Color Editor"));
  Separator();

  // Read enable flag from ROM (not static - must reflect current ROM state)
  bool use_area_specific_bg_color =
      (*rom_)[zelda3::OverworldCustomAreaSpecificBGEnabled] != 0x00;
  const bool native_layout = rom::IsNativeSpecialOverworldLayout(
      overworld_->resolved_layout().lyra_layout);
  {
    gui::DisabledScope disabled(native_layout);
    if (ImGui::Checkbox(tr("Use Area-Specific Background Color"),
                        &use_area_specific_bg_color)) {
      // Update ROM data when checkbox is toggled
      if (!native_layout)
        (*rom_)[zelda3::OverworldCustomAreaSpecificBGEnabled] =
            use_area_specific_bg_color ? 0x01 : 0x00;
    }
  }
  if (native_layout &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        "%s",
        tr("Native special-overworld layouts keep global ASM feature flags "
           "fixed."));
  } else if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s",
        tr("Overrides the shared world background color for this area parent "
           "using a custom SNES BGR555 value."));
  }

  if (use_area_specific_bg_color) {
    // The edit targets the area parent; display that same persistent value.
    const int property_map = EffectivePropertyMapId(
        overworld_, current_map, OverworldPropertyField::kAreaSpecificBgColor);
    const auto* map = overworld_->overworld_map(property_map);
    if (!map) {
      return;
    }
    uint16_t current_color = map->area_specific_bg_color();
    gfx::SnesColor snes_color(current_color);

    if (ImGui::BeginTable("##CustomBgMetaTable", 2,
                          ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed,
                              gui::ScaledPx(116.0f));
      ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextDisabled("%s", tr("Target Area"));
      ImGui::TableSetColumnIndex(1);
      ImGui::Text("$%02X", property_map);
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s",
                          tr("Child screens share their parent area's custom "
                             "background color."));
      }
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextDisabled("%s", tr("SNES BGR555"));
      ImGui::TableSetColumnIndex(1);
      ImGui::Text(tr("0x%04X"), current_color);
      ImGui::EndTable();
    }
    ImGui::Spacing();

    // Convert to ImVec4 for color picker
    ImVec4 color_vec = gui::ConvertSnesColorToImVec4(snes_color);

    if (ImGui::ColorPicker4(
            "Background Color", (float*)&color_vec,
            ImGuiColorEditFlags_DisplayRGB | ImGuiColorEditFlags_DisplayHex)) {
      // Convert back to SNES color and update
      gfx::SnesColor new_snes_color = gui::ConvertImVec4ToSnesColor(color_vec);
      ApplyPropertyEdit({current_map,
                         OverworldPropertyField::kAreaSpecificBgColor, 0,
                         new_snes_color.snes()});
    }
  }
}

void MapPropertiesSystem::DrawOverlayEditor(int current_map,
                                            bool& show_overlay_editor) {
  (void)show_overlay_editor;  // Used by caller for window state
  if (!overworld_->is_loaded()) {
    Text(tr("No overworld loaded"));
    return;
  }

  auto rom_version = zelda3::OverworldVersionHelper::GetVersion(*rom_);

  if (rom_version == zelda3::OverworldVersion::kVanilla) {
    ImGui::TextColored(
        gui::GetWarningColor(), ICON_MD_INFO
        " Enhanced subscreen layer editing requires ZSCustomOverworld v1+");
    ImGui::Separator();
    ImGui::TextWrapped(
        tr("Subscreen layers are a vanilla feature used for atmospheric layers "
           "behind the map (sky, lava, pyramid) or in front of the map (fog, "
           "rain, canopy). ZSCustomOverworld expands this with per-area "
           "configuration."));
    return;
  }

  // Help section
  if (ImGui::CollapsingHeader(ICON_MD_HELP_OUTLINE
                              " What are Subscreen Layers?")) {
    ImGui::Indent();
    ImGui::TextWrapped(
        tr("Subscreen layers composite special area maps (0x80-0x9F) either "
           "behind map backdrop pixels (Background) or semi-transparently over "
           "the terrain (Foreground)."));
    ImGui::Unindent();
    ImGui::Separator();
  }

  // Read enable flag from ROM (not static - must reflect current ROM state)
  bool use_subscreen_overlay =
      (*rom_)[zelda3::OverworldCustomSubscreenOverlayEnabled] != 0x00;
  const bool native_overlay_layout = rom::IsNativeSpecialOverworldLayout(
      overworld_->resolved_layout().lyra_layout);
  {
    gui::DisabledScope disabled(native_overlay_layout);
    if (ImGui::Checkbox(ICON_MD_VISIBILITY
                        " Enable Subscreen Layer for This Area",
                        &use_subscreen_overlay)) {
      if (!native_overlay_layout)
        (*rom_)[zelda3::OverworldCustomSubscreenOverlayEnabled] =
            use_subscreen_overlay ? 0x01 : 0x00;
    }
  }
  if (native_overlay_layout &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        "%s",
        tr("Native special-overworld layouts keep global ASM feature flags "
           "fixed."));
  } else if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        tr("Enable/disable subscreen layer rendering for this area"));
  }

  if (use_subscreen_overlay) {
    auto* map = overworld_->mutable_overworld_map(current_map);
    if (!map) {
      return;
    }
    ImGui::Spacing();
    uint16_t current_overlay = map->subscreen_overlay();
    using Placement = zelda3::SubscreenLayerPlacement;
    const Placement cur_placement = map->subscreen_layer_placement();
    const auto rendered = map->render_subscreen_overlay();
    const auto* header = overworld_->oosv_header_ptr();
    const bool auto_bg = zelda3::IsBackgroundSubscreenOverlay(rendered, header);
    const int screen = zelda3::SubscreenOverlayScreen(rendered, header);
    const bool relocated = header && header->HasRelocatedOverlay(rendered);
    const auto available_for = [&](uint16_t id) {
      return zelda3::HasSubscreenSource(header, id, current_map,
                                        overworld_->materialized_map_count());
    };
    const bool available = available_for(rendered);

    if (ImGui::BeginTable("##SubscreenLayerTable", 2,
                          ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed,
                              gui::ScaledPx(124.0f));
      ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(tr("Layer Map ID"));
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "%s",
            tr("Special area map ID (0x80-0x9F) composited behind or over "
               "terrain. 0x00FF disables the layer."));
      }
      ImGui::TableSetColumnIndex(1);
      ImGui::SetNextItemWidth(-1.0f);
      if (gui::InputHexWord("##SubscreenLayerMapId", &current_overlay,
                            kInputFieldSize + 30)) {
        ApplyPropertyEdit({current_map,
                           OverworldPropertyField::kSubscreenOverlay, 0,
                           current_overlay});
        if (invalidate_overlay_cache_) {
          invalidate_overlay_cache_(current_map);
        }
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            tr("ID of the special area map (0x80-0x9F) used as this area's\n"
               "Background or Foreground subscreen layer (0x00FF disables)."));
      }

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(tr("Placement"));
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "%s", tr("Auto follows the ROM layer classification. Background "
                     "draws behind terrain; Foreground blends on top."));
      }
      ImGui::TableSetColumnIndex(1);
      const auto placement_btn = [&](const char* label, Placement value) {
        const bool selected = (cur_placement == value);
        if (gui::ToggleButton(label, selected)) {
          map->set_subscreen_layer_placement(value);
          if (invalidate_overlay_cache_) {
            invalidate_overlay_cache_(current_map);
          }
        }
      };
      const bool inline_place = ImGui::GetContentRegionAvail().x > 250.0f;
      ImGui::BeginDisabled(!available);
      placement_btn(tr("Auto##SubscreenPlaceAuto"), Placement::kAuto);
      if (inline_place)
        ImGui::SameLine();
      placement_btn(tr("Background##SubscreenPlaceBg"), Placement::kBackground);
      if (inline_place)
        ImGui::SameLine();
      placement_btn(tr("Foreground##SubscreenPlaceFg"), Placement::kForeground);
      ImGui::EndDisabled();
      if (available && cur_placement == Placement::kAuto) {
        ImGui::TextDisabled(tr("Active: %s"),
                            auto_bg ? tr("Background") : tr("Foreground"));
      }

      if (per_screen_subscreen_.bg_is_on && per_screen_subscreen_.set_bg &&
          per_screen_subscreen_.fg_is_on && per_screen_subscreen_.set_fg) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tr("Screen Display"));
        ImGui::TableSetColumnIndex(1);
        const bool is_bg_active = zelda3::ResolveSubscreenLayerIsBackground(
            rendered, cur_placement, header);
        bool show_bg = per_screen_subscreen_.bg_is_on(current_map);
        {
          gui::DisabledScope bg_dis(!available || !is_bg_active);
          if (ImGui::Checkbox(tr("BG##ScreenSubscreenBg"), &show_bg)) {
            per_screen_subscreen_.set_bg(current_map, show_bg);
          }
        }
        ImGui::SameLine();
        bool show_fg = per_screen_subscreen_.fg_is_on(current_map);
        {
          gui::DisabledScope fg_dis(!available || is_bg_active);
          if (ImGui::Checkbox(tr("FG##ScreenSubscreenFg"), &show_fg)) {
            per_screen_subscreen_.set_fg(current_map, show_fg);
          }
        }
      }

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextDisabled("%s", tr("Source"));
      ImGui::TableSetColumnIndex(1);
      if (relocated && !available) {
        ImGui::TextWrapped(
            "Overlay $%02X unavailable. Check both streams and its runtime "
            "profile before changing placement.",
            rendered);
      } else if (relocated) {
        ImGui::TextWrapped(
            "Relocated overlay $%02X (separate from playable terrain).",
            rendered);
      } else if (available) {
        ImGui::TextWrapped(
            "Special-world screen $%02X (edits can affect other areas).",
            screen);
      } else {
        ImGui::TextDisabled("%s", tr("No usable subscreen source"));
      }
      if (!relocated && available && current_overlay == rendered) {
        ImGui::TextDisabled("%s", GetOverlayDescription(rendered).c_str());
      }

      ImGui::EndTable();
    }

    ImGui::Separator();
    const auto apply_preset = [&](uint16_t preset_id, const char* label) {
      const bool active = (current_overlay == preset_id);
      const bool off = preset_id == 0xFF;
      const bool ready = off || available_for(preset_id);
      const auto caption =
          off ? std::string(label)
              : absl::StrFormat(
                    "%s · %s", label,
                    !ready ? "Unavailable"
                    : zelda3::IsBackgroundSubscreenOverlay(preset_id, header)
                        ? "Background"
                        : "Foreground");
      if (ImGui::Selectable(caption.c_str(), active,
                            ready ? ImGuiSelectableFlags_None
                                  : ImGuiSelectableFlags_Disabled)) {
        const auto status = ApplyPropertyEdit(
            {current_map, OverworldPropertyField::kSubscreenOverlay, 0,
             preset_id});
        if (!status.ok())
          return;
        if (auto* updated = overworld_->mutable_overworld_map(current_map))
          updated->set_subscreen_layer_placement(Placement::kAuto);
        if (invalidate_overlay_cache_)
          invalidate_overlay_cache_(current_map);
      }
    };
    if (ImGui::CollapsingHeader(tr("Overlay Presets"))) {
      ImGui::Indent();
      apply_preset(0x0094, tr("0x0094 - Under the Bridge"));
      apply_preset(0x0095, tr("0x0095 - Sky"));
      apply_preset(0x0096, tr("0x0096 - Pyramid"));
      apply_preset(0x009C, tr("0x009C - Lava"));
      apply_preset(0x0093, tr("0x0093 - Curtain"));
      apply_preset(0x0097, tr("0x0097 - Fog"));
      apply_preset(0x009D, tr("0x009D - Fog"));
      apply_preset(0x009E, tr("0x009E - Tree Canopy"));
      apply_preset(0x009F, tr("0x009F - Rain"));
      apply_preset(0x00FF, tr("0x00FF - Disabled (No Layer)"));
      ImGui::Unindent();
    }
  } else {
    ImGui::Spacing();
    ImGui::TextColored(gui::GetDisabledColor(), ICON_MD_BLOCK
                       " No subscreen layers enabled for this area");
  }
}

void MapPropertiesSystem::SetupCanvasContextMenu(
    gui::Canvas& canvas, const OverworldContextTarget& target,
    bool& current_map_lock, int current_mode, project::YazeProject* project,
    SharedClipboard* shared_clipboard) {
  (void)current_mode;  // Explicit context actions are independent of tool mode.
  const int map_id = target.map_id;
  const bool valid_map = target.valid();
  canvas.ClearContextMenuItems();
  // This canvas supplies one complete View menu through editor navigation.
  canvas.SetShowBuiltinContextMenu(false);

  const bool has_metadata = overworld_ && overworld_->is_loaded() &&
                            valid_map && overworld_->overworld_map(map_id);
  const auto describe = [&](int id) -> std::string {
    if (!has_metadata) {
      return absl::StrFormat("0x%02X", id);
    }
    const auto m = BuildOverworldMapMetadata(*overworld_, rom_, project, id,
                                             target.game_state);
    return m.map_name.empty()
               ? absl::StrFormat("%s | %s", m.map_id_label, m.world_label)
               : absl::StrFormat("%s | %s | %s", m.map_id_label, m.world_label,
                                 m.map_name);
  };
  const auto hint = [this](const char* name) -> std::string {
    return shortcut_hint_ && name ? shortcut_hint_(name) : std::string();
  };
  const auto add = [&canvas](gui::CanvasMenuItem item, const char* icon,
                             bool separator_after = false) {
    item.icon = icon;
    item.separator_after = separator_after;
    canvas.AddContextMenuItem(std::move(item));
  };

  // --- Header: where the click landed -------------------------------------
  // Menu rows share a label column. Keep metadata in tooltips so long map
  // names cannot widen every action and its shortcut column.
  auto title = gui::CanvasMenuItem::Disabled(
      valid_map ? absl::StrFormat("Map 0x%02X", map_id) : "Outside Overworld");
  if (valid_map) {
    title.tooltip = describe(map_id);
  }
  add(std::move(title), ICON_MD_MAP, !(valid_map && target.tile16_id >= 0));
  if (valid_map && target.tile16_id >= 0) {
    const int tile_x =
        static_cast<int>(target.world_position.x / kTile16Size) % 32;
    const int tile_y =
        static_cast<int>(target.world_position.y / kTile16Size) % 32;
    auto tile = gui::CanvasMenuItem::Disabled(
        absl::StrFormat("Tile16 0x%03X", target.tile16_id));
    tile.tooltip =
        absl::StrFormat("Tile coordinates: (%d, %d)", tile_x, tile_y);
    add(std::move(tile), ICON_MD_GRID_ON, true);
  }

  // --- Tile ------------------------------------------------------------------
  const bool has_tile = valid_map && target.tile16_id >= 0;
  auto sample_item = gui::CanvasMenuItem::Conditional(
      "Sample Tile16",
      [this, target]() {
        if (sample_tile16_callback_ && target.valid() && target.tile16_id >= 0)
          (void)sample_tile16_callback_(target);
      },
      [this, has_tile]() { return bool(sample_tile16_callback_) && has_tile; });
  // I samples the hovered tile; in Brush/Fill a plain right-click does too.
  sample_item.shortcut = "I";
  add(std::move(sample_item), ICON_MD_COLORIZE);
  if (erase_event_overlay_tile_callback_) {
    const bool has_overlay_tile = valid_map &&
                                  has_event_overlay_tile_callback_ &&
                                  has_event_overlay_tile_callback_(target);
    auto erase_item = gui::CanvasMenuItem::Conditional(
        "Erase Overlay Tile",
        [this, target]() {
          if (erase_event_overlay_tile_callback_ && target.valid()) {
            (void)erase_event_overlay_tile_callback_(target);
          }
        },
        [has_overlay_tile]() { return has_overlay_tile; });
    erase_item.visible_condition = [has_overlay_tile]() {
      return has_overlay_tile;
    };
    add(std::move(erase_item), ICON_MD_CLEAR);
  }
  add(gui::CanvasMenuItem::Conditional(
          "Edit Tile16...",
          [this, target]() {
            if (edit_tile16_callback_ && target.valid() &&
                target.tile16_id >= 0)
              edit_tile16_callback_(target);
          },
          [this, has_tile]() {
            return bool(edit_tile16_callback_) && has_tile;
          }),
      ICON_MD_GRID_VIEW);
  add(gui::CanvasMenuItem::Conditional(
          "Edit Graphics...",
          [this, target]() {
            if (edit_graphics_callback_ && target.valid() &&
                target.tile16_id >= 0) {
              edit_graphics_callback_(target);
            }
          },
          [this, has_tile]() {
            return bool(edit_graphics_callback_) && has_tile;
          }),
      ICON_MD_IMAGE);
  {
    auto live_item = gui::CanvasMenuItem::Conditional(
        "Edit Sheet Live...",
        [this, target]() {
          if (edit_graphics_live_callback_ && target.valid() &&
              target.tile16_id >= 0) {
            edit_graphics_live_callback_(target);
          }
        },
        [this, has_tile]() {
          return bool(edit_graphics_live_callback_) && has_tile;
        });
    live_item.tooltip =
        "Edit this tile's graphics sheet beside the Overworld canvas with live "
        "preview.";
    add(std::move(live_item), ICON_MD_BRUSH);
  }
  {
    auto palette_item = gui::CanvasMenuItem::Conditional(
        "Edit Area Palette...",
        [this, target]() {
          if (edit_area_palette_callback_ && target.valid()) {
            edit_area_palette_callback_(target);
          }
        },
        [this, valid_map]() {
          return bool(edit_area_palette_callback_) && valid_map;
        });
    palette_item.tooltip =
        "Edit this area's palette beside the Overworld canvas with live "
        "preview.";
    add(std::move(palette_item), ICON_MD_PALETTE,
        !bool(save_selection_preset_callback_));
  }
  if (save_selection_preset_callback_) {
    add(gui::CanvasMenuItem::Conditional(
            "Save Selection as Preset...",
            [this]() {
              if (save_selection_preset_callback_) {
                save_selection_preset_callback_();
              }
            },
            [this]() {
              return bool(has_selection_brush_) && has_selection_brush_();
            }),
        ICON_MD_BOOKMARK_ADD, true);
  }

  // --- Map -------------------------------------------------------------------
  auto select_item = gui::CanvasMenuItem::Conditional(
      "Select This Map",
      [this, target]() {
        if (map_selection_callback_ && target.valid())
          map_selection_callback_(target.map_id, false);
      },
      [this, valid_map]() {
        return valid_map && bool(map_selection_callback_);
      });
  // Hidden while this map's area is already the current one.
  select_item.visible_condition = [this, target]() {
    if (!current_map_provider_) {
      return true;
    }
    const int current = current_map_provider_();
    if (current == target.map_id) {
      return false;
    }
    const auto* current_map = overworld_ && IsValidMapId(current, overworld_)
                                  ? overworld_->overworld_map(current)
                                  : nullptr;
    return !(current_map && current_map->parent() == target.parent_map_id);
  };
  add(std::move(select_item), ICON_MD_CHECK);

  auto properties_item = gui::CanvasMenuItem::Conditional(
      "Map Properties...",
      [this, target]() {
        if (!map_selection_callback_ || !target.valid())
          return;
        map_selection_callback_(target.map_id, false);
        if (open_map_properties_callback_)
          open_map_properties_callback_();
      },
      [this, valid_map]() {
        return valid_map && bool(map_selection_callback_) &&
               bool(open_map_properties_callback_);
      });
  properties_item.tooltip = "Double-click the map to open properties.";
  add(std::move(properties_item), ICON_MD_TUNE);

  auto pin_item = gui::CanvasMenuItem::Conditional(
      "Pin Map",
      [this, target, &current_map_lock]() {
        if (!target.valid())
          return;
        if (current_map_lock) {
          current_map_lock = false;
        } else if (map_selection_callback_) {
          map_selection_callback_(target.map_id, false);
          current_map_lock = true;
        }
      },
      [this, valid_map, &current_map_lock]() {
        return valid_map && (current_map_lock || bool(map_selection_callback_));
      });
  pin_item.checked_condition = [&current_map_lock]() {
    return current_map_lock;
  };
  pin_item.shortcut = hint("overworld.toggle_lock");
  pin_item.tooltip =
      "Pinned: this map stays selected across world changes. "
      "Clicking a map or using the keyboard still selects it. "
      "Hover only highlights.";

  // Related maps: the other screens of this area and the other world's
  // screen at the same position. Selecting one also centers it.
  gui::CanvasMenuItem related_menu;
  related_menu.label = "Related Maps";
  if (has_metadata) {
    const auto jump = [this](int id) {
      if (map_jump_callback_) {
        map_jump_callback_(id);
      } else if (map_selection_callback_) {
        map_selection_callback_(id, false);
      }
    };
    const int world_start = OverworldCanvasLayout::WorldStartMap(target.world);
    const int world_end = std::min(world_start + kOverworldMapsPerWorld,
                                   overworld_->materialized_map_count());
    for (int id = world_start; id < world_end; ++id) {
      const auto* member = overworld_->overworld_map(id);
      if (id == map_id || !member || member->parent() != target.parent_map_id) {
        continue;
      }
      const std::string role =
          id == target.parent_map_id ? "Area parent: " : "Same area: ";
      related_menu.subitems.emplace_back(role + describe(id),
                                         [jump, id]() { jump(id); });
    }
    if (target.world < 2) {
      const int counterpart = target.world == 0
                                  ? map_id + kOverworldMapsPerWorld
                                  : map_id - kOverworldMapsPerWorld;
      if (IsValidMapId(counterpart, overworld_) &&
          overworld_->overworld_map(counterpart)) {
        if (!related_menu.subitems.empty()) {
          related_menu.subitems.back().separator_after = true;
        }
        related_menu.subitems.emplace_back(
            std::string("Other world: ") + describe(counterpart),
            [jump, counterpart]() { jump(counterpart); });
      }
    }
  }
  const bool has_related = !related_menu.subitems.empty();
  add(std::move(pin_item), ICON_MD_PUSH_PIN, !has_related);
  if (has_related) {
    related_menu.enabled_condition = [this]() {
      return bool(map_jump_callback_) || bool(map_selection_callback_);
    };
    add(std::move(related_menu), ICON_MD_ACCOUNT_TREE, true);
  }

  if (has_metadata && history_callback_) {
    add(gui::CanvasMenuItem("History...",
                            [this, map_id]() { history_callback_(map_id); }),
        ICON_MD_HISTORY, true);
  }

  // --- Clipboard: area properties (graphics, palettes, music, message) ------
  if (has_metadata && shared_clipboard) {
    add(gui::CanvasMenuItem(
            "Copy Map Properties",
            [this, target, shared_clipboard]() {
              shared_clipboard->overworld_map_metadata =
                  CaptureMapMetadataClipboard(*overworld_, target.map_id);
              shared_clipboard->overworld_map_metadata.scope =
                  OverworldMapMetadataClipboardScope::kAll;
              shared_clipboard->has_overworld_map_metadata =
                  shared_clipboard->overworld_map_metadata.valid;
            }),
        ICON_MD_CONTENT_COPY);
    constexpr auto kScope = OverworldMapMetadataClipboardScope::kAll;
    auto paste_item = gui::CanvasMenuItem::Conditional(
        "Paste Map Properties",
        [this, target, shared_clipboard]() {
          const auto edits = BuildOverworldMetadataPasteEdits(
              target.map_id, shared_clipboard->overworld_map_metadata, kScope);
          (void)ApplyPropertyEdits(
              edits,
              absl::StrFormat(
                  "Paste map properties from 0x%02X",
                  shared_clipboard->overworld_map_metadata.source_map_id));
        },
        [shared_clipboard]() {
          return shared_clipboard->has_overworld_map_metadata &&
                 CanPasteOverworldMapMetadata(
                     shared_clipboard->overworld_map_metadata, kScope);
        });
    if (shared_clipboard->has_overworld_map_metadata &&
        shared_clipboard->overworld_map_metadata.valid) {
      paste_item.tooltip = DescribeOverworldMapMetadataClipboard(
          shared_clipboard->overworld_map_metadata);
    }
    add(std::move(paste_item), ICON_MD_CONTENT_PASTE, true);
  }

  // --- Insert: entities placed at the clicked tile --------------------------
  gui::CanvasMenuItem insert_menu;
  insert_menu.label = "Insert";
  insert_menu.enabled_condition = [this, valid_map]() {
    return valid_map && bool(entity_insert_callback_);
  };
  struct EntityType {
    const char* icon;
    const char* label;
    const char* type;
  };
  // Transports have no insert path yet (see docs/internal/gui/context-menus.md).
  const EntityType entity_types[] = {
      {ICON_MD_DOOR_FRONT, "Entrance", "entrance"},
      {ICON_MD_CYCLONE, "Hole", "hole"},
      {ICON_MD_DOOR_BACK, "Exit", "exit"},
      {ICON_MD_GRASS, "Item", "item"},
      {ICON_MD_PEST_CONTROL_RODENT, "Sprite", "sprite"}};
  // Not a structured binding: lambdas can't capture those before Clang 16.
  for (const EntityType& entity : entity_types) {
    const char* type = entity.type;
    insert_menu.subitems.emplace_back(
        entity.label, entity.icon, [this, target, type]() {
          if (entity_insert_callback_ && target.valid())
            entity_insert_callback_(type, target);
        });
  }
  add(std::move(insert_menu), ICON_MD_ADD_LOCATION);

  // --- View: mirrors the toolbar toggles and zoom buttons -------------------
  gui::CanvasMenuItem view_menu;
  view_menu.label = "View";
  const auto add_toggle = [&](const char* icon, const char* label,
                              const ContextViewToggle& toggle,
                              const char* shortcut_name) {
    if (!toggle.toggle || !toggle.is_on) {
      return;
    }
    gui::CanvasMenuItem item(label, icon, toggle.toggle);
    item.checked_condition = toggle.is_on;
    item.shortcut = hint(shortcut_name);
    view_menu.subitems.push_back(std::move(item));
  };
  add_toggle(ICON_MD_GRID_4X4, "Grid", grid_toggle_, "overworld.toggle_grid");
  add_toggle(ICON_MD_PLACE, "Entities", entities_toggle_,
             "overworld.toggle_entities");
  add_toggle(ICON_MD_FLIGHT_TAKEOFF, tr("Fly Locations"), fly_locations_toggle_,
             nullptr);
  if (event_overlay_preview_toggle_.is_on || event_overlay_edit_toggle_.is_on) {
    add_toggle(ICON_MD_AUTO_FIX_NORMAL, tr("Preview Event Overlays"),
               event_overlay_preview_toggle_, nullptr);
    add_toggle(ICON_MD_EDIT, tr("Edit Event Overlay"),
               event_overlay_edit_toggle_, nullptr);
  }
  if (bg_subscreen_toggle_.is_on || fg_subscreen_toggle_.is_on) {
    add_toggle(ICON_MD_FLIP_TO_BACK, tr("Background Subscreen"),
               bg_subscreen_toggle_, nullptr);
    add_toggle(ICON_MD_FLIP_TO_FRONT, tr("Foreground Subscreen"),
               fg_subscreen_toggle_, nullptr);
  } else {
    add_toggle(ICON_MD_LAYERS, "Subscreen Layers", overlay_toggle_, nullptr);
  }
  if (target.map_id >= 0 && per_screen_subscreen_.bg_is_on &&
      per_screen_subscreen_.set_bg && per_screen_subscreen_.fg_is_on &&
      per_screen_subscreen_.set_fg) {
    const int screen_id = target.map_id;
    gui::CanvasMenuItem bg_item(
        absl::StrFormat("Screen $%02X: Background Subscreen", screen_id),
        ICON_MD_FLIP_TO_BACK, [this, screen_id]() {
          const bool cur = per_screen_subscreen_.bg_is_on(screen_id);
          per_screen_subscreen_.set_bg(screen_id, !cur);
        });
    bg_item.checked_condition = [this, screen_id]() {
      return per_screen_subscreen_.bg_is_on(screen_id);
    };
    view_menu.subitems.push_back(std::move(bg_item));

    gui::CanvasMenuItem fg_item(
        absl::StrFormat("Screen $%02X: Foreground Subscreen", screen_id),
        ICON_MD_FLIP_TO_FRONT, [this, screen_id]() {
          const bool cur = per_screen_subscreen_.fg_is_on(screen_id);
          per_screen_subscreen_.set_fg(screen_id, !cur);
        });
    fg_item.checked_condition = [this, screen_id]() {
      return per_screen_subscreen_.fg_is_on(screen_id);
    };
    view_menu.subitems.push_back(std::move(fg_item));
  }
  if (!view_menu.subitems.empty()) {
    view_menu.subitems.back().separator_after = true;
  }
  const auto add_view_action = [&](const char* icon, const char* label,
                                   const std::function<void()>& callback,
                                   const char* shortcut_name) {
    auto item = gui::CanvasMenuItem::Conditional(
        label,
        [callback]() {
          if (callback)
            callback();
        },
        [callback]() { return bool(callback); });
    item.icon = icon;
    item.shortcut = hint(shortcut_name);
    view_menu.subitems.push_back(std::move(item));
  };
  add_view_action(ICON_MD_ZOOM_IN, "Zoom In", zoom_in_callback_,
                  "overworld.zoom_in");
  add_view_action(ICON_MD_ZOOM_OUT, "Zoom Out", zoom_out_callback_,
                  "overworld.zoom_out");
  if (reset_view_callback_) {
    add_view_action(ICON_MD_CENTER_FOCUS_WEAK, "Reset to 100% (1:1)",
                    reset_view_callback_, "overworld.zoom_reset");
  }
  if (zoom_fit_callback_) {
    add_view_action(ICON_MD_FIT_SCREEN, "Zoom to Fit", zoom_fit_callback_,
                    "overworld.zoom_fit");
  }
  if (center_map_callback_) {
    add_view_action(ICON_MD_CENTER_FOCUS_STRONG, "Center on Map",
                    center_map_callback_, "overworld.center_map");
  }
  add(std::move(view_menu), ICON_MD_VISIBILITY);
}

absl::Status MapPropertiesSystem::ApplyPropertyEdit(
    const OverworldPropertyEdit& edit) {
  if (property_edit_callback_) {
    return property_edit_callback_(edit);
  }
  return ApplyPropertyEditDirect(edit);
}

absl::StatusOr<std::vector<OverworldPropertyEdit>>
MapPropertiesSystem::BuildNativeScreenColorsResetFromSource(int map_id) const {
  if (!overworld_ || !rom_) {
    return absl::FailedPreconditionError(
        "Overworld property editing requires loaded overworld data and ROM");
  }
  if (!IsValidMapId(map_id, overworld_)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid overworld map: %d", map_id));
  }
  OverworldPropertyEdit probe{map_id, OverworldPropertyField::kScreenColor, 0,
                              0};
  RETURN_IF_ERROR(CheckFieldSupported(rom_, overworld_, probe));
  auto* map = overworld_->mutable_overworld_map(map_id);
  if (!map) {
    return absl::NotFoundError(
        absl::StrFormat("Overworld map 0x%02X is unavailable", map_id));
  }

  // Resolve a copy: preparing a command must not alter the live render state.
  // A child in area mode still has its own dormant BG profile in the snapshot.
  ASSIGN_OR_RETURN(const auto snapshot,
                   overworld_->CaptureNativeAreaSnapshot());
  auto source = *map;
  source.set_native_appearance_flags(1);
  source.set_area_graphics(snapshot.profiles[map_id].graphics);
  source.set_area_palette(snapshot.profiles[map_id].palette);
  RETURN_IF_ERROR(source.LoadPalette());
  const auto& pal = source.current_palette();
  if (pal.size() < 128) {
    return absl::FailedPreconditionError(
        "Resolved overworld palette is incomplete");
  }
  std::vector<OverworldPropertyEdit> edits;
  edits.reserve(129);
  for (int i = 0; i < 128; ++i) {
    edits.push_back({map_id, OverworldPropertyField::kScreenColor, i,
                     static_cast<int>(pal[i].snes())});
  }
  edits.push_back({map_id, OverworldPropertyField::kScreenAppearance, 0, 1});
  return edits;
}

absl::Status MapPropertiesSystem::ApplyPropertyEdits(
    const std::vector<OverworldPropertyEdit>& edits,
    const std::string& description) {
  if (property_edit_batch_callback_) {
    return property_edit_batch_callback_(edits, description);
  }
  for (const auto& edit : edits) {
    if (!CheckPropertyEditSupported(edit).ok()) {
      continue;
    }
    RETURN_IF_ERROR(ApplyPropertyEdit(edit));
  }
  return absl::OkStatus();
}

absl::Status MapPropertiesSystem::CheckPropertyEditSupported(
    const OverworldPropertyEdit& edit) const {
  return CheckFieldSupported(rom_, overworld_, edit);
}

absl::StatusOr<int> MapPropertiesSystem::ReadPropertyValue(
    const OverworldPropertyEdit& edit) const {
  if (!overworld_) {
    return absl::FailedPreconditionError("Overworld is not available");
  }
  const int map_id = EffectivePropertyMapId(
      const_cast<zelda3::Overworld*>(overworld_), edit.map_id, edit.field);
  if (!IsValidMapId(map_id, overworld_)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid overworld map: %d", edit.map_id));
  }
  const auto* map = overworld_->overworld_map(map_id);
  if (!map) {
    return absl::NotFoundError(
        absl::StrFormat("Overworld map 0x%02X is unavailable", map_id));
  }

  switch (edit.field) {
    case OverworldPropertyField::kScreenAppearance:
      return map->native_appearance_flags();
    case OverworldPropertyField::kScreenColor:
      if (edit.index < 0 || edit.index >= 128)
        return absl::InvalidArgumentError(
            "Invalid screen background color index");
      return map->native_appearance_bg_palette()[edit.index];
    case OverworldPropertyField::kAreaSize:
      return static_cast<int>(map->area_size());
    case OverworldPropertyField::kAreaGraphics:
      return map->area_graphics();
    case OverworldPropertyField::kAreaPalette:
      return map->area_palette();
    case OverworldPropertyField::kMainPalette:
      return map->main_palette();
    case OverworldPropertyField::kSpriteGraphics:
      return map->sprite_graphics(std::clamp(edit.index, 0, 2));
    case OverworldPropertyField::kSpritePalette:
      return map->sprite_palette(std::clamp(edit.index, 0, 2));
    case OverworldPropertyField::kAnimatedGraphics:
      return map->animated_gfx();
    case OverworldPropertyField::kCustomTileset:
      return map->custom_tileset(std::clamp(edit.index, 0, 7));
    case OverworldPropertyField::kMessageId:
      return map->message_id();
    case OverworldPropertyField::kMusic:
      return map->area_music(std::clamp(edit.index, 0, 3));
    case OverworldPropertyField::kMosaic:
      return *const_cast<zelda3::OverworldMap*>(map)->mutable_mosaic() ? 1 : 0;
    case OverworldPropertyField::kMosaicExpanded:
      return map->mosaic_expanded()[std::clamp(edit.index, 0, 3)] ? 1 : 0;
    case OverworldPropertyField::kAreaSpecificBgColor:
      return map->area_specific_bg_color();
    case OverworldPropertyField::kSubscreenOverlay:
      return map->subscreen_overlay();
  }
  return absl::InvalidArgumentError("Unknown overworld property field");
}

absl::Status MapPropertiesSystem::ApplyPropertyEditDirect(
    const OverworldPropertyEdit& edit) {
  if (!overworld_ || !rom_) {
    return absl::FailedPreconditionError(
        "Overworld property editing requires loaded overworld data and ROM");
  }
  const int map_id =
      EffectivePropertyMapId(overworld_, edit.map_id, edit.field);
  if (!IsValidMapId(map_id, overworld_)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid overworld map: %d", edit.map_id));
  }
  auto* map = overworld_->mutable_overworld_map(map_id);
  if (!map) {
    return absl::NotFoundError(
        absl::StrFormat("Overworld map 0x%02X is unavailable", map_id));
  }

  const absl::Status supported = CheckFieldSupported(rom_, overworld_, edit);
  if (!supported.ok()) {
    return supported;
  }

  const int game_state = std::clamp(edit.index, 0, 2);
  const bool native = rom::IsNativeSpecialOverworldLayout(
      overworld_->resolved_layout().lyra_layout);
  switch (edit.field) {
    case OverworldPropertyField::kScreenAppearance: {
      ASSIGN_OR_RETURN(auto snapshot, overworld_->CaptureNativeAreaSnapshot());
      snapshot.pages[map_id].appearance_flags =
          static_cast<uint8_t>(edit.value);
      RETURN_IF_ERROR(overworld_->RestoreNativeAreaSnapshot(snapshot));
      RETURN_IF_ERROR(RefreshPaletteOrGraphics(map_id, edit.field));
      break;
    }
    case OverworldPropertyField::kScreenColor: {
      auto colors = map->native_appearance_bg_palette();
      colors[edit.index] = static_cast<uint16_t>(edit.value);
      map->set_native_appearance_bg_palette(colors);
      RETURN_IF_ERROR(RefreshPaletteOrGraphics(map_id, edit.field));
      break;
    }
    case OverworldPropertyField::kAreaSize: {
      const auto size = static_cast<zelda3::AreaSizeEnum>(edit.value);
      auto status = overworld_->ConfigureMultiAreaMap(map_id, size);
      if (!status.ok()) {
        return status;
      }
      RefreshSiblingMapGraphics(map_id, true);
      RefreshOverworldMap();
      break;
    }
    case OverworldPropertyField::kAreaGraphics:
      map->set_area_graphics(static_cast<uint8_t>(edit.value));
      RETURN_IF_ERROR(RefreshPaletteOrGraphics(map_id, edit.field));
      break;
    case OverworldPropertyField::kAreaPalette:
      map->set_area_palette(static_cast<uint8_t>(edit.value));
      RETURN_IF_ERROR(RefreshPaletteOrGraphics(map_id, edit.field));
      break;
    case OverworldPropertyField::kMainPalette:
      map->set_main_palette(static_cast<uint8_t>(edit.value));
      RETURN_IF_ERROR(RefreshPaletteOrGraphics(map_id, edit.field));
      break;
    case OverworldPropertyField::kSpriteGraphics:
      map->set_sprite_graphics(game_state, static_cast<uint8_t>(edit.value));
      if (native && map_id < 160 &&
          overworld_->resolved_layout().lyra_layout.revision != 5)
        for (int phase = 0; phase < 3; ++phase)
          map->set_sprite_graphics(phase, static_cast<uint8_t>(edit.value));
      RETURN_IF_ERROR(RefreshPaletteOrGraphics(map_id, edit.field));
      break;
    case OverworldPropertyField::kSpritePalette:
      map->set_sprite_palette(game_state, static_cast<uint8_t>(edit.value));
      if (native && map_id < 160 &&
          overworld_->resolved_layout().lyra_layout.revision != 5)
        for (int phase = 0; phase < 3; ++phase)
          map->set_sprite_palette(phase, static_cast<uint8_t>(edit.value));
      RETURN_IF_ERROR(RefreshPaletteOrGraphics(map_id, edit.field));
      break;
    case OverworldPropertyField::kAnimatedGraphics:
      map->set_animated_gfx(static_cast<uint8_t>(edit.value));
      RETURN_IF_ERROR(RefreshPaletteOrGraphics(map_id, edit.field));
      break;
    case OverworldPropertyField::kCustomTileset: {
      const int slot = std::clamp(edit.index, 0, 7);
      map->set_custom_tileset(slot, static_cast<uint8_t>(edit.value));
      RETURN_IF_ERROR(RefreshPaletteOrGraphics(map_id, edit.field));
      break;
    }
    case OverworldPropertyField::kMessageId:
      map->set_message_id(static_cast<uint16_t>(edit.value));
      RefreshMapProperties(map_id);
      RefreshOverworldMap();
      break;
    case OverworldPropertyField::kMusic: {
      const int music_state = std::clamp(edit.index, 0, 3);
      *map->mutable_area_music(music_state) = static_cast<uint8_t>(edit.value);
      if (native && map_id >= 64 && map_id < 160)
        for (int phase = 0; phase < 4; ++phase)
          *map->mutable_area_music(phase) = static_cast<uint8_t>(edit.value);
      if (!rom::IsNativeSpecialOverworldLayout(
              overworld_->resolved_layout().lyra_layout))
        WriteRomByteIfValid(rom_,
                            MusicRomAddressForMapState(map_id, music_state),
                            static_cast<uint8_t>(edit.value));
      RefreshMapProperties(map_id);
      break;
    }
    case OverworldPropertyField::kMosaic:
      *map->mutable_mosaic() = edit.value != 0;
      RefreshMapProperties(map_id);
      RefreshOverworldMap();
      break;
    case OverworldPropertyField::kMosaicExpanded:
      map->set_mosaic_expanded(std::clamp(edit.index, 0, 3), edit.value != 0);
      RefreshMapProperties(map_id);
      RefreshOverworldMap();
      break;
    case OverworldPropertyField::kAreaSpecificBgColor:
      map->set_area_specific_bg_color(static_cast<uint16_t>(edit.value));
      if (!rom::IsNativeSpecialOverworldLayout(
              overworld_->resolved_layout().lyra_layout))
        WriteRomWordIfValid(
            rom_, zelda3::OverworldCustomAreaSpecificBGPalette + (map_id * 2),
            static_cast<uint16_t>(edit.value));
      RETURN_IF_ERROR(RefreshPaletteOrGraphics(map_id, edit.field));
      break;
    case OverworldPropertyField::kSubscreenOverlay:
      map->set_subscreen_overlay(static_cast<uint16_t>(edit.value));
      if (!rom::IsNativeSpecialOverworldLayout(
              overworld_->resolved_layout().lyra_layout))
        WriteRomWordIfValid(
            rom_, zelda3::OverworldCustomSubscreenOverlayArray + (map_id * 2),
            static_cast<uint16_t>(edit.value));
      RefreshMapProperties(map_id);
      RefreshOverworldMap();
      break;
  }

  rom_->set_dirty(true);
  return absl::OkStatus();
}

void MapPropertiesSystem::RefreshMapProperties(int map_id) {
  if (refresh_map_properties_) {
    refresh_map_properties_(map_id);
  }
}

void MapPropertiesSystem::RefreshOverworldMap() {
  if (refresh_overworld_map_) {
    refresh_overworld_map_();
  }
}

absl::Status MapPropertiesSystem::RefreshMapPalette(int map_id) {
  if (refresh_map_palette_) {
    return refresh_map_palette_(map_id);
  }
  return absl::OkStatus();
}

absl::Status MapPropertiesSystem::RefreshPaletteOrGraphics(
    int map_id, OverworldPropertyField field) {
  const bool graphics = field == OverworldPropertyField::kAreaGraphics ||
                        field == OverworldPropertyField::kAnimatedGraphics ||
                        field == OverworldPropertyField::kCustomTileset ||
                        field == OverworldPropertyField::kSpriteGraphics;
  const bool palette = field == OverworldPropertyField::kAreaPalette ||
                       field == OverworldPropertyField::kMainPalette ||
                       field == OverworldPropertyField::kSpritePalette ||
                       field == OverworldPropertyField::kScreenAppearance ||
                       field == OverworldPropertyField::kScreenColor ||
                       field == OverworldPropertyField::kAreaSpecificBgColor;

  // Copy the edited parent fields onto every screen of the area before the
  // rebuild reads them.
  RefreshMapProperties(map_id);
  if (palette) {
    RETURN_IF_ERROR(RefreshMapPalette(map_id));
  }
  if (refresh_visual_edit_) {
    refresh_visual_edit_(map_id, field);
    if (graphics) {
      return RefreshTile16Blockset();
    }
    return absl::OkStatus();
  }
  if (graphics) {
    ForceRefreshGraphics(map_id);
    PrepareMapForGraphicsRefresh(map_id);
    if (overworld_) {
      if (auto* map = overworld_->mutable_overworld_map(map_id)) {
        map->LoadAreaGraphics();
      }
    }
    RETURN_IF_ERROR(RefreshTile16Blockset());
    RefreshSiblingMapGraphics(map_id, true);
  }
  RefreshOverworldMap();
  return absl::OkStatus();
}

absl::Status MapPropertiesSystem::RefreshTile16Blockset() {
  if (refresh_tile16_blockset_) {
    return refresh_tile16_blockset_();
  }
  return absl::OkStatus();
}

void MapPropertiesSystem::ForceRefreshGraphics(int map_index) {
  if (force_refresh_graphics_) {
    force_refresh_graphics_(map_index);
  }
}

void MapPropertiesSystem::RefreshSiblingMapGraphics(int map_index,
                                                    bool include_self) {
  if (!overworld_ || !maps_bmp_ || map_index < 0 ||
      map_index >= overworld_->materialized_map_count()) {
    return;
  }

  auto* map = overworld_->mutable_overworld_map(map_index);
  if (map->area_size() == zelda3::AreaSizeEnum::SmallArea) {
    return;  // No siblings for small areas
  }

  int parent_id = map->parent();
  std::vector<int> siblings;

  switch (map->area_size()) {
    case zelda3::AreaSizeEnum::LargeArea:
      siblings = {parent_id, parent_id + 1, parent_id + 8, parent_id + 9};
      break;
    case zelda3::AreaSizeEnum::WideArea:
      siblings = {parent_id, parent_id + 1};
      break;
    case zelda3::AreaSizeEnum::TallArea:
      siblings = {parent_id, parent_id + 8};
      break;
    default:
      return;
  }

  for (int sibling : siblings) {
    if (sibling >= 0 && sibling < overworld_->materialized_map_count()) {
      // Skip self unless include_self is true
      if (sibling == map_index && !include_self) {
        continue;
      }

      // Mark as modified FIRST
      (*maps_bmp_)[sibling].set_modified(true);

      // Load graphics from ROM
      PrepareMapForGraphicsRefresh(sibling);
      overworld_->mutable_overworld_map(sibling)->LoadAreaGraphics();

      // CRITICAL FIX: Force immediate refresh on the sibling
      // This will trigger the callback to OverworldEditor's
      // RefreshChildMapOnDemand
      ForceRefreshGraphics(sibling);
    }
  }

  // After marking all siblings, trigger a refresh
  // This ensures all marked maps get processed
  RefreshOverworldMap();
}

std::string MapPropertiesSystem::GetOverlayDescription(uint16_t overlay_id) {
  if (overlay_id == 0x0093) {
    return "Triforce Room Curtain";
  } else if (overlay_id == 0x0094) {
    return "Under the Bridge";
  } else if (overlay_id == 0x0095) {
    return "Sky Background (LW Death Mountain)";
  } else if (overlay_id == 0x0096) {
    return "Pyramid Background";
  } else if (overlay_id == 0x0097) {
    return "First Fog Overlay (Master Sword Area)";
  } else if (overlay_id == 0x009C) {
    return "Lava Background (DW Death Mountain)";
  } else if (overlay_id == 0x009D) {
    return "Second Fog Overlay (Lost Woods/Skull Woods)";
  } else if (overlay_id == 0x009E) {
    return "Tree Canopy (Forest)";
  } else if (overlay_id == 0x009F) {
    return "Rain Effect (Misery Mire)";
  } else if (overlay_id == 0x00FF) {
    return "No Overlay";
  } else {
    return "Custom overlay";
  }
}

void MapPropertiesSystem::DrawOverlayPreviewOnMap(int current_map,
                                                  int current_world,
                                                  bool show_overlay_preview) {
  gfx::ScopedTimer timer("map_properties_draw_overlay_preview");

  if (!show_overlay_preview || !maps_bmp_ || !canvas_)
    return;

  // Get subscreen overlay information based on ROM version and map type
  uint16_t overlay_id = 0x00FF;
  bool has_subscreen_overlay = false;

  bool is_special_overworld_map = (current_map >= 0x80 && current_map < 0xA0);

  if (is_special_overworld_map) {
    // Special overworld maps (0x80-0x9F) do not support subscreen overlays
    return;
  }

  // Light World (0x00-0x3F) and Dark World (0x40-0x7F) maps support subscreen
  // overlays for all versions
  overlay_id = overworld_->overworld_map(current_map)->subscreen_overlay();
  has_subscreen_overlay = (overlay_id != 0x00FF);

  if (!has_subscreen_overlay)
    return;

  // Map subscreen overlay ID to special area map for bitmap
  int overlay_map_index = -1;
  if (overlay_id >= 0x80 && overlay_id < 0xA0) {
    overlay_map_index = overlay_id;
  }

  if (overlay_map_index < 0 ||
      overlay_map_index >= overworld_->materialized_map_count())
    return;

  // Get the subscreen overlay map's bitmap
  const auto& overlay_bitmap = (*maps_bmp_)[overlay_map_index];
  if (!overlay_bitmap.is_active() || !overlay_bitmap.texture())
    return;

  // Calculate position for subscreen overlay preview on the current map
  const int current_map_x = OverworldCanvasLayout::GridX(current_map);
  const int current_map_y = OverworldCanvasLayout::GridY(current_map);

  int scale = static_cast<int>(canvas_->global_scale());
  int map_x = current_map_x * kOverworldMapSize * scale;
  int map_y = current_map_y * kOverworldMapSize * scale;

  // Determine if this is a background or foreground subscreen layer
  const bool is_background_overlay = overworld_->overworld_map(current_map)
                                         ->effective_subscreen_is_background();

  // Set alpha for semi-transparent preview (lighter for background, more opaque
  // for foreground subscreen overlays).
  const float overlay_alpha =
      is_background_overlay ? (128.0f / 255.0f) : (180.0f / 255.0f);
  const ImU32 overlay_color = ImGui::ColorConvertFloat4ToU32(
      gui::Color{1.0f, 1.0f, 1.0f, overlay_alpha});

  // Draw the subscreen overlay bitmap with semi-transparency
  canvas_->draw_list()->AddImage(
      (ImTextureID)(intptr_t)overlay_bitmap.texture(), ImVec2(map_x, map_y),
      ImVec2(map_x + kOverworldMapSize * scale,
             map_y + kOverworldMapSize * scale),
      ImVec2(0, 0), ImVec2(1, 1), ImGui::GetColorU32(overlay_color));
}

}  // namespace editor
}  // namespace yaze
