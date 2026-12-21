#include "app/editor/overworld/ui/navigation/overworld_sidebar.h"
#include "app/editor/overworld/ui/navigation/oosv_panel.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/automation/widget_id_registry.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/maps/overworld_map_metadata.h"
#include "app/editor/overworld/sea_zora_source_inspector.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "cli/handlers/game/overworld_tile_reference.h"
#include "core/features.h"
#include "imgui/imgui.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "zelda3/common.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_layout.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze {
namespace editor {

namespace {

constexpr float kFieldLabelWidth = 118.0f;
constexpr const char* kLabelPopupId = "OverworldPropertyLabelPopup";

// Music bytes are indexed by story progress, not by the preview game state.
constexpr const char* kMusicLabels[] = {"Start (Initial)", "Zelda Saved",
                                        "Master Sword", "Agahnim Defeated"};
constexpr const char* kMusicTooltips[] = {
    "Overworld track played before rescuing Zelda (hex ID)",
    "Overworld track played after rescuing Zelda from the castle (hex ID)",
    "Overworld track played after drawing the Master Sword (hex ID)",
    "Overworld track played after defeating Agahnim (hex ID)"};

std::string FormatId(int id, int width) {
  return width <= 2 ? absl::StrFormat("0x%02X", id)
                    : absl::StrFormat("0x%04X", id);
}

std::vector<uint16_t> NativeScreenColorContext(
    const rom::LyraLayoutInspection& lyra, const zelda3::OverworldMap& map,
    int game_state) {
  std::vector<uint16_t> values = {lyra.revision,
                                  lyra.capacity,
                                  static_cast<uint16_t>(map.parent()),
                                  static_cast<uint16_t>(map.area_size()),
                                  static_cast<uint16_t>(game_state),
                                  map.native_appearance_flags(),
                                  map.area_specific_bg_color(),
                                  map.main_palette(),
                                  map.area_palette(),
                                  map.area_graphics(),
                                  map.animated_gfx()};
  for (int slot = 0; slot < 8; ++slot)
    values.push_back(map.custom_tileset(slot));
  const auto& row = map.native_appearance_bg_palette();
  values.insert(values.end(), row.begin(), row.end());
  return values;
}

}  // namespace

OverworldSidebar::OverworldSidebar(zelda3::Overworld* overworld, Rom* rom,
                                   MapPropertiesSystem* map_properties_system)
    : overworld_(overworld),
      rom_(rom),
      map_properties_system_(map_properties_system) {}

void OverworldSidebar::Draw(int& current_world, int& current_map,
                            bool& current_map_lock, int& game_state,
                            bool& show_custom_bg_color_editor,
                            bool& show_overlay_editor,
                            project::YazeProject* project) {
  if (!overworld_ || !overworld_->is_loaded() || !map_properties_system_) {
    return;
  }
  project_ = project;

  if (ImGui::BeginChild("OverworldSidebar", ImVec2(0, 0), ImGuiChildFlags_None,
                        ImGuiWindowFlags_None)) {
    gui::IdScope sidebar_id("OverworldSidebar");
    if (!overworld_->is_lyra_preview() && project &&
        !project->lyra_terrain_file.empty() && current_map >= 0xA0 &&
        current_map < 0xC0 &&
        !rom::IsNativeSpecialOverworldLayout(rom_->InspectLyraLayout())) {
      const auto metadata = BuildOverworldMapMetadata(
          *overworld_, rom_, project, current_map, game_state);
      ImGui::TextUnformatted(metadata.map_title.c_str());
      ImGui::Separator();
      ImGui::TextUnformatted("32 x 32 Tile16 cells");
      ImGui::TextUnformatted("Loom Beach graphics and palette");
      ImGui::TextWrapped(
          "Use the Tile16 selector to paint terrain across neighboring maps. "
          "Save Project keeps these terrain edits.");
      ImGui::Spacing();
      {
        gui::StyleColorGuard info_text_guard(ImGuiCol_Text,
                                             gui::GetWarningColor());
        ImGui::Text(ICON_MD_INFO " Special World Limitations ($A0-$BF)");
      }
      ImGui::TextWrapped(
          "• Items & Bomb Doors: Disabled (pending SRAM event allocation in "
          "save file)\n"
          "• Exits: 1 free slot (full links require ASM exit table v2)\n"
          "• Entrances: Trigger table v2 in development (Phase P2)\n"
          "• Sprites: Draft state (actor compilation needed for ROM)");
      ImGui::EndChild();
      return;
    }
    const auto* selected = overworld_->overworld_map(current_map);
    if (!selected) {
      ImGui::TextDisabled(tr("Current map selection is invalid."));
      ImGui::TextDisabled(
          tr("Click or jump to a valid overworld map to continue."));
      ImGui::EndChild();
      return;
    }

    // Multi-area maps store their properties on the parent.
    const int parent = selected->parent();
    const int property_map =
        (parent >= 0 && parent < overworld_->materialized_map_count() &&
         overworld_->overworld_map(parent))
            ? parent
            : current_map;
    const int appearance_map =
        selected->uses_native_screen_appearance() ? current_map : property_map;
    if (edit_error_map_ != property_map) {
      edit_error_map_ = property_map;
      edit_error_.clear();
    }

    DrawHeader(current_world, current_map, property_map, current_map_lock,
               game_state);

    if (!edit_error_.empty()) {
      // yaze-lint: allow-color: Theme color.
      ImGui::PushStyleColor(ImGuiCol_Text, gui::GetErrorColor());
      ImGui::TextWrapped("%s", edit_error_.c_str());
      ImGui::PopStyleColor();
    }
    NotifyTile16ReferenceMapContext(current_world);
    // One visible group at a time. Switching groups leaves the map and
    // explicit pick state alone, including a way out of non-painting mode.
    enum Group { Area, Graphics, Palettes, Source, Transitions, Music, Layers };
    auto* storage = ImGui::GetStateStorage();
    const auto group_id = ImGui::GetID("##MapPropertyGroup");
    int group = storage->GetInt(group_id, Area);
    const auto& style = ImGui::GetStyle();
    const float right =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    const auto choose = [&](Group value, const char* title, const char* key) {
      const float width =
          ImGui::CalcTextSize(title).x + 2 * style.FramePadding.x;
      if (value != Area &&
          ImGui::GetItemRectMax().x + style.ItemInnerSpacing.x + width <= right)
        ImGui::SameLine(0, style.ItemInnerSpacing.x);
      ImGui::PushID(key);
      const bool active = (value == group);
      const ImVec4 btn_col = active ? style.Colors[ImGuiCol_TabSelected]
                                    : style.Colors[ImGuiCol_FrameBg];
      const ImVec4 hover_col = active ? style.Colors[ImGuiCol_TabSelected]
                                      : style.Colors[ImGuiCol_FrameBgHovered];
      gui::StyleColorGuard bg_guard(ImGuiCol_Button, btn_col);
      gui::StyleColorGuard hover_guard(ImGuiCol_ButtonHovered, hover_col);
      const bool clicked = ImGui::SmallButton(title);
      ImGui::PopID();
      gui::AutoRegisterLastItem("collapsing", key);
      if (clicked) {
        group = group == value ? Area : value;
        storage->SetInt(group_id, group);
      }
    };
    choose(Area, tr("Map"), "MapArea");
    choose(Graphics, tr("Graphics"), "MapGraphics");
    choose(Palettes, tr("Palettes"), "MapPalettes");
    choose(Source, tr("Tile source"), "MapTile16Reference");
    choose(Transitions, tr("Transitions"), "MapTransitions");
    choose(Music, tr("Music"), "MapMusic");
    choose(Layers, tr("Layers"), "MapLayers");

    if (group != Source && !tile16_source_pick_mode_) {
      const auto* pick = tr("Pick source");
      if (ImGui::GetItemRectMax().x + style.ItemInnerSpacing.x +
              ImGui::CalcTextSize(pick).x + 2 * style.FramePadding.x <=
          right)
        ImGui::SameLine(0, style.ItemInnerSpacing.x);
      if (ImGui::SmallButton(pick)) {
        SetTile16SourcePickMode(true);
        group = Source;
        storage->SetInt(group_id, group);
      }
      gui::AutoRegisterLastItem("button", "inspect_tile_source");
    }
    if (group != Source && tile16_source_pick_mode_) {
      if (ImGui::Button(tr("Stop picking source")))
        tile16_source_pick_mode_ = false;
      gui::AutoRegisterLastItem("button", "StopTile16Pick");
    }
    ImGui::Separator();
    ImGui::Spacing();
    if (group == Area)
      DrawAreaSection(property_map, game_state);
    else if (group == Graphics)
      DrawGraphicsSection(current_map, appearance_map, game_state);
    else if (group == Palettes)
      DrawPaletteSection(appearance_map, current_map, game_state,
                         show_custom_bg_color_editor);
    else if (group == Source)
      DrawTile16ReferenceSection();
    else if (group == Transitions)
      DrawTransitions(current_map, property_map);
    else if (group == Music)
      DrawMusicSection(property_map);
    if (group == Layers) {
      if (rom_ && (open_subscreen || overworld_->oosv_header_ptr())) {
        if (!overlay_panel_)
          overlay_panel_ = std::make_shared<OosvPanel>();
        if (subscreen_in_workspace) {
          ImGui::TextWrapped("Subscreen open on the main canvas.");
        } else {
          if (open_subscreen && ImGui::Button("Open subscreen map"))
            open_subscreen(overlay_panel_);
          gui::AutoRegisterLastItem("button", "Open subscreen map");
          if (!subscreen_in_workspace && overworld_->oosv_header_ptr())
            overlay_panel_->Draw(*overworld_, *rom_, current_map);
        }
      } else if (overlay_panel_) {
        overlay_panel_->Suspend();
      }
      DrawEffectsSection(appearance_map, show_overlay_editor);
    } else if (overlay_panel_ && !subscreen_in_workspace) {
      overlay_panel_->Suspend();
    }

    if (draw_project_tools)
      draw_project_tools(current_map, game_state);
    DrawLabelPopup();
  }
  ImGui::EndChild();
}

void OverworldSidebar::DrawQuickProperties(int current_map,
                                           bool current_map_lock,
                                           project::YazeProject* project,
                                           bool compact) {
  if (!overworld_ || !overworld_->is_loaded() || !rom_ ||
      !map_properties_system_) {
    return;
  }
  const auto* selected = overworld_->overworld_map(current_map);
  if (!selected) {
    return;
  }
  project_ = project;
  const int parent = selected->parent();
  const int property_map =
      !selected->uses_native_screen_appearance() && parent >= 0 &&
              parent < overworld_->materialized_map_count() &&
              overworld_->overworld_map(parent)
          ? parent
          : current_map;
  const auto* map = overworld_->overworld_map(property_map);
  if (edit_error_map_ != property_map) {
    edit_error_map_ = property_map;
    edit_error_.clear();
  }

  gui::IdScope appearance_id("OverworldAppearance");
  // Include the target in widget IDs so an unfinished text edit stays on the
  // area it was started for.
  gui::IdScope map_id(property_map);
  if (!compact) {
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s %02X%s", tr("Editing map"), property_map,
                current_map_lock ? " (pinned)" : "");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "%s %02X.\n%s",
          selected->uses_native_screen_appearance()
              ? tr("Appearance edits apply to this screen")
              : tr("Appearance edits apply to this area and its shared "
                   "screens"),
          property_map,
          tr("Canvas hover only highlights a map. Click a map, or use the "
             "keyboard, to edit a different one. Pin holds this map across "
             "world changes."));
    }
  }
  const float row_start = ImGui::GetCursorPosX();
  const float right = row_start + ImGui::GetContentRegionAvail().x;
  const float input_width =
      ImGui::CalcTextSize("FF").x + ImGui::GetStyle().FramePadding.x * 2.0f;
  bool first_field = true;
  const bool tail_map = property_map >= 0xA0 && property_map < 0xC0;
  const bool uses_custom_sheets =
      tail_map || map->roomset_source() ==
                      zelda3::OverworldRoomsetSource::kCustomTileGroups;
  const auto field = [&](const char* label, const char* tip,
                         OverworldPropertyField kind, uint8_t value,
                         const char* disabled_reason = nullptr) {
    const float width = ImGui::CalcTextSize(label).x + input_width +
                        ImGui::GetStyle().ItemInnerSpacing.x;
    if (compact ? !first_field
                : ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x +
                          ImGui::GetScrollX() +
                          ImGui::GetStyle().ItemSpacing.x + width <=
                      right) {
      ImGui::SameLine();
    }
    first_field = false;
    ImGui::BeginGroup();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(
        compact
            ? (kind == OverworldPropertyField::kAreaGraphics ? "GFX" : "Pal")
            : label);
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    const bool is_disabled = disabled_reason != nullptr;
    {
      gui::IdScope field_id(label);
      {
        gui::DisabledScope disabled(is_disabled);
        if (gui::InputHexByte("##Value", &value, input_width,
                              /*no_step=*/true) &&
            !is_disabled) {
          Apply(kind, 0, property_map, value);
        }
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            std::string("OverworldToolbar/field:") + label, "input",
            ImGui::GetItemID());
      }
      if (is_disabled) {
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
          ImGui::SetTooltip("%s", disabled_reason);
        }
      }
    }
    ImGui::EndGroup();
    if (is_disabled) {
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", disabled_reason);
      }
    } else if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "%s\nHexadecimal ID. Changes refresh the canvas and "
          "Tile16 preview; undo restores the previous value.%s%s",
          tip,
          edit_error_.empty() ? "" : "\nEdit failed: ", edit_error_.c_str());
    }
  };
  if (!uses_custom_sheets) {
    field("Graphics", "Tile graphics group assigned to this area",
          OverworldPropertyField::kAreaGraphics, map->area_graphics());
  }
  field("Palette", "Area palette set assigned to this area",
        OverworldPropertyField::kAreaPalette, map->area_palette());
  const auto version = zelda3::OverworldVersionHelper::GetVersion(*rom_);
  if (!compact &&
      zelda3::OverworldVersionHelper::SupportsCustomBGColors(version)) {
    field("Main palette", "Extended main palette assigned to this area",
          OverworldPropertyField::kMainPalette, map->main_palette());
  }
  if (!edit_error_.empty() && !compact) {
    ImGui::TextWrapped("%s", edit_error_.c_str());
  }
}

void OverworldSidebar::DrawHeader(int current_world, int current_map,
                                  int property_map, bool& current_map_lock,
                                  int game_state) {
  const auto metadata = BuildOverworldMapMetadata(*overworld_, rom_, project_,
                                                  current_map, game_state);
  // Title on its own line (map names can be long); compact badge + actions below.
  ImGui::TextWrapped(ICON_MD_MAP " %s", metadata.map_title.c_str());

  const float line_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const auto same_line_if_fits = [&](float item_w, float spacing) {
    if (ImGui::GetItemRectMax().x + spacing + item_w <= line_right) {
      ImGui::SameLine(0, spacing);
    }
  };

  ImGui::AlignTextToFramePadding();
  ImGui::Text("%s $%02X", tr("Map"), property_map);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s\n%s",
        tr("Properties below edit this map.\n"
           "Hover on the canvas only highlights a map.\n"
           "Click a map, or use the keyboard, to edit a different one."),
        metadata.version_label.c_str());
  }
  const float btn_w =
      ImGui::GetFrameHeight() + ImGui::GetStyle().FramePadding.x;
  same_line_if_fits(btn_w, gui::ScaledPx(6.0f));
  if (gui::ToolbarIconButton(
          ICON_MD_PUSH_PIN,
          current_map_lock
              ? tr("Unpin map. Clicks and keyboard navigation still change "
                   "it. The pin holds this map across world changes.")
              : tr("Pin map. Hover only highlights. The pin holds this map "
                   "across world changes; clicks and the keyboard still "
                   "select."),
          current_map_lock)) {
    current_map_lock = !current_map_lock;
  }
  same_line_if_fits(btn_w, gui::ScaledPx(6.0f));
  {
    gui::DisabledScope disabled(project_ == nullptr);
    if (gui::ToolbarIconButton(ICON_MD_EDIT,
                               project_ ? "Rename this map in the project"
                                        : "Open a project to name maps")) {
      label_target_ = {"Map name", "overworld_map", current_map, 2};
      open_label_popup_ = true;
    }
  }
  same_line_if_fits(ImGui::CalcTextSize(metadata.area_size_label.c_str()).x,
                    ImGui::GetStyle().ItemSpacing.x);
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s", metadata.area_size_label.c_str());

  (void)current_world;  // The title already names the world.
  if (property_map != current_map) {
    // Multi-screen areas: values below belong to the parent screen.
    ImGui::TextDisabled("%s", metadata.parent_label.c_str());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", metadata.version_label.c_str());
  }
  ImGui::Spacing();
}

bool OverworldSidebar::BeginFieldTable(const char* id) {
  if (!ImGui::BeginTable(
          id, 2,
          ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
    return false;
  }
  const float avail = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
  const float label_width =
      std::min(gui::ScaledPx(kFieldLabelWidth + 6.0f),
               std::max(gui::ScaledPx(84.0f), avail * 0.44f));
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("Label"), "label").c_str(),
                          ImGuiTableColumnFlags_WidthFixed, label_width);
  ImGui::TableSetupColumn(gui::ColumnLabel(tr("Value"), "value").c_str(),
                          ImGuiTableColumnFlags_WidthStretch);
  return true;
}

void OverworldSidebar::FieldLabel(const char* label, const char* tooltip) {
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(label);
  if (tooltip && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tooltip);
  }
  ImGui::TableNextColumn();
}

void OverworldSidebar::Apply(OverworldPropertyField field, int index,
                             int property_map, int value) {
  const auto status = map_properties_system_->ApplyPropertyEdit(
      {property_map, field, index, value});
  edit_error_ = status.ok() ? "" : std::string(status.message());
}

bool OverworldSidebar::HexByteField(const char* id, const char* label,
                                    const char* tooltip,
                                    OverworldPropertyField field, int index,
                                    int property_map, uint8_t value,
                                    const LabelTarget* label_target,
                                    const char* disabled_reason) {
  const bool is_disabled = disabled_reason != nullptr;
  FieldLabel(label, is_disabled ? disabled_reason : tooltip);
  gui::IdScope field_id(id);
  bool changed = false;
  {
    gui::DisabledScope disabled(is_disabled);
    changed =
        gui::InputHexByte("##Value", &value, ImGui::GetContentRegionAvail().x,
                          /*no_step=*/true) &&
        !is_disabled;
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        std::string("OverworldSidebar/field:") + id, "input",
        ImGui::GetItemID());
  }
  if (is_disabled) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", disabled_reason);
    }
    return false;
  }
  if (changed) {
    Apply(field, index, property_map, value);
  }
  if (label_target) {
    if (ImGui::IsItemHovered()) {
      const std::string project_label = GetProjectResourceLabel(
          project_, label_target->type, label_target->id);
      ImGui::SetTooltip(
          "%s\n%s\n%s", tooltip ? tooltip : label,
          project_label.empty()
              ? tr("No project label")
              : absl::StrFormat("Label: %s", project_label).c_str(),
          tr("Right-click to rename the label"));
    }
    LabelContextMenu(*label_target);
  }
  return changed;
}

void OverworldSidebar::LabelContextMenu(const LabelTarget& target) {
  if (ImGui::BeginPopupContextItem("##LabelMenu")) {
    {
      gui::DisabledScope disabled(project_ == nullptr);
      if (ImGui::MenuItem(ICON_MD_LABEL " Rename label...")) {
        label_target_ = target;
        open_label_popup_ = true;
      }
    }
    if (!project_) {
      ImGui::TextDisabled("%s", tr("Open a project to store labels"));
    }
    ImGui::EndPopup();
  }
}

void OverworldSidebar::DrawLabelPopup() {
  if (open_label_popup_) {
    open_label_popup_ = false;
    label_error_.clear();
    const std::string current =
        GetProjectResourceLabel(project_, label_target_.type, label_target_.id);
    std::strncpy(label_buffer_.data(), current.c_str(),
                 label_buffer_.size() - 1);
    label_buffer_[label_buffer_.size() - 1] = '\0';
    ImGui::OpenPopup(kLabelPopupId);
  }
  if (!ImGui::BeginPopup(kLabelPopupId)) {
    return;
  }
  ImGui::Text("%s %s  %s", ICON_MD_LABEL, label_target_.title.c_str(),
              FormatId(label_target_.id, label_target_.hex_width).c_str());
  ImGui::SetNextItemWidth(
      std::min(gui::ScaledPx(260.0f),
               std::max(gui::ScaledPx(140.0f),
                        ImGui::GetMainViewport()->WorkSize.x * 0.45f)));
  if (ImGui::IsWindowAppearing()) {
    ImGui::SetKeyboardFocusHere();
  }
  const bool submitted = ImGui::InputText("##LabelInput", label_buffer_.data(),
                                          label_buffer_.size(),
                                          ImGuiInputTextFlags_EnterReturnsTrue);
  auto apply = [&](const std::string& label) {
    const auto status =
        rename_label_
            ? rename_label_(label_target_.type, label_target_.id, label)
            : RenameProjectResourceLabel(project_, label_target_.type,
                                         label_target_.id, label);
    if (status.ok()) {
      label_error_.clear();
      ImGui::CloseCurrentPopup();
    } else {
      label_error_ = std::string(status.message());
    }
  };
  if (ImGui::Button(ICON_MD_CHECK " Apply") || submitted) {
    apply(label_buffer_.data());
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_CLEAR " Clear")) {
    apply("");
  }
  if (!label_error_.empty()) {
    ImGui::TextWrapped("%s", label_error_.c_str());
  }
  ImGui::EndPopup();
}

void OverworldSidebar::DrawAreaSection(int property_map, int& game_state) {
  const auto* map = overworld_->overworld_map(property_map);
  if (!map || !BeginFieldTable("AreaFields")) {
    return;
  }

  FieldLabel(tr("Story Phase"),
             tr("Preview phase for sprite graphics and sprite palettes "
                "(stored per story phase)."));
  ImGui::SetNextItemWidth(-FLT_MIN);
  int selected_state = game_state;
  if (ImGui::Combo("##GameState", &selected_state, kGameStateNames, 3) &&
      on_story_changed) {
    on_story_changed(selected_state);
  }

  FieldLabel(tr("Area Size"),
             tr("Screens this area spans. Wide (2x1) and Tall (1x2) require "
                "ZSCustomOverworld v3+."));
  const auto rom_version = zelda3::OverworldVersionHelper::GetVersion(*rom_);
  int area_size = static_cast<int>(map->area_size());
  ImGui::SetNextItemWidth(-FLT_MIN);
  if (zelda3::OverworldVersionHelper::SupportsAreaEnum(rom_version)) {
    if (ImGui::Combo("##AreaSize", &area_size, kAreaSizeNames, 4)) {
      Apply(OverworldPropertyField::kAreaSize, 0, property_map, area_size);
    }
  } else {
    const char* limited_names[] = {"Small (1x1)", "Large (2x2)"};
    int limited = (area_size == 0 || area_size == 1) ? area_size : 0;
    if (ImGui::Combo("##AreaSize", &limited, limited_names, 2)) {
      const auto size = limited == 1 ? zelda3::AreaSizeEnum::LargeArea
                                     : zelda3::AreaSizeEnum::SmallArea;
      Apply(OverworldPropertyField::kAreaSize, 0, property_map,
            static_cast<int>(size));
    }
  }

  const LabelTarget message_label{"Message", "message", map->message_id(), 4};
  FieldLabel(tr("Entry Message"),
             tr("Dialogue message ID shown when entering this area (hex). "
                "Right-click the input to rename its project label."));
  {
    gui::IdScope message_id_scope("Message");
    uint16_t message_id = map->message_id();
    if (gui::InputHexWord("##Value", &message_id,
                          ImGui::GetContentRegionAvail().x, /*no_step=*/true)) {
      Apply(OverworldPropertyField::kMessageId, 0, property_map, message_id);
    }
    LabelContextMenu(message_label);
  }
  ImGui::EndTable();
}

void OverworldSidebar::DrawGraphicsSection(int selected, int property_map,
                                           int game_state) {
  gui::IdScope selected_screen(selected);
  const auto* map = overworld_->overworld_map(property_map);
  if (!map || !BeginFieldTable("GraphicsFields")) {
    return;
  }
  const auto rom_version = zelda3::OverworldVersionHelper::GetVersion(*rom_);
  const int state = std::clamp(game_state, 0, 2);

  const bool tail_map = property_map >= 0xA0 && property_map < 0xC0;
  const bool uses_custom_sheets =
      tail_map || map->roomset_source() ==
                      zelda3::OverworldRoomsetSource::kCustomTileGroups;
  const LabelTarget area_gfx{"Area graphics", "graphics", map->area_graphics()};
  HexByteField(
      "AreaGfx",
      uses_custom_sheets ? tr("Area GFX (unused)") : tr("Area Graphics"),
      uses_custom_sheets
          ? tr("Ignored in custom-sheet-per-map mode; edit Custom Tile Sheets "
               "(S0-S7) below.")
          : tr("Terrain tile graphics group for this area (hex). Changing "
               "refreshes the canvas and Tile16 preview."),
      OverworldPropertyField::kAreaGraphics, 0, property_map,
      map->area_graphics(), &area_gfx,
      tail_map ? tr("Special World ($A0-$BF) maps use Custom GFX Slots")
               : nullptr);

  const std::string sprite_tip =
      absl::StrFormat("Enemy/NPC sprite graphics group during \"%s\" (hex)",
                      kGameStateNames[state]);
  // Enemy sets belong to the parent even for local background appearance.
  const int area = map->parent();
  const auto* owner = area >= 0 && area < overworld_->materialized_map_count()
                          ? overworld_->overworld_map(area)
                          : nullptr;
  if (owner) {
    const bool shared = area >= 0x80 && area < 0xA0 &&
                        rom::IsNativeSpecialOverworldLayout(
                            overworld_->resolved_layout().lyra_layout);
    const int phase = shared ? 0 : state;
    const LabelTarget sprite_gfx{"Sprite graphics", "graphics",
                                 owner->sprite_graphics(phase)};
    const auto supported = map_properties_system_->CheckPropertyEditSupported(
        {area, OverworldPropertyField::kSpriteGraphics, phase,
         owner->sprite_graphics(phase)});
    const auto reason = supported.ToString();
    HexByteField("SpriteGfx", tr("Sprite Graphics"),
                 shared ? tr("Shared by all story phases") : sprite_tip.c_str(),
                 OverworldPropertyField::kSpriteGraphics, phase, area,
                 owner->sprite_graphics(phase), &sprite_gfx,
                 supported.ok() ? nullptr : reason.c_str());
  }

  if (zelda3::OverworldVersionHelper::SupportsAnimatedGFX(rom_version)) {
    const LabelTarget animated{"Animated graphics", "graphics",
                               map->animated_gfx()};
    HexByteField("AnimatedGfx", tr("Animated Graphics"),
                 tr("Animated tile sheet for water, flowers, and waterfalls "
                    "(hex)"),
                 OverworldPropertyField::kAnimatedGraphics, 0, property_map,
                 map->animated_gfx(), &animated);
  }
  ImGui::EndTable();

  const bool native = rom::IsNativeSpecialOverworldLayout(
      overworld_->resolved_layout().lyra_layout);
  const bool custom = map->roomset_source() ==
                      zelda3::OverworldRoomsetSource::kCustomTileGroups;
  const auto* display = overworld_->overworld_map(selected);
  if (native && custom && display) {
    ImGui::TextDisabled("Screen $%02X · sheets $%02X · enemies $%02X", selected,
                        property_map, area);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(
          "%s", tr("Displayed sheet on left, assignment on right. FF inherits "
                   "the world default. 00 selects sheet zero."));
  }
  if (zelda3::OverworldVersionHelper::SupportsExpandedSpace(rom_version)) {
    ImGui::Spacing();
    const ImGuiTreeNodeFlags sheet_flags = uses_custom_sheets
                                               ? ImGuiTreeNodeFlags_DefaultOpen
                                               : ImGuiTreeNodeFlags_None;
    if (ImGui::TreeNodeEx(tr("Custom Tile Sheets (S0–S7)"), sheet_flags)) {
      if (BeginFieldTable("CustomTileSheets")) {
        // Admission is common to all rows. Apply validates the actual edit.
        const auto supported =
            map_properties_system_->CheckPropertyEditSupported(
                {property_map, OverworldPropertyField::kCustomTileset, 0, 0});
        const auto reason = supported.ToString();
        const auto props = map->area_render_properties();
        for (int i = 0; i < 8; ++i) {
          const std::string id = absl::StrFormat("Sheet%d", i);
          const bool ready = custom && display && display->is_built();
          const auto label = ready
                                 ? absl::StrFormat("S%d  $%02X", i,
                                                   display->static_graphics(i))
                                 : absl::StrFormat("Slot %d", i);
          const auto raw = map->custom_tileset(i);
          const auto tip = absl::StrFormat(
              "Slot %d · %s · owner $%02X · assignment $%02X (FF inherits "
              "world default)",
              i,
              props.custom_gfx_ids[i] == 0xFF ? "World default"
                                              : "Explicit sheet",
              property_map, raw);
          HexByteField(id.c_str(), label.c_str(), tip.c_str(),
                       OverworldPropertyField::kCustomTileset, i, property_map,
                       raw, nullptr, supported.ok() ? nullptr : reason.c_str());
        }
        ImGui::EndTable();
      }
      ImGui::TreePop();
    }
  }
}

void OverworldSidebar::SetTile16ReferenceHover(int map_id, int area_x,
                                               int area_y) {
  if (tile16_reference_pinned_) {
    tile16_reference_live_hover_ = false;
    return;
  }
  tile16_reference_live_hover_ = true;
  tile16_reference_has_selection_ = true;
  tile16_reference_map_ = map_id;
  tile16_reference_x_ = area_x;
  tile16_reference_y_ = area_y;
}

void OverworldSidebar::PickTile16ReferenceAt(int map_id, int area_x,
                                             int area_y) {
  tile16_reference_live_hover_ = false;
  tile16_reference_has_selection_ = true;
  tile16_reference_pinned_ = true;
  tile16_reference_map_ = map_id;
  tile16_reference_x_ = area_x;
  tile16_reference_y_ = area_y;
}

void OverworldSidebar::ClearTile16ReferenceHover() {
  // Leaving the canvas must not erase the last valid selection: the user needs
  // to move into the sidebar and click Pin without losing the tile.
  tile16_reference_live_hover_ = false;
}

void OverworldSidebar::InvalidateTile16ReferenceContext() {
  sea_zora_cache_.reset();
  tile16_source_pick_mode_ = false;
  tile16_reference_has_selection_ = false;
  tile16_reference_live_hover_ = false;
  tile16_reference_pinned_ = false;
}

void OverworldSidebar::SetTile16ReferencePinned(bool pinned) {
  tile16_reference_pinned_ = pinned && tile16_reference_has_selection_;
  if (tile16_reference_pinned_)
    tile16_reference_live_hover_ = false;
}

void OverworldSidebar::NotifyTile16ReferenceMapContext(int current_world) {
  if (!overworld_ || !overworld_->is_loaded()) {
    InvalidateTile16ReferenceContext();
    return;
  }
  if (!tile16_reference_has_selection_)
    return;
  const int occ_world =
      OverworldCanvasLayout::WorldForMap(tile16_reference_map_);
  if (occ_world != current_world)
    InvalidateTile16ReferenceContext();
}

void OverworldSidebar::SetTile16ReferencePolicyPathForTest(
    const std::string& path) {
  std::snprintf(tile16_reference_policy_path_.data(),
                tile16_reference_policy_path_.size(), "%s", path.c_str());
  CommitTile16ReferencePolicyPath(true);
}

void OverworldSidebar::ReloadTile16ReferencePolicyForTest() {
  CommitTile16ReferencePolicyPath(true);
}

void OverworldSidebar::CommitTile16ReferencePolicyPath(bool force_reload) {
  const std::string path(tile16_reference_policy_path_.data());
  if (!force_reload && path == tile16_reference_policy_committed_path_)
    return;
  tile16_reference_policy_committed_path_ = path;
  tile16_reference_policy_.reset();
  tile16_reference_policy_error_.clear();
  if (path.empty())
    return;
  ++tile16_reference_policy_load_count_;
  auto parsed = cli::overworld::LoadTileReferencePolicy(path);
  if (!parsed.ok()) {
    tile16_reference_policy_error_ = std::string(parsed.status().message());
    return;
  }
  tile16_reference_policy_ = std::move(*parsed);
}

void OverworldSidebar::DrawTile16ReferenceSection() {
  ImGui::Checkbox(tr("Pick source (click, no paint)"),
                  &tile16_source_pick_mode_);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr("While on, a left-click on the map pins that "
                               "occurrence for inspection and never paints "
                               "tiles. Turn off to paint normally."));
  }
  ImGui::BeginDisabled(!tile16_reference_has_selection_);
  bool pinned = tile16_reference_pinned_;
  if (ImGui::Checkbox(tr("Pin occurrence"), &pinned))
    SetTile16ReferencePinned(pinned);
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr("Keep the last map/cell while the cursor moves. "
                               "Read-only; does not edit terrain or Save."));
  }
  if (tile16_reference_has_selection_ && !tile16_reference_pinned_) {
    ImGui::SameLine();
    ImGui::TextDisabled("%s", tile16_reference_live_hover_
                                  ? tr("(live hover)")
                                  : tr("(last selection)"));
  }

  if (!tile16_reference_has_selection_) {
    ImGui::TextDisabled("%s", tr("Hover a map tile to inspect an occurrence."));
  } else if (!overworld_ || !overworld_->is_loaded()) {
    ImGui::TextDisabled("%s", tr("Overworld is not loaded."));
  } else {
    const cli::overworld::TileReferencePolicy* policy =
        tile16_reference_policy_ ? &*tile16_reference_policy_ : nullptr;

    auto inspection = cli::overworld::InspectTile16Reference(
        *overworld_, tile16_reference_map_, tile16_reference_x_,
        tile16_reference_y_, policy);
    if (!inspection.ok()) {
      ImGui::TextColored(gui::GetErrorColor(), "%s",
                         std::string(inspection.status().message()).c_str());
    } else {
      const auto& cell = inspection->location;
      ImGui::TextWrapped("Screen $%02X  (%d,%d)  Tile16 $%03X", cell.screen_id,
                         cell.screen_x, cell.screen_y, inspection->tile16);
      if (cell.screen_id != cell.parent_map)
        ImGui::TextDisabled("Area $%02X  (%d,%d)", cell.parent_map, cell.area_x,
                            cell.area_y);
      ImGui::Text("%s", absl::StrFormat("Status: %s",
                                        cli::overworld::TileReferenceStatusName(
                                            inspection->status))
                            .c_str());
      if (!inspection->reason.empty())
        ImGui::TextWrapped("%s", inspection->reason.c_str());
      if (!inspection->rule_id.empty())
        ImGui::TextDisabled("%s", inspection->rule_id.c_str());
      if (!inspection->user_ruling.empty())
        ImGui::TextWrapped("%s", inspection->user_ruling.c_str());
      if (!tile16_reference_policy_error_.empty()) {
        ImGui::TextColored(gui::GetErrorColor(), "%s",
                           tile16_reference_policy_error_.c_str());
      }

      static constexpr const char* kCorners[] = {"TL", "TR", "BL", "BR"};
      if (ImGui::BeginTable("##Tile16RefQuads", 5,
                            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn(gui::ColumnLabel(tr("Q"), "quadrant").c_str());
        ImGui::TableSetupColumn(gui::ColumnLabel(tr("Tile8"), "tile8").c_str());
        ImGui::TableSetupColumn(gui::ColumnLabel(tr("Pal"), "palette").c_str());
        ImGui::TableSetupColumn(gui::ColumnLabel(tr("Flip"), "flip").c_str());
        ImGui::TableSetupColumn(gui::ColumnLabel(tr("Type"), "type").c_str());
        ImGui::TableHeadersRow();
        for (int i = 0; i < 4; ++i) {
          const auto& q = inspection->quadrants[i];
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::TextUnformatted(kCorners[i]);
          ImGui::TableNextColumn();
          ImGui::Text("$%03X", q.tile8_id);
          ImGui::TableNextColumn();
          ImGui::Text("%d", q.palette);
          ImGui::TableNextColumn();
          ImGui::Text("%c%c", q.flip_x ? 'H' : '-', q.flip_y ? 'V' : '-');
          ImGui::TableNextColumn();
          if (q.tile_type.has_value())
            ImGui::Text("$%02X", *q.tile_type);
          else
            ImGui::TextUnformatted("?");
        }
        ImGui::EndTable();
      }

      if (ImGui::TreeNode(tr("Neighbors (3x3)"))) {
        if (ImGui::BeginTable(
                "##Tile16RefNeighbors", 3,
                ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
          for (int row = 0; row < 3; ++row) {
            ImGui::TableNextRow();
            for (int col = 0; col < 3; ++col) {
              ImGui::TableNextColumn();
              const auto& n = inspection->neighbors[row * 3 + col];
              if (!n.in_bounds || !n.tile16.has_value())
                ImGui::TextUnformatted("--");
              else if (n.dx == 0 && n.dy == 0)
                ImGui::Text("[$%03X]", *n.tile16);
              else
                ImGui::Text("$%03X", *n.tile16);
            }
          }
          ImGui::EndTable();
        }
        ImGui::TreePop();
      }
      if (sea_zora::IsSeaZoraScreen(cell.screen_id)) {
        DrawSeaZoraSourceSection(cell.screen_id, inspection->tile16);
      }
    }
  }

  if (ImGui::TreeNode(tr("Policy JSON"))) {
    const char* reload_label = tr("Reload");
    const float reload_w = ImGui::CalcTextSize(reload_label).x +
                           ImGui::GetStyle().FramePadding.x * 2.0f;
    const float policy_label_w = ImGui::CalcTextSize(tr("Policy JSON")).x +
                                 ImGui::GetStyle().ItemInnerSpacing.x;
    const float avail_w = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(std::max(
        gui::ScaledPx(64.0f),
        avail_w - reload_w - policy_label_w - ImGui::GetStyle().ItemSpacing.x));
    const bool enter = ImGui::InputText(tr("Policy JSON"),
                                        tile16_reference_policy_path_.data(),
                                        tile16_reference_policy_path_.size(),
                                        ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s",
                        tr("Optional source-reference policy. Loaded on Enter, "
                           "edit-commit, or Reload — not every frame."));
    }
    if (enter || ImGui::IsItemDeactivatedAfterEdit())
      CommitTile16ReferencePolicyPath(false);
    ImGui::SameLine();
    if (ImGui::Button(reload_label))
      CommitTile16ReferencePolicyPath(true);
    ImGui::TreePop();
  }
}

void OverworldSidebar::DrawSeaZoraSourceSection(int screen, int tile16) {
  ImGui::Separator();
  if (!ImGui::TreeNodeEx(tr("Sea Zora source"), ImGuiTreeNodeFlags_DefaultOpen))
    return;
  ImGui::TextWrapped("%s", tr("Sources for the four visible quadrants"));
  const ProjectGraphicsSource* source = sea_zora_hooks_.graphics_source
                                            ? sea_zora_hooks_.graphics_source()
                                            : nullptr;
  const std::string preview_config =
      sea_zora_hooks_.graphics_preview_config_path
          ? sea_zora_hooks_.graphics_preview_config_path()
          : std::string();
  if (ImGui::SmallButton(tr("Refresh")))
    ++sea_zora_generation_;
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr("Re-resolve after editing sheets, palettes or "
                               "the project graphics source."));
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Build Sea Zora screens"))) {
    // Explicit user action; the inspector itself never builds maps. Building
    // can evict least-recently-used maps from the editor's build cache.
    for (int s : sea_zora::kScreens)
      (void)overworld_->EnsureMapBuilt(s);
    ++sea_zora_generation_;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr("Builds $90 $91 $98 $99 $A0 $A1 so the control "
                               "comparison can resolve. May evict other "
                               "cached maps."));
  }

  if (!sea_zora_cache_ || sea_zora_cache_screen_ != screen ||
      sea_zora_cache_tile16_ != tile16 ||
      sea_zora_cache_generation_ != sea_zora_generation_ ||
      sea_zora_cache_source_ != source ||
      sea_zora_cache_config_ != preview_config ||
      sea_zora::BuildStateChanged(*overworld_, *sea_zora_cache_, source)) {
    sea_zora::InspectorConfigs configs;
    if (sea_zora_cache_ && sea_zora_cache_generation_ == sea_zora_generation_ &&
        sea_zora_cache_config_ == preview_config &&
        sea_zora_cache_source_ == source)
      configs = std::move(sea_zora_cache_->configs);
    sea_zora_cache_ = std::make_shared<sea_zora::Inspection>(
        sea_zora::Inspect(*overworld_, screen, tile16, source, preview_config,
                          std::move(configs)));
    sea_zora_cache_screen_ = screen;
    sea_zora_cache_tile16_ = tile16;
    sea_zora_cache_generation_ = sea_zora_generation_;
    sea_zora_cache_source_ = source;
    sea_zora_cache_config_ = preview_config;
  } else if (sea_zora_cache_->ok) {
    const auto* map = sea_zora::internal::ResolvingMap(*overworld_, screen);
    if (map) {
      sea_zora::RefreshPixels(*sea_zora_cache_, map->current_tile16_blockset(),
                              map->current_palette());
    }
  }
  const sea_zora::Inspection& in = *sea_zora_cache_;
  if (!in.ok) {
    ImGui::TextColored(gui::GetWarningColor(), "%s", in.error.c_str());
    ImGui::TreePop();
    return;
  }

  ImGui::Text("%s", absl::StrFormat(
                        "Screen $%02X (resolves on $%02X)  GFX $%02X"
                        "  Pal $%02X  Tile16 $%03X%s",
                        in.screen, in.clicked.resolving_map,
                        in.clicked.area_graphics, in.clicked.area_palette,
                        in.tile16, in.page_override ? "  [page override]" : "")
                        .c_str());

  if (in.preview_valid) {
    constexpr float kCell = 10.0f;
    const float scale = gui::ScaledPx(kCell);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 16; ++x) {
        const auto& px = in.preview[y * 16 + x];
        // Index 0 of every sub-palette is transparent in game.
        const bool transparent = (px.index & 0x0F) == 0;
        // yaze-lint: allow-color: Preview contrast over game art.
        const ImU32 col = transparent ? IM_COL32(40, 40, 40, 255)
                                      // yaze-lint: allow-color: Source pixels.
                                      : IM_COL32(px.r, px.g, px.b, 255);
        dl->AddRectFilled(
            ImVec2(origin.x + x * scale, origin.y + y * scale),
            ImVec2(origin.x + (x + 1) * scale, origin.y + (y + 1) * scale),
            col);
      }
    }
    dl->AddRect(origin, ImVec2(origin.x + 16 * scale, origin.y + 16 * scale),
                // yaze-lint: allow-color: Preview contrast over game art.
                IM_COL32(200, 200, 200, 255));
    ImGui::Dummy(ImVec2(16 * scale, 16 * scale));
    ImGui::TextDisabled("%s", tr("True preview: this screen's own Tile16 "
                                 "blockset and palette."));
  }

  static constexpr const char* kCorners[] = {"TL", "TR", "BL", "BR"};
  static constexpr const char* kBankSource[] = {
      "shared session group", "independent ROM group", "area override",
      "custom tile groups"};
  // One block per quadrant (no wide table) so it stays readable at the normal
  // sidebar width.
  for (int q = 0; q < 4; ++q) {
    const auto& qs = in.clicked.quadrants[q];
    const auto& bank = in.banks[q];
    ImGui::PushID(q);
    ImGui::Separator();
    ImGui::TextWrapped("%s drawn $%03X  row %d%s%s%s", kCorners[q],
                       qs.drawn_tile8, qs.drawn_palette, qs.flip_x ? " H" : "",
                       qs.flip_y ? " V" : "", qs.priority ? " priority" : "");
    if (qs.ReplacesOperand()) {
      const auto stored = gfx::WordToTileInfo(qs.operand_word);
      ImGui::TextWrapped("Stored $%03X  row %d%s%s%s", stored.id_,
                         stored.palette_, stored.horizontal_mirror_ ? " H" : "",
                         stored.vertical_mirror_ ? " V" : "",
                         stored.over_ ? " priority" : "");
    }
    ImGui::Indent();
    ImGui::TextWrapped("%s: %s", sea_zora::DrawBasisName(qs.basis),
                       sea_zora::SourceClassName(qs.cls));
    switch (qs.cls) {
      case sea_zora::SourceClass::kNative3bpp:
      case sea_zora::SourceClass::kAnimated:
        ImGui::TextWrapped("sheet $%02X%s", qs.sheet,
                           qs.sheet_override ? " (unsaved edit)" : "");
        break;
      case sea_zora::SourceClass::kResident4bpp:
        if (qs.resident.resolved) {
          ImGui::TextWrapped(
              "%s tile %zu (+$%zX)%s", qs.resident.resource_id.c_str(),
              qs.resident.resource_tile, qs.resident.resource_tile * 32,
              qs.resident.dirty ? " (unsaved)" : "");
        } else {
          ImGui::TextDisabled("resource unresolved");
        }
        break;
      case sea_zora::SourceClass::kNone:
        break;
    }
    // Effective animation, explicit for every quadrant.
    switch (qs.animation.kind) {
      case sea_zora::AnimationKind::kStatic:
        ImGui::TextDisabled("%s", tr("animation: static"));
        break;
      case sea_zora::AnimationKind::kNativeSheet:
        ImGui::TextColored(gui::GetInfoColor(), "%s",
                           tr("animation: engine-driven animated sheet"));
        break;
      case sea_zora::AnimationKind::kProjectFrames:
        ImGui::TextColored(
            qs.animation.frames_differ ? gui::GetInfoColor()
                                       : gui::GetWarningColor(),
            "%s",
            absl::StrFormat(
                "animation: %d project frames%s", qs.animation.frame_count,
                qs.animation.frames_differ ? "" : " (all identical)")
                .c_str());
        break;
      case sea_zora::AnimationKind::kUnknown:
        ImGui::TextColored(gui::GetWarningColor(), "%s",
                           tr("animation: unknown (preview config "
                              "unavailable)"));
        break;
    }
    if (bank.available) {
      const int src = static_cast<int>(bank.source);
      ImGui::TextWrapped(
          "bank: slot %d, group %d, main $%02X, effective $%02X%s; %s%s",
          bank.slot, bank.main_group_id, bank.main_sheet, bank.effective_sheet,
          bank.bottom_half_only ? " (bottom half)" : "",
          src >= 0 && src < 4 ? kBankSource[src] : "?",
          qs.high_palette_half ? ", high palette half" : "");
    }
    // Real sub-palette colors this quadrant is drawn with.
    {
      ImDrawList* dl = ImGui::GetWindowDrawList();
      const ImVec2 o = ImGui::GetCursorScreenPos();
      const float sw = gui::ScaledPx(9.0f);
      for (int c = 0; c < 16; ++c) {
        const auto& col = in.subpalette[q][c];
        dl->AddRectFilled(ImVec2(o.x + c * sw, o.y),
                          ImVec2(o.x + (c + 1) * sw, o.y + sw),
                          // yaze-lint: allow-color: Source pixels.
                          IM_COL32(col.r, col.g, col.b, 255));
      }
      ImGui::Dummy(ImVec2(16 * sw, sw));
      ImGui::TextDisabled("palette row %d, indices $%02X-$%02X",
                          qs.drawn_palette, qs.drawn_palette * 16,
                          qs.drawn_palette * 16 + 15);
    }
    if (qs.jump == sea_zora::JumpKind::kGraphicsSheet) {
      if (sea_zora_hooks_.open_sheet) {
        if (ImGui::SmallButton(tr("Open sheet")))
          sea_zora_hooks_.open_sheet(qs.sheet);
      } else {
        ImGui::TextDisabled("%s", tr("no sheet editor hook"));
      }
    } else if (qs.jump == sea_zora::JumpKind::kProjectResource) {
      if (sea_zora_hooks_.open_project_resource) {
        if (ImGui::SmallButton(tr("Open resource")))
          sea_zora_hooks_.open_project_resource(qs.resident.resource_id);
      } else {
        ImGui::TextDisabled("%s", tr("no resource editor hook"));
      }
    } else {
      ImGui::TextWrapped("%s", qs.jump_reason.c_str());
    }
    ImGui::Unindent();
    ImGui::PopID();
  }
  ImGui::Separator();

  for (int q = 0; q < 4; ++q) {
    const auto& qs = in.clicked.quadrants[q];
    if (qs.sharing_tile16_count > 0) {
      ImGui::TextDisabled(
          "%s",
          absl::StrFormat("%s tile8 $%03X also drawn by %d "
                          "other Tile16s",
                          kCorners[q], qs.drawn_tile8, qs.sharing_tile16_count)
              .c_str());
    }
    if (qs.resident.resolved && qs.resident.consumer_parent_maps.size() > 1) {
      std::string maps;
      for (int m : qs.resident.consumer_parent_maps)
        maps += absl::StrFormat("$%02X ", m);
      ImGui::TextDisabled(
          "%s", absl::StrFormat("%s resource %s shared by maps %s", kCorners[q],
                                qs.resident.resource_id, maps)
                    .c_str());
    }
  }

  if (ImGui::TreeNode(tr("Control screens"))) {
    if (ImGui::BeginTable("##SeaZoraControls", 4,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
      ImGui::TableSetupColumn("Screen");
      ImGui::TableSetupColumn("GFX/Pal");
      ImGui::TableSetupColumn("Result");
      ImGui::TableSetupColumn("Jump");
      ImGui::TableHeadersRow();
      for (size_t i = 0; i < in.siblings.size(); ++i) {
        const auto& sib = in.siblings[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("$%02X%s", sib.screen, sib.screen == in.screen ? " *" : "");
        ImGui::TableNextColumn();
        if (sib.built)
          ImGui::Text("$%02X/$%02X", sib.area_graphics, sib.area_palette);
        else
          ImGui::TextDisabled("--");
        ImGui::TableNextColumn();
        if (!sib.built) {
          ImGui::TextDisabled("%s", tr("not built"));
        } else if (in.sibling_same[i]) {
          ImGui::TextColored(gui::GetSuccessColor(), "%s", tr("same source"));
        } else {
          std::string diff;
          for (int q = 0; q < 4; ++q)
            if (sib.signature[q] != in.clicked.signature[q])
              diff += absl::StrFormat("%s ", kCorners[q]);
          ImGui::TextColored(gui::GetWarningColor(), "differs: %s",
                             diff.c_str());
        }
        ImGui::TableNextColumn();
        if (sea_zora_hooks_.jump_to_map && sib.screen != in.screen &&
            ImGui::SmallButton(tr("Go"))) {
          sea_zora_hooks_.jump_to_map(sib.screen);
        }
        ImGui::PopID();
      }
      ImGui::EndTable();
    }
    ImGui::TreePop();
  }

  if (sea_zora_hooks_.select_tile16 &&
      ImGui::SmallButton(tr("Select in Tile16 editor")))
    sea_zora_hooks_.select_tile16(tile16);
  if (sea_zora_hooks_.open_tile16_inventory) {
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Tile16 inventory")))
      sea_zora_hooks_.open_tile16_inventory(tile16);
  }
  if (sea_zora_hooks_.focus_art_catalog) {
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Art Catalog")))
      sea_zora_hooks_.focus_art_catalog(absl::StrFormat("%03X", tile16));
  }
  ImGui::TreePop();
}

void OverworldSidebar::CancelScreenColorEdit() {
  screen_color_picker_open_ = false;
  screen_color_picker_map_ = -1;
  screen_color_picker_index_ = -1;
  screen_color_picker_source_.clear();
}

void OverworldSidebar::DrawPaletteSection(int property_map, int current_map,
                                          int game_state,
                                          bool& show_custom_bg_color_editor) {
  const auto* map = overworld_->overworld_map(property_map);
  if (!map || !BeginFieldTable("PaletteFields")) {
    return;
  }
  const auto rom_version = zelda3::OverworldVersionHelper::GetVersion(*rom_);
  const int state = std::clamp(game_state, 0, 2);

  const LabelTarget area_palette{"Area palette", "overworld_area_palette",
                                 map->area_palette()};
  HexByteField("AreaPalette", tr("Area Palette"),
               tr("Aux palette set for trees, roofs, rocks, and regional "
                  "accents (hex)"),
               OverworldPropertyField::kAreaPalette, 0, property_map,
               map->area_palette(), &area_palette);

  if (zelda3::OverworldVersionHelper::SupportsCustomBGColors(rom_version)) {
    const LabelTarget main_palette{"Main palette", "overworld_main_palette",
                                   map->main_palette()};
    HexByteField("MainPalette", tr("Main Palette"),
                 tr("Shared world palette bank for grass, water, and cliffs "
                    "(ZSCustomOverworld v2+, hex)"),
                 OverworldPropertyField::kMainPalette, 0, property_map,
                 map->main_palette(), &main_palette);
  }

  const std::string sprite_tip = absl::StrFormat(
      "Enemy/NPC sprite palette during \"%s\" (hex)", kGameStateNames[state]);
  const LabelTarget sprite_palette{"Sprite palette", "overworld_sprite_palette",
                                   map->sprite_palette(state)};
  HexByteField("SpritePalette", tr("Sprite Palette"), sprite_tip.c_str(),
               OverworldPropertyField::kSpritePalette, state, property_map,
               map->sprite_palette(state), &sprite_palette);
  ImGui::EndTable();

  if (zelda3::OverworldVersionHelper::SupportsCustomBGColors(rom_version)) {
    ImGui::Spacing();
    if (ImGui::Button(ICON_MD_FORMAT_COLOR_FILL " Background Color...",
                      ImVec2(-FLT_MIN, 0))) {
      show_custom_bg_color_editor = true;
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "%s",
          tr("Open the per-area custom SNES BGR555 background color editor."));
    }
  }

  const auto layout = zelda3::InspectOverworldLayout(
      *rom_, overworld_->layout_inspect_options());
  if (!rom::IsNativeSpecialOverworldLayout(layout.lyra_layout) ||
      layout.lyra_layout.revision != 4 || current_map < 0x80 ||
      current_map >= overworld_->materialized_map_count())
    return;
  // Native appearance belongs to the selected physical screen even while its
  // effective graphics and palette still inherit from the area owner.
  property_map = current_map;
  map = overworld_->overworld_map(current_map);
  if (!map)
    return;
  if (map->parent() != current_map &&
      !core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance) {
    // The game reads every page of a multi-screen area through its parent.
    ImGui::Spacing();
    ImGui::TextWrapped("%s", absl::StrFormat("Screen BG follows area parent "
                                             "0x%02X.",
                                             map->parent())
                                 .c_str());
    return;
  }
  const auto admission = map_properties_system_->CheckPropertyEditSupported(
      {current_map, OverworldPropertyField::kScreenColor, 0, 0});
  const bool read_only_layout = !admission.ok();
  const auto map_context =
      NativeScreenColorContext(layout.lyra_layout, *map, state);

  ImGui::Spacing();
  ImGui::TextWrapped("%s",
                     tr("Saved for editing; game build support is pending."));
  if (read_only_layout) {
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       tr("Layout is read-only; screen color edits are "
                          "disabled for this session."));
  }

  const uint8_t flags = map->native_appearance_flags();
  int appearance_mode = (flags & 1) == 0 ? 0 : ((flags & 2) != 0 ? 2 : 1);
  const char* mode_labels[] = {tr("Use area appearance"),
                               tr("Use screen appearance (source palette)"),
                               tr("Use screen appearance (customize colors)")};
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(tr("Screen BG (physical screen)"));
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s",
        tr("Applies to the selected screen. Music and sprite settings still "
           "follow the gameplay area."));
  }
  {
    gui::ItemWidthScope width_scope(-FLT_MIN);
    gui::DisabledScope disabled(read_only_layout);
    const bool mode_open =
        ImGui::BeginCombo("##ScreenAppearMode", mode_labels[appearance_mode]);
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        absl::StrFormat("OverworldSidebar/native_screen/m%02X/mode",
                        property_map),
        "combo", ImGui::GetItemID());
    if (mode_open) {
      for (int mode = 0; mode < 3; ++mode) {
        const bool selected = appearance_mode == mode;
        if (ImGui::Selectable(mode_labels[mode], selected) &&
            !read_only_layout) {
          appearance_mode = mode;
          Apply(OverworldPropertyField::kScreenAppearance, 0, property_map,
                mode == 0 ? 0 : (mode == 2 ? 3 : 1));
        }
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            absl::StrFormat(
                "OverworldSidebar/native_screen/m%02X/mode_option%d",
                property_map, mode),
            "selectable", ImGui::GetItemID());
        if (selected)
          ImGui::SetItemDefaultFocus();
      }
      ImGui::EndCombo();
    }
  }

  if (appearance_mode == 0) {
    return;
  }

  {
    gui::DisabledScope disabled(read_only_layout);
    if (ImGui::Button(tr(ICON_MD_RESTORE " Reset screen colors from source"),
                      ImVec2(-FLT_MIN, 0))) {
      if (!read_only_layout) {
        const auto batch =
            map_properties_system_->BuildNativeScreenColorsResetFromSource(
                property_map);
        if (!batch.ok()) {
          edit_error_ = std::string(batch.status().message());
        } else if (!batch->empty()) {
          const auto status = map_properties_system_->ApplyPropertyEdits(
              *batch, tr("Reset native screen colors from source"));
          edit_error_ = status.ok() ? "" : std::string(status.message());
        }
      }
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s",
        tr("Copies this screen's source palette into its saved colors and "
           "selects the source palette. Undo restores the previous colors."));
  }
  gui::WidgetIdRegistry::Instance().RegisterWidget(
      absl::StrFormat("OverworldSidebar/native_screen/m%02X/reset_source",
                      property_map),
      "button", ImGui::GetItemID());

  const bool customize = appearance_mode == 2;
  if (!customize) {
    CancelScreenColorEdit();
    return;
  }

  constexpr int kCols = 16;
  constexpr int kRows = 8;
  const float swatch_gap = std::max(1.0f, gui::ScaledPx(2.0f));
  const float ideal_swatch = gui::ScaledPx(20.0f);
  const float avail_row = std::max(0.0f, ImGui::GetContentRegionAvail().x);
  const float swatch_px =
      avail_row > 0.0f
          ? std::clamp(
                std::floor((avail_row - (kCols - 1) * swatch_gap) / kCols),
                gui::ScaledPx(8.0f), ideal_swatch)
          : ideal_swatch;
  const auto& row = map->native_appearance_bg_palette();

  if (screen_color_picker_map_ != property_map ||
      (screen_color_picker_open_ &&
       screen_color_picker_source_ != map_context)) {
    CancelScreenColorEdit();
  }

  bool open_color_picker = false;
  for (int r = 0; r < kRows; ++r) {
    gui::IdScope row_id(r);
    for (int c = 0; c < kCols; ++c) {
      if (c > 0) {
        ImGui::SameLine(0.0f, swatch_gap);
      }
      const int idx = r * kCols + c;
      const std::string path = absl::StrFormat(
          "OverworldSidebar/native_screen/m%02X/swatch%02X", property_map, idx);
      gui::IdScope swatch_id(idx);
      gfx::SnesColor snes(row[idx]);
      const bool selected = screen_color_picker_open_ &&
                            screen_color_picker_index_ == idx &&
                            screen_color_picker_map_ == property_map;
      {
        gui::DisabledScope disabled(read_only_layout);
        if (gui::PaletteColorButton(
                "##sw", snes, selected, false, ImVec2(swatch_px, swatch_px),
                ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoPicker)) {
          if (!read_only_layout) {
            screen_color_picker_map_ = property_map;
            screen_color_picker_index_ = idx;
            screen_color_picker_source_ = map_context;
            screen_color_picker_original_bgr_ = row[idx];
            screen_color_picker_draft_bgr_ = row[idx];
            screen_color_picker_open_ = true;
            open_color_picker = true;
          }
        }
      }
      gui::WidgetIdRegistry::Instance().RegisterWidget(path, "button",
                                                       ImGui::GetItemID());
    }
  }

  if (open_color_picker)
    ImGui::OpenPopup("##NativeScreenColorPicker");
  const auto picker_bounds =
      gui::ConstrainToViewport(gui::ScaledSize(220.0f, 240.0f));
  const ImVec2 picker_sz(
      std::clamp(gui::ScaledPx(320.0f), picker_bounds.min_size.x,
                 picker_bounds.max_size.x),
      std::clamp(gui::ScaledPx(360.0f), picker_bounds.min_size.y,
                 picker_bounds.max_size.y));
  ImGui::SetNextWindowSize(picker_sz, ImGuiCond_FirstUseEver);
  if (ImGui::BeginPopup("##NativeScreenColorPicker",
                        ImGuiWindowFlags_NoSavedSettings)) {
    const bool context_ok = screen_color_picker_map_ == property_map &&
                            screen_color_picker_index_ >= 0 &&
                            screen_color_picker_index_ < 128 &&
                            screen_color_picker_source_ == map_context;

    if (!context_ok) {
      ImGui::CloseCurrentPopup();
      CancelScreenColorEdit();
    } else {
      ImGui::Text("%s",
                  absl::StrFormat("%s 0x%02X  [%d]", tr("Screen color"),
                                  property_map, screen_color_picker_index_)
                      .c_str());
      ImGui::TextDisabled("%s", tr("Enter commits; Escape cancels the draft."));
      ImVec4 im = gui::ConvertSnesColorToImVec4(
          gfx::SnesColor(screen_color_picker_draft_bgr_));
      ImGuiColorEditFlags picker_flags = ImGuiColorEditFlags_DisplayHSV |
                                         ImGuiColorEditFlags_PickerHueBar |
                                         ImGuiColorEditFlags_NoAlpha;

      const int idx = screen_color_picker_index_;
      bool picker_deactivated = false;
      gui::InputHexResult hex;
      {
        gui::DisabledScope disabled(read_only_layout);
        if (ImGui::ColorPicker4("##picker", reinterpret_cast<float*>(&im),
                                picker_flags)) {
          screen_color_picker_draft_bgr_ =
              gui::ConvertImVec4ToSnesColor(im).snes();
        }
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            absl::StrFormat("OverworldSidebar/native_screen/m%02X/color_picker",
                            property_map),
            "color_picker", ImGui::GetItemID());
        picker_deactivated = ImGui::IsItemDeactivatedAfterEdit();
        const float hex_w = std::max(
            gui::ScaledPx(90.0f), ImGui::CalcTextSize("FFFF").x +
                                      ImGui::GetStyle().FramePadding.x * 2.0f +
                                      gui::ScaledPx(12.0f));
        hex = gui::InputHexWordEx("SNES (BGR555)",
                                  &screen_color_picker_draft_bgr_, hex_w, true);
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            absl::StrFormat("OverworldSidebar/native_screen/m%02X/color_value",
                            property_map),
            "input", ImGui::GetItemID());
      }

      if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        ImGui::CloseCurrentPopup();
        CancelScreenColorEdit();
      }

      auto record_matches = [&]() -> bool {
        const auto* m = overworld_->overworld_map(property_map);
        return m && screen_color_picker_source_ == map_context &&
               m->native_appearance_bg_palette()[idx] ==
                   screen_color_picker_original_bgr_;
      };

      const bool deactivated = picker_deactivated || hex.ShouldApply();
      const bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter);

      const bool commit_now =
          (deactivated || enter) && record_matches() && !read_only_layout &&
          screen_color_picker_draft_bgr_ != screen_color_picker_original_bgr_;

      if (commit_now) {
        Apply(OverworldPropertyField::kScreenColor, idx, property_map,
              screen_color_picker_draft_bgr_);
        ImGui::CloseCurrentPopup();
        CancelScreenColorEdit();
      } else if (deactivated || enter) {
        ImGui::CloseCurrentPopup();
        CancelScreenColorEdit();
      }
    }
    ImGui::EndPopup();
  }
}

void OverworldSidebar::DrawMusicSection(int property_map) {
  const auto* map = overworld_->overworld_map(property_map);
  if (!map || !BeginFieldTable("MusicFields")) {
    return;
  }
  for (int i = 0; i < 4; ++i) {
    const std::string id = absl::StrFormat("Music%d", i);
    const LabelTarget music{kMusicLabels[i], "overworld_music",
                            map->area_music(i)};
    HexByteField(id.c_str(), tr(kMusicLabels[i]), tr(kMusicTooltips[i]),
                 OverworldPropertyField::kMusic, i, property_map,
                 map->area_music(i), &music);
  }
  ImGui::EndTable();
}

void OverworldSidebar::DrawEffectsSection(int property_map,
                                          bool& show_overlay_editor) {
  auto* map = overworld_->mutable_overworld_map(property_map);
  if (!map) {
    return;
  }
  const auto rom_version = zelda3::OverworldVersionHelper::GetVersion(*rom_);
  if (rom_version != zelda3::OverworldVersion::kVanilla) {
    ImGui::PushID("InlineSubscreen");
    map_properties_system_->DrawOverlayEditor(property_map,
                                              show_overlay_editor);
    ImGui::PopID();
    ImGui::Separator();
  }
}

void OverworldSidebar::DrawTransitions(int screen, int owner) {
  auto* map = overworld_->mutable_overworld_map(owner);
  if (!map || !rom_)
    return;
  gui::IdScope scope(owner);
  const auto version = zelda3::OverworldVersionHelper::GetVersion(*rom_);
  if (zelda3::OverworldVersionHelper::SupportsCustomBGColors(version)) {
    const bool native = rom::IsNativeSpecialOverworldLayout(
        overworld_->resolved_layout().lyra_layout);
    ImGui::TextWrapped(screen == owner
                           ? tr("Outgoing mosaic · area $%02X")
                           : tr("Inherited mosaic · edits affect area $%02X"),
                       owner);
    // Native table bits are U/D/L/R ($08/$04/$02/$01). The physical
    // neighbor and the source of the effect are independent.
    const char* directions[] = {"North", "South", "West", "East"};
    const int delta[] = {-8, 8, -1, 1};
    const int cell = screen % 64;
    const bool border[] = {cell < 8, cell >= 56, cell % 8 == 0, cell % 8 == 7};
    auto mosaic = map->mosaic_expanded();
    if (ImGui::BeginTable(
            "MosaicTable", 3,
            ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
      // Admission is common to all rows. Apply validates the actual edit.
      const auto status = map_properties_system_->CheckPropertyEditSupported(
          {owner, OverworldPropertyField::kMosaicExpanded, 0, 0});
      ImGui::TableSetupColumn(tr("Exit"), ImGuiTableColumnFlags_WidthFixed);
      ImGui::TableSetupColumn(tr("Grid"), ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn(tr("Effect"), ImGuiTableColumnFlags_WidthFixed);
      ImGui::TableHeadersRow();
      for (int i = 0; i < 4; ++i) {
        gui::IdScope row(i);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(tr(directions[i]));
        ImGui::TableNextColumn();
        const int id = screen + delta[i];
        const auto* neighbor =
            !border[i] && id >= 0 && id < overworld_->materialized_map_count()
                ? overworld_->overworld_map(id)
                : nullptr;
        if (neighbor && native && neighbor->parent() == owner)
          ImGui::TextDisabled("$%02X =", id);
        else if (neighbor)
          ImGui::Text("$%02X", id);
        else
          ImGui::TextDisabled("%s", border[i] ? tr("Edge") : tr("Unknown"));
        ImGui::TableNextColumn();
        ImGui::BeginDisabled(!status.ok());
        if (ImGui::Checkbox(mosaic[i] ? "Mosaic###effect" : "Smooth###effect",
                            &mosaic[i])) {
          Apply(OverworldPropertyField::kMosaicExpanded, i, owner,
                mosaic[i] ? 1 : 0);
        }
        gui::AutoRegisterLastItem("checkbox", absl::StrFormat("mosaic_%d", i));
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
          if (!status.ok())
            ImGui::SetTooltip("%s", status.ToString().c_str());
          else
            ImGui::SetTooltip("Area $%02X · %s · bit $%02X", owner,
                              tr(directions[i]), 8 >> i);
        }
      }
      ImGui::EndTable();
    }
    if (native)
      ImGui::TextWrapped("%s", tr("= Same area always scrolls smoothly. "
                                  "Special routes can override the grid."));
    ImGui::TextWrapped("%s", tr("Effects do not open blocked exits. Grid "
                                "neighbors show position only."));
  } else {
    bool mosaic = *map->mutable_mosaic();
    if (ImGui::Checkbox(tr("Mosaic effect"), &mosaic)) {
      Apply(OverworldPropertyField::kMosaic, 0, owner, mosaic ? 1 : 0);
    }
  }
}

}  // namespace editor
}  // namespace yaze
