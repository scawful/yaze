#include "app/editor/overworld/lyra_terrain_canvas.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "app/editor/overworld/entity/overworld_entity_renderer.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "util/i18n/tr.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::editor {
namespace {

using Document = core::LyraTerrainDocument;

uint32_t AllocateStableId(const std::vector<uint32_t>& existing_ids) {
  std::unordered_set<uint32_t> id_set(existing_ids.begin(), existing_ids.end());
  uint32_t candidate = 1;
  while (id_set.count(candidate) > 0) {
    ++candidate;
  }
  return candidate;
}

uint32_t AllocateSpriteId(const core::LyraAuthoringState& state) {
  std::vector<uint32_t> ids;
  for (const auto& map : state.maps) {
    for (const auto& s : map.sprites) {
      ids.push_back(s.id);
    }
  }
  return AllocateStableId(ids);
}

uint32_t AllocateDoorId(const core::LyraAuthoringState& state) {
  std::vector<uint32_t> ids;
  for (const auto& map : state.maps) {
    for (const auto& d : map.doors) {
      ids.push_back(d.id);
    }
  }
  return AllocateStableId(ids);
}

uint32_t AllocateExitId(const core::LyraAuthoringState& state) {
  std::vector<uint32_t> ids;
  for (const auto& map : state.maps) {
    for (const auto& e : map.exits) {
      ids.push_back(e.id);
    }
  }
  return AllocateStableId(ids);
}

uint32_t AllocateFlightPointId(const core::LyraAuthoringState& state) {
  std::vector<uint32_t> ids;
  for (const auto& f : state.flight_points) {
    ids.push_back(f.id);
  }
  return AllocateStableId(ids);
}

uint32_t AllocateEdgeConnectionId(const core::LyraAuthoringState& state) {
  std::vector<uint32_t> ids;
  for (const auto& c : state.edge_connections) {
    ids.push_back(c.id);
  }
  return AllocateStableId(ids);
}

// Edge of `map_id` that faces an adjacent `other`.
const char* FacingEdge(int map_id, int other) {
  if (other == map_id - Document::kColumns)
    return "north";
  if (other == map_id + Document::kColumns)
    return "south";
  return other < map_id ? "west" : "east";
}

// Lyra maps have no vanilla names; only a project label names them.
std::string MapName(int map_id) {
  const auto& labels = zelda3::GetResourceLabels();
  if (map_id >= Document::kFirstMap &&
      !labels.HasProjectLabel(zelda3::ResourceType::kOverworldMap, map_id)) {
    return {};
  }
  return labels.GetLabel(zelda3::ResourceType::kOverworldMap, map_id);
}

std::string NamedMap(int map_id) {
  const std::string name = MapName(map_id);
  return name.empty() ? absl::StrFormat("$%02X", map_id)
                      : absl::StrFormat("$%02X %s", map_id, name);
}

void DrawEdgeTilePicker(const char* label, int& value, int first, int last) {
  const std::string preview = std::to_string(value);
  if (!ImGui::BeginCombo(label, preview.c_str()))
    return;
  for (int tile = first; tile <= last; ++tile) {
    const bool selected = tile == value;
    const std::string option = std::to_string(tile);
    if (ImGui::Selectable(option.c_str(), selected))
      value = tile;
    if (selected)
      ImGui::SetItemDefaultFocus();
  }
  ImGui::EndCombo();
}

std::string SpriteTypeLabel(int type) {
  // ResolveSpriteName returns thread-local storage reused by the next call.
  const std::string name =
      zelda3::ResolveSpriteName(static_cast<uint16_t>(type));
  return absl::StrFormat("$%02X %s", type, name);
}

// Returns true only when the chosen type differs from the incoming one.
bool DrawSpriteTypePicker(const char* label, int& type,
                          std::array<char, 64>& filter) {
  const std::string preview = SpriteTypeLabel(type);
  if (!ImGui::BeginCombo(label, preview.c_str(), ImGuiComboFlags_HeightLarge)) {
    return false;
  }
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::InputTextWithHint("##filter", "Search ID or name", filter.data(),
                           filter.size());
  const std::string query = absl::AsciiStrToLower(filter.data());
  bool changed = false;
  for (int id = 0; id < 256; ++id) {
    const std::string option = SpriteTypeLabel(id);
    if (!query.empty() &&
        absl::AsciiStrToLower(option).find(query) == std::string::npos) {
      continue;
    }
    gui::IdScope id_scope(id);
    const bool selected = id == type;
    if (ImGui::Selectable(option.c_str(), selected) && !selected) {
      type = id;
      changed = true;
    }
    if (selected)
      ImGui::SetItemDefaultFocus();
  }
  ImGui::EndCombo();
  return changed;
}

}  // namespace

void LyraTerrainCanvas::DrawGameplayArea(int map_id,
                                         zelda3::Overworld& overworld,
                                         UndoManager& history) {
  if (!ImGui::CollapsingHeader("Gameplay area",
                               ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  // Keep a value copy: a selection below can replace the authoring vector.
  const auto* stored = document_->GameplayAreaForMap(map_id);
  const auto area = stored ? std::optional(*stored) : std::nullopt;
  if (area) {
    ImGui::Text("Parent: $%02X", area->parent_map_id);
    ImGui::TextWrapped("Ordered pages: %s", FormatMapIds(area->maps).c_str());
    if (ImGui::Button("Unassign whole area")) {
      status_ = SetGameplayArea(map_id, std::nullopt, overworld, history);
    }
  } else {
    ImGui::TextUnformatted("Parent: Unassigned");
  }
  const bool child = area && area->parent_map_id != map_id;
  if (child) {
    ImGui::TextWrapped("Select the parent page to change this area's size.");
  }
  gui::DisabledScope area_disabled(child);
  if (ImGui::BeginCombo("Assign this page as parent", "Choose footprint")) {
    using Size = core::LyraGameplayAreaSize;
    const std::array<std::pair<Size, const char*>, 4> options = {{
        {Size::kSmall, "Small (1 x 1 page)"},
        {Size::kWide, "Wide (2 x 1 pages)"},
        {Size::kTall, "Tall (1 x 2 pages)"},
        {Size::kLarge, "Large (2 x 2 pages)"},
    }};
    for (const auto& [size, label] : options) {
      const bool valid = core::LyraGameplayAreaFootprint(map_id, size).ok();
      gui::DisabledScope option_disabled(!valid);
      const bool selected = area && area->size == size;
      if (ImGui::Selectable(label, selected) && !selected) {
        status_ = SetGameplayArea(map_id, size, overworld, history);
      }
    }
    ImGui::EndCombo();
  }
  gui::WidgetIdRegistry::Instance().RegisterWidget(
      "LyraMapProperties/combo:GameplayFootprint", "combo",
      ImGui::GetID("Assign this page as parent"));
}

void LyraTerrainCanvas::DrawProperties(int map_id, int& state,
                                       zelda3::Overworld& overworld,
                                       UndoManager& history) {
  const bool has_native_rom =
      overworld.is_loaded() && overworld.rom() != nullptr &&
      overworld.rom()->is_loaded() &&
      rom::IsNativeSpecialOverworldLayout(overworld.rom()->InspectLyraLayout());
  if (!document_ && !has_native_rom) {
    return;
  }

  if (ImGui::IsKeyPressed(ImGuiKey_Escape))
    placement_kind_ = 0;
  const bool is_lyra = (map_id >= Document::kFirstMap &&
                        map_id < Document::kFirstMap + Document::kMapCount);
  if (!document_ && !is_lyra) {
    return;
  }

  if (is_lyra) {
    const int map_index = map_id - Document::kFirstMap;
    if (property_map_ != map_id) {
      property_map_ = map_id;
      copy_message_.clear();
      copy_failed_ = false;
    }
    core::LyraMapProperties& draft = PropertyDraftFor(map_index, &overworld);

    gui::IdScope properties_scope("LyraProperties");
    ImGui::Text(ICON_MD_MAP " Map Properties ($%02X)", map_id);
    if (ImGui::IsItemHovered()) {
      if (has_native_rom && document_) {
        ImGui::SetTooltip(
            "%s",
            tr("Apply Properties writes ROM descriptor entries 6 (8 GFX "
               "sheets) & 31 (palette set), reseals the descriptor and SNES "
               "checksum, and updates the Lyra sidecar draft. Save ROM / Save "
               "Project to persist."));
      } else if (has_native_rom) {
        ImGui::SetTooltip(
            "%s",
            tr("Apply Properties writes ROM descriptor entries 6 (8 GFX "
               "sheets) & 31 (palette set) and reseals the descriptor and SNES "
               "checksum. Save ROM to persist."));
      } else {
        ImGui::SetTooltip(
            "%s", tr("Apply Properties updates the Lyra terrain sidecar draft; "
                     "Save Project to persist."));
      }
    }
    ImGui::TextDisabled("%s", has_native_rom
                                  ? tr("Native tail map · hover title for save "
                                       "details")
                                  : tr("Sidecar draft · hover title for save "
                                       "details"));

    bool limitations_open = false;
    {
      gui::StyleColorGuard header_text_guard(ImGuiCol_Text,
                                             gui::GetWarningColor());
      limitations_open = ImGui::CollapsingHeader(
          ICON_MD_INFO " Tail Map Limitations ($A0-$BF)");
    }
    if (limitations_open) {
      ImGui::TextWrapped(
          "• Items & Bomb Doors: Disabled (pending SRAM event allocation in "
          "save file)\n"
          "• Exits: 1 free slot in vanilla table; multi-link requires ASM exit "
          "table v2\n"
          "• Entrances: Light-world trigger links v2 in development (Phase "
          "P2)\n"
          "• Sprites: Draft state only (requires actor compilation for ROM)");
    }
    if (document_) {
      DrawGameplayArea(map_id, overworld, history);
    }

    ImGui::Spacing();
    if (ImGui::CollapsingHeader(tr("Graphics & Palette"),
                                ImGuiTreeNodeFlags_DefaultOpen)) {
      if (ImGui::BeginTable(
              "##LyraMainPropsTable", 2,
              ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
        const float col_w = std::max(gui::ScaledPx(118.0f),
                                     ImGui::GetContentRegionAvail().x * 0.42f);
        ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed,
                                std::min(col_w, gui::ScaledPx(148.0f)));
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

        // Game state selector combo 0..2
        const char* state_names[] = {"State 0 (Start)", "State 1 (Zelda)",
                                     "State 2 (Master)"};
        int current_state = std::clamp(state, 0, 2);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tr("Story Phase"));
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              "%s",
              tr("Preview story phase for sprite graphics and palettes."));
        }
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::Combo("##GameState", &current_state, state_names, 3)) {
          state = current_state;
        }

        // Main palette (uint8_t) — preserve exact label for GetID.
        int main_pal = draft.main_palette;
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tr("Main Palette"));
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              "%s", tr("Shared world palette bank for grass, water, and "
                       "cliffs."));
        }
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputInt("##Main palette", &main_pal)) {
          draft.main_palette =
              static_cast<uint8_t>(std::clamp(main_pal, 0, 255));
        }
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            "LyraMapProperties/input:MainPalette", "input", ImGui::GetItemID());

        // Area palette (uint8_t) — preserve widget registration.
        int area_pal = draft.palette_set;
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tr("Area Palette"));
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              "%s", tr("Aux palette set for trees, roofs, and coastal/terrain "
                       "accents."));
        }
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputInt("##Area palette", &area_pal)) {
          draft.palette_set =
              static_cast<uint8_t>(std::clamp(area_pal, 0, 255));
        }
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            "LyraMapProperties/input:AreaPalette", "input", ImGui::GetItemID());

        // Animated GFX (uint8_t hex)
        int anim_sheet = draft.animated_sheet;
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tr("Animated GFX"));
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              "%s", tr("Animated tile sheet ID (water, flowers) in hex."));
        }
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputScalar("##AnimatedGFX", ImGuiDataType_S32, &anim_sheet,
                               nullptr, nullptr, "%02X",
                               ImGuiInputTextFlags_CharsHexadecimal)) {
          draft.animated_sheet =
              static_cast<uint8_t>(std::clamp(anim_sheet, 0, 255));
        }

        // Background color source readout
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("%s", tr("Background Colors"));
        ImGui::TableSetColumnIndex(1);
        if (draft.background_palette) {
          ImGui::TextWrapped("%s", tr("Project override (128 colors)"));
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "%s", tr("Native palettes and sprite colors stay unchanged."));
          }
          if (ImGui::SmallButton(tr("Use native palette"))) {
            draft.background_palette.reset();
            status_ = ApplyPropertyDraft(map_index, overworld, history);
          }
        } else {
          ImGui::TextDisabled("%s", tr("Native palette"));
        }

        ImGui::EndTable();
      }
    }

    // Custom GFX slots 0..7 (collapsed)
    if (ImGui::TreeNode("Custom GFX Slots")) {
      if (ImGui::BeginTable(
              "##LyraCustomGfxTable", 2,
              ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
        ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthFixed,
                                gui::ScaledPx(118.0f));
        ImGui::TableSetupColumn("Sheet", ImGuiTableColumnFlags_WidthStretch);
        for (int i = 0; i < 8; ++i) {
          gui::IdScope slot_scope(i);
          int sheet_val = draft.graphics_sheets[i];
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          ImGui::AlignTextToFramePadding();
          ImGui::Text("Slot %d", i);
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s",
                              tr("Hex sheet ID (FF inherits world default)."));
          }
          ImGui::TableSetColumnIndex(1);
          ImGui::SetNextItemWidth(-FLT_MIN);
          if (ImGui::InputScalar("##Sheet", ImGuiDataType_S32, &sheet_val,
                                 nullptr, nullptr, "%02X",
                                 ImGuiInputTextFlags_CharsHexadecimal)) {
            draft.graphics_sheets[i] =
                static_cast<uint8_t>(std::clamp(sheet_val, 0, 255));
          }
          gui::WidgetIdRegistry::Instance().RegisterWidget(
              absl::StrFormat("LyraMapProperties/input:CustomGfxSlot%d", i),
              "input_scalar", ImGui::GetItemID());
        }
        ImGui::EndTable();
      }
      ImGui::TreePop();
    }

    // Sprite set / palette for states 0..2 (-1 inherit, collapsed)
    if (ImGui::TreeNode("Sprite Graphics & Palettes")) {
      if (ImGui::BeginTable(
              "##LyraSpriteGfxTable", 2,
              ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
        ImGui::TableSetupColumn("Phase", ImGuiTableColumnFlags_WidthFixed,
                                gui::ScaledPx(132.0f));
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
        for (int s = 0; s < 3; ++s) {
          gui::IdScope state_scope(s);
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          ImGui::AlignTextToFramePadding();
          ImGui::Text("State %d Set", s);
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", tr("Sprite GFX set (-1 inherits parent)."));
          }
          ImGui::TableSetColumnIndex(1);
          ImGui::SetNextItemWidth(-FLT_MIN);
          int gfx_val = draft.sprite_graphics[s];
          if (ImGui::InputInt("##SprGfx", &gfx_val)) {
            draft.sprite_graphics[s] = std::clamp(gfx_val, -1, 255);
          }

          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          ImGui::AlignTextToFramePadding();
          ImGui::Text("State %d Palette", s);
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s",
                              tr("Sprite palette ID (-1 inherits parent)."));
          }
          ImGui::TableSetColumnIndex(1);
          ImGui::SetNextItemWidth(-FLT_MIN);
          int pal_val = draft.sprite_palettes[s];
          if (ImGui::InputInt("##SprPal", &pal_val)) {
            draft.sprite_palettes[s] = std::clamp(pal_val, -1, 255);
          }
        }
        ImGui::EndTable();
      }
      ImGui::TreePop();
    }

    // Exact label "Music and message" preserved for widget registration tests.
    const bool music_open = ImGui::TreeNode("Music and message");
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        absl::StrFormat("LyraMapProperties/%02X/tree:MusicMessage", map_id),
        "tree", ImGui::GetItemID());
    if (music_open) {
      if (ImGui::BeginTable(
              "##LyraMusicTable", 2,
              ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
        ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed,
                                gui::ScaledPx(132.0f));
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
        static constexpr const char* kLyraMusicLabels[4] = {
            "Start (Initial)", "Zelda Saved", "Master Sword",
            "Agahnim Defeated"};
        for (int i = 0; i < 4; ++i) {
          gui::IdScope music_scope(i);
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          ImGui::AlignTextToFramePadding();
          ImGui::TextUnformatted(tr(kLyraMusicLabels[i]));
          ImGui::TableSetColumnIndex(1);
          ImGui::SetNextItemWidth(-FLT_MIN);
          int value = draft.music[i];
          if (ImGui::InputInt("##Music", &value))
            draft.music[i] = std::clamp(value, 0, 255);
        }
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tr("Message ID"));
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              "%s", tr("Dialogue message ID shown on entry (4-digit hex)."));
        }
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-FLT_MIN);
        int value = draft.message_id;
        if (ImGui::InputScalar("##MessageID", ImGuiDataType_S32, &value,
                               nullptr, nullptr, "%04X",
                               ImGuiInputTextFlags_CharsHexadecimal))
          draft.message_id = std::clamp(value, 0, 65535);
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            absl::StrFormat("LyraMapProperties/%02X/input_scalar:MessageId",
                            map_id),
            "input_scalar", ImGui::GetItemID());
        ImGui::EndTable();
      }
      ImGui::TreePop();
    }

    // Keep Copy-from-Native visible (DefaultOpen) for overworld_ui_tests.cc
    // while aligning it cleanly into a compact 2-column row.
    if (ImGui::CollapsingHeader(tr("Copy from Native Map"),
                                ImGuiTreeNodeFlags_DefaultOpen)) {
      if (ImGui::BeginTable(
              "##LyraCopyTable", 2,
              ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
        ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed,
                                gui::ScaledPx(118.0f));
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tr("Source Map"));
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              "%s", tr("Native map ID ($00-$9F, hex) to copy sheets, palettes, "
                       "animation, and sprite sets from. Background colors, "
                       "overlays, and runtime graphics are not copied."));
        }
        ImGui::TableSetColumnIndex(1);
        int copy_source = copy_source_map_;
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputScalar("##NativeSourceMap", ImGuiDataType_S32,
                               &copy_source, nullptr, nullptr, "%02X",
                               ImGuiInputTextFlags_CharsHexadecimal)) {
          copy_source_map_ = std::clamp(copy_source, 0, 0x9F);
        }
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            "LyraMapProperties/input:NativeSourceMap", "input_scalar",
            ImGui::GetItemID());
        ImGui::EndTable();
      }
      if (const auto* source = overworld.overworld_map(copy_source_map_)) {
        ImGui::TextDisabled("Source $%02X · parent $%02X", copy_source_map_,
                            source->parent());
      }
      if (ImGui::Button(tr("Copy graphics settings"), ImVec2(-FLT_MIN, 0))) {
        auto copied =
            CopyNativeGraphicsSettings(overworld, copy_source_map_, draft);
        copy_failed_ = !copied.ok();
        if (copied.ok()) {
          draft = *std::move(copied);
          copy_message_ = absl::StrFormat(
              "Copied $%02X (area parent $%02X) into the $%02X draft",
              copy_source_map_,
              overworld.overworld_map(copy_source_map_)->parent(), map_id);
        } else {
          copy_message_ = copied.status().ToString();
        }
      }
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          "LyraMapProperties/button:CopyGraphics", "button",
          ImGui::GetItemID());
      if (copy_failed_) {
        ImGui::TextColored(gui::GetErrorColor(), "%s", copy_message_.c_str());
      } else if (!copy_message_.empty()) {
        ImGui::TextWrapped("%s", copy_message_.c_str());
      }
    }

    ImGui::Spacing();
    // Apply and Revert buttons
    if (ImGui::Button("Apply Properties")) {
      status_ = ApplyPropertyDraft(map_index, overworld, history);
      if (status_.ok()) {
        copy_message_.clear();
        copy_failed_ = false;
      }
    }
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "LyraMapProperties/button:Apply", "button", ImGui::GetItemID());
    ImGui::SameLine();
    if (ImGui::Button("Revert Properties")) {
      RevertPropertyDraft(map_index, &overworld);
      status_ = absl::OkStatus();
      copy_message_.clear();
      copy_failed_ = false;
    }
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "LyraMapProperties/button:Revert", "button", ImGui::GetItemID());

    {
      gui::TextWrapScope wrap_scope(0.0f);
      if (PropertyConflict(map_index, &overworld)) {
        ImGui::TextColored(
            gui::GetErrorColor(),
            "$%02X properties changed after these edits began (for example by "
            "Undo). Apply is refused; Revert Properties to load the current "
            "values, then edit again.",
            map_id);
      } else if (PropertyPending(map_index, &overworld)) {
        ImGui::TextColored(gui::GetWarningColor(),
                           "$%02X has unapplied property edits.", map_id);
      }
      std::vector<int> other_pending = PendingPropertyMaps(&overworld);
      std::erase(other_pending, map_id);
      if (!other_pending.empty()) {
        ImGui::TextWrapped(
            "Unapplied properties on %s. Visit each map and Apply or Revert "
            "before saving the project.",
            FormatMapIds(other_pending).c_str());
      }

      if (!status_.ok() && !PropertyConflict(map_index, &overworld)) {
        ImGui::TextColored(gui::GetErrorColor(), "%s",
                           status_.ToString().c_str());
      }
    }

    if (!document_) {
      return;
    }

    ImGui::Separator();

    // Entity section for Lyra maps
    ImGui::TextUnformatted("Entities");

    if (placement_kind_ != 0) {
      ImGui::TextColored(
          gui::GetWarningColor(),
          "Placement mode active (Click canvas to place, Esc to cancel)");
    }

    // Sprites
    if (ImGui::CollapsingHeader("Sprites", ImGuiTreeNodeFlags_DefaultOpen)) {
      DrawSpriteTypePicker("Sprite type", new_sprite_type_, sprite_filter_);
      if (ImGui::Button("Add sprite")) {
        core::LyraAuthoringState next_state = document_->authoring();
        const uint32_t new_id = AllocateSpriteId(next_state);
        next_state.maps[map_index].sprites.push_back({
            .id = new_id,
            .sprite_id = static_cast<uint8_t>(new_sprite_type_),
            .x = 16,
            .y = 16,
            .state = std::clamp(state, 0, 2),
        });
        (void)EditAuthoring(next_state, overworld, history);
      }
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          "LyraMapProperties/button:AddSprite", "button", ImGui::GetItemID());
      ImGui::SameLine();
      if (ImGui::Button("Place sprite on canvas")) {
        placement_kind_ = 1;
        placement_type_ = new_sprite_type_;
        placement_state_ = std::clamp(state, 0, 2);
      }

      const auto& sprites = document_->authoring().maps[map_index].sprites;
      for (size_t i = 0; i < sprites.size(); ++i) {
        const auto& s = sprites[i];
        gui::IdScope sprite_scope(static_cast<int>(s.id + 0x100000));
        std::string header_label =
            absl::StrFormat("Sprite #%u (ID: %u, State: %d) - %s", i, s.id,
                            s.state, SpriteTypeLabel(s.sprite_id));
        if (ImGui::CollapsingHeader((header_label + "###entity").c_str())) {
          core::LyraAuthoringState next_state = document_->authoring();
          auto& target = next_state.maps[map_index].sprites[i];
          bool changed = false;

          int spr_x = target.x;
          if (ImGui::SliderInt("X", &spr_x, 0, 31)) {
            target.x = spr_x;
            changed = true;
          }
          int spr_y = target.y;
          if (ImGui::SliderInt("Y", &spr_y, 0, 31)) {
            target.y = spr_y;
            changed = true;
          }
          int spr_type = target.sprite_id;
          if (ImGui::InputScalar("Sprite ID", ImGuiDataType_S32, &spr_type,
                                 nullptr, nullptr, "%02X",
                                 ImGuiInputTextFlags_CharsHexadecimal)) {
            target.sprite_id =
                static_cast<uint8_t>(std::clamp(spr_type, 0, 255));
            changed = true;
          }
          int picked_type = target.sprite_id;
          if (DrawSpriteTypePicker("Sprite type", picked_type,
                                   sprite_filter_)) {
            target.sprite_id = static_cast<uint8_t>(picked_type);
            changed = true;
          }
          int spr_st = target.state;
          if (ImGui::SliderInt("State", &spr_st, 0, 2)) {
            target.state = spr_st;
            changed = true;
          }

          if (ImGui::Button("Remove")) {
            next_state.maps[map_index].sprites.erase(
                next_state.maps[map_index].sprites.begin() + i);
            (void)EditAuthoring(next_state, overworld, history);
            break;
          }

          if (changed) {
            (void)EditAuthoring(next_state, overworld, history);
            break;
          }
        }
      }
    }

    // Doors / Entrances
    if (ImGui::CollapsingHeader("Doors / Entrances",
                                ImGuiTreeNodeFlags_DefaultOpen)) {
      if (ImGui::Button("Add entrance")) {
        core::LyraAuthoringState next_state = document_->authoring();
        const uint32_t new_id = AllocateDoorId(next_state);
        next_state.maps[map_index].doors.push_back({
            .id = new_id,
            .x = 16,
            .y = 16,
            .entrance_id = std::nullopt,
        });
        (void)EditAuthoring(next_state, overworld, history);
      }
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          "LyraMapProperties/button:AddEntrance", "button", ImGui::GetItemID());
      ImGui::SameLine();
      if (ImGui::Button("Place entrance on canvas")) {
        placement_kind_ = 2;
        placement_type_ = 0;
      }

      const auto& doors = document_->authoring().maps[map_index].doors;
      for (size_t i = 0; i < doors.size(); ++i) {
        const auto& d = doors[i];
        gui::IdScope door_scope(static_cast<int>(d.id + 0x200000));
        std::string header_label =
            absl::StrFormat("Entrance #%u (ID: %u)", i, d.id);
        if (ImGui::CollapsingHeader((header_label + "###entity").c_str())) {
          core::LyraAuthoringState next_state = document_->authoring();
          auto& target = next_state.maps[map_index].doors[i];
          bool changed = false;

          int door_x = target.x;
          if (ImGui::SliderInt("X", &door_x, 0, 31)) {
            target.x = door_x;
            changed = true;
          }
          int door_y = target.y;
          if (ImGui::SliderInt("Y", &door_y, 0, 31)) {
            target.y = door_y;
            changed = true;
          }
          int ent_id = target.entrance_id.value_or(-1);
          if (ImGui::InputInt("Entrance ID (-1 unassigned)", &ent_id)) {
            if (ent_id < 0) {
              target.entrance_id = std::nullopt;
            } else {
              target.entrance_id = std::min(ent_id, 0xFE);
            }
            changed = true;
          }

          if (ImGui::Button("Remove")) {
            next_state.maps[map_index].doors.erase(
                next_state.maps[map_index].doors.begin() + i);
            (void)EditAuthoring(next_state, overworld, history);
            break;
          }

          if (changed) {
            (void)EditAuthoring(next_state, overworld, history);
            break;
          }
        }
      }
    }

    // Exits
    if (ImGui::CollapsingHeader("Exits", ImGuiTreeNodeFlags_DefaultOpen)) {
      if (ImGui::Button("Add exit")) {
        core::LyraAuthoringState next_state = document_->authoring();
        const uint32_t new_id = AllocateExitId(next_state);
        next_state.maps[map_index].exits.push_back({
            .id = new_id,
            .room_id = 0,
            .x = 16,
            .y = 16,
            .exit_row = std::nullopt,
        });
        (void)EditAuthoring(next_state, overworld, history);
      }
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          "LyraMapProperties/button:AddExit", "button", ImGui::GetItemID());
      ImGui::SameLine();
      if (ImGui::Button("Place exit on canvas")) {
        placement_kind_ = 3;
        placement_type_ = 0;
      }

      const auto& exits = document_->authoring().maps[map_index].exits;
      for (size_t i = 0; i < exits.size(); ++i) {
        const auto& e = exits[i];
        gui::IdScope exit_scope(static_cast<int>(e.id + 0x300000));
        std::string header_label =
            absl::StrFormat("Exit #%u (ID: %u)", i, e.id);
        if (ImGui::CollapsingHeader((header_label + "###entity").c_str())) {
          core::LyraAuthoringState next_state = document_->authoring();
          auto& target = next_state.maps[map_index].exits[i];
          bool changed = false;

          int exit_x = target.x;
          if (ImGui::SliderInt("X", &exit_x, 0, 31)) {
            target.x = exit_x;
            changed = true;
          }
          int exit_y = target.y;
          if (ImGui::SliderInt("Y", &exit_y, 0, 31)) {
            target.y = exit_y;
            changed = true;
          }
          int room_id = target.room_id;
          if (ImGui::InputScalar("Room ID", ImGuiDataType_S32, &room_id,
                                 nullptr, nullptr, "%03X",
                                 ImGuiInputTextFlags_CharsHexadecimal)) {
            target.room_id = std::clamp(room_id, 0, 0x127);
            changed = true;
          }
          int row_val = target.exit_row.value_or(-1);
          if (ImGui::InputInt("Exit row (-1 unassigned)", &row_val)) {
            if (row_val < 0) {
              target.exit_row = std::nullopt;
            } else {
              target.exit_row = std::min(row_val, 78);
            }
            changed = true;
          }

          if (ImGui::Button("Remove")) {
            next_state.maps[map_index].exits.erase(
                next_state.maps[map_index].exits.begin() + i);
            (void)EditAuthoring(next_state, overworld, history);
            break;
          }

          if (changed) {
            (void)EditAuthoring(next_state, overworld, history);
            break;
          }
        }
      }
    }
  }

  // Flight points section for ANY map 0..BF when document is loaded
  if (ImGui::CollapsingHeader("Flight Points",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    gui::IdScope flight_section_scope("FlightPointsSection");

    if (ImGui::Button("Add flight point")) {
      core::LyraAuthoringState next_state = document_->authoring();
      const uint32_t new_id = AllocateFlightPointId(next_state);
      next_state.flight_points.push_back({
          .id = new_id,
          .map_id = std::clamp(map_id, 0, 0xBF),
          .x = 16,
          .y = 16,
          .name = "Flight point",
          .runtime_slot = std::nullopt,
      });
      (void)EditAuthoring(next_state, overworld, history);
    }
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "LyraMapProperties/button:AddFlight", "button", ImGui::GetItemID());
    ImGui::SameLine();
    if (ImGui::Button("Place flight point on canvas")) {
      placement_kind_ = 4;
      placement_type_ = 0;
    }

    const auto& flight_points = document_->authoring().flight_points;
    for (size_t i = 0; i < flight_points.size(); ++i) {
      const auto& f = flight_points[i];
      if (f.map_id != map_id) {
        continue;
      }
      gui::IdScope flight_scope(static_cast<int>(f.id + 0x400000));
      std::string header_label =
          absl::StrFormat("Flight Point #%u (%s)", i, f.name.c_str());
      if (ImGui::CollapsingHeader((header_label + "###entity").c_str())) {
        core::LyraAuthoringState next_state = document_->authoring();
        auto& target = next_state.flight_points[i];
        bool changed = false;

        ImGui::Text("ID: %u (read-only)", target.id);

        char name_buf[81] = {0};
        std::snprintf(name_buf, sizeof(name_buf), "%s", target.name.c_str());
        if (ImGui::InputText("Name", name_buf, sizeof(name_buf))) {
          target.name = name_buf;
          changed = true;
        }

        int f_map = target.map_id;
        if (ImGui::InputScalar("Map ID", ImGuiDataType_S32, &f_map, nullptr,
                               nullptr, "%02X",
                               ImGuiInputTextFlags_CharsHexadecimal)) {
          target.map_id = std::clamp(f_map, 0, 0xBF);
          changed = true;
        }

        int f_x = target.x;
        if (ImGui::SliderInt("X", &f_x, 0, 31)) {
          target.x = f_x;
          changed = true;
        }

        int f_y = target.y;
        if (ImGui::SliderInt("Y", &f_y, 0, 31)) {
          target.y = f_y;
          changed = true;
        }

        if (ImGui::Button("Remove")) {
          next_state.flight_points.erase(next_state.flight_points.begin() + i);
          (void)EditAuthoring(next_state, overworld, history);
          break;
        }

        if (changed) {
          (void)EditAuthoring(next_state, overworld, history);
          break;
        }
      }
    }
  }

  DrawEdgeConnections(map_id, overworld, history);
  if (!status_.ok())
    ImGui::TextWrapped("%s", status_.ToString().c_str());
}

void LyraTerrainCanvas::DrawEdgeConnections(int map_id,
                                            zelda3::Overworld& overworld,
                                            UndoManager& history) {
  const auto& connections = document_->authoring().edge_connections;
  const auto connected = [&](int other) {
    return std::any_of(connections.begin(), connections.end(),
                       [&](const core::LyraEdgeConnection& c) {
                         return c.map_a == std::min(map_id, other) &&
                                c.map_b == std::max(map_id, other);
                       });
  };
  bool has_neighbor = false;
  std::vector<int> open_neighbors;
  for (const int delta : {-Document::kColumns, Document::kColumns, -1, 1}) {
    const int other = map_id + delta;
    if (!core::LyraEdgeMapsAdjacent(map_id, other))
      continue;
    has_neighbor = true;
    if (!connected(other))
      open_neighbors.push_back(other);
  }
  if (!has_neighbor ||
      !ImGui::CollapsingHeader("Connections", ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }

  gui::IdScope connections_scope("EdgeConnectionsSection");
  gui::TextWrapScope wrap_scope(0.0f);
  ImGui::TextColored(gui::GetWarningColor(),
                     "Saved with project; does not open the route in the game");
  ImGui::TextDisabled("Tile16 positions 0–31 along the edge");

  const bool full = connections.size() >= Document::kMaxEdgeConnections;
  const char* preview = full                     ? "Connection limit reached"
                        : open_neighbors.empty() ? "All neighbors drafted"
                                                 : "Choose neighbor";
  ImGui::TextUnformatted("Add connection");
  {
    gui::DisabledScope add_disabled(full || open_neighbors.empty());
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##AddConnection", preview)) {
      for (const int other : open_neighbors) {
        gui::IdScope neighbor_scope(other);
        const std::string option = absl::StrFormat(
            "%s edge: %s", FacingEdge(map_id, other), NamedMap(other));
        if (ImGui::Selectable(option.c_str())) {
          core::LyraAuthoringState next_state = document_->authoring();
          next_state.edge_connections.push_back({
              .id = AllocateEdgeConnectionId(next_state),
              .map_a = std::min(map_id, other),
              .map_b = std::max(map_id, other),
              .passage = std::nullopt,
          });
          (void)EditAuthoring(next_state, overworld, history);
        }
      }
      ImGui::EndCombo();
    }
  }
  gui::WidgetIdRegistry::Instance().RegisterWidget(
      "LyraMapProperties/combo:AddConnection", "combo",
      ImGui::GetID("##AddConnection"));

  bool any = false;
  for (size_t i = 0; i < connections.size(); ++i) {
    const auto& connection = connections[i];
    if (connection.map_a != map_id && connection.map_b != map_id)
      continue;
    any = true;
    gui::IdScope conn_scope(static_cast<int>(connection.id));
    ImGui::Separator();
    ImGui::Text("$%02X %s ↔ $%02X %s", connection.map_a,
                FacingEdge(connection.map_a, connection.map_b),
                connection.map_b,
                FacingEdge(connection.map_b, connection.map_a));
    for (const int id : {connection.map_a, connection.map_b}) {
      if (const std::string name = MapName(id); !name.empty())
        ImGui::TextDisabled("$%02X: %s", id, name.c_str());
    }

    core::LyraEdgeConnection edited = connection;
    bool assigned = edited.passage.has_value();
    if (ImGui::Checkbox("Assign passage", &assigned)) {
      edited.passage = assigned ? std::optional<core::LyraEdgePassage>(
                                      core::LyraEdgePassage{0, 0})
                                : std::nullopt;
    }
    if (!edited.passage) {
      ImGui::TextUnformatted("Passage: unassigned (no opening drafted)");
    } else {
      auto& passage = *edited.passage;
      ImGui::Text("Passage: tiles %d–%d", passage.first_tile,
                  passage.last_tile);
      ImGui::TextDisabled(
          "%s; first and last included",
          connection.map_b - connection.map_a == Document::kColumns
              ? "Columns (left to right)"
              : "Rows (top to bottom)");
      {
        gui::ItemWidthScope width_scope(ImGui::GetFontSize() * 7.0f);
        DrawEdgeTilePicker("First tile", passage.first_tile, 0,
                           Document::kMapSize - 1);
        passage.last_tile = std::max(passage.first_tile, passage.last_tile);
        DrawEdgeTilePicker("Last tile", passage.last_tile, 0,
                           Document::kMapSize - 1);
        passage.first_tile = std::min(passage.first_tile, passage.last_tile);
      }
    }
    if (edited != connection) {
      core::LyraAuthoringState next_state = document_->authoring();
      next_state.edge_connections[i] = std::move(edited);
      (void)EditAuthoring(next_state, overworld, history);
      break;
    }

    if (ImGui::Button("Remove connection")) {
      core::LyraAuthoringState next_state = document_->authoring();
      next_state.edge_connections.erase(next_state.edge_connections.begin() +
                                        i);
      (void)EditAuthoring(next_state, overworld, history);
      break;
    }
  }
  if (!any)
    ImGui::TextDisabled("No connections drafted for $%02X.", map_id);
}

void LyraTerrainCanvas::DrawEntities(const gui::CanvasRuntime& canvas,
                                     int world, int state,
                                     const OverworldCanvasLayout& layout,
                                     OverworldEntityVisibility visibility) {
  if (!document_ || !canvas.draw_list || !std::isfinite(canvas.scale) ||
      canvas.scale <= 0 || !visibility.AnyEnabled()) {
    return;
  }

  ImDrawList* draw = canvas.draw_list;
  const float scale = canvas.scale;
  const ImVec2 origin = canvas.canvas_p0;
  const ImVec2 scroll = canvas.scrolling;

  auto ToScreen = [&](int map_id, int x, int y) -> ImVec2 {
    const ImVec2 map_origin = layout.MapOrigin(map_id);
    const float canvas_x = map_origin.x + x * 16;
    const float canvas_y = map_origin.y + y * 16;
    return ImVec2(origin.x + scroll.x + canvas_x * scale,
                  origin.y + scroll.y + canvas_y * scale);
  };

  const float marker_size = 16.0f * scale;
  const bool draw_labels = visibility.labels && ShouldRenderEntityLabels(scale);
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 exit_fill = ImGui::GetColorU32(
      static_cast<ImVec4>(theme.warning.WithAlpha(180.0f / 255.0f)));
  const ImU32 entrance_fill = ImGui::GetColorU32(
      static_cast<ImVec4>(theme.success.WithAlpha(180.0f / 255.0f)));
  const ImU32 flight_fill = ImGui::GetColorU32(
      static_cast<ImVec4>(theme.info.WithAlpha(180.0f / 255.0f)));
  const ImU32 marker_border = ImGui::GetColorU32(
      static_cast<ImVec4>(theme.text_primary.WithAlpha(220.0f / 255.0f)));
  const gui::Color& dark_ink_source =
      (theme.background.red + theme.background.green + theme.background.blue) <=
              (theme.text_primary.red + theme.text_primary.green +
               theme.text_primary.blue)
          ? theme.background
          : theme.text_primary;
  const ImU32 dark_label =
      ImGui::GetColorU32(static_cast<ImVec4>(dark_ink_source));
  const ImU32 light_label =
      ImGui::GetColorU32(static_cast<ImVec4>(theme.text_primary));

  // Draw project map entities (sprites, doors, exits)
  for (int map_idx = 0; map_idx < Document::kMapCount; ++map_idx) {
    const int map_id = Document::kFirstMap + map_idx;
    if (layout.IsSingleWorld() &&
        OverworldCanvasLayout::WorldForMap(map_id) != world) {
      continue;
    }
    const auto& map_auth = document_->authoring().maps[map_idx];

    // Exits (Distinct color: yellow / orange-yellow)
    if (visibility.exits) {
      for (const auto& exit : map_auth.exits) {
        const ImVec2 p_min = ToScreen(map_id, exit.x, exit.y);
        const ImVec2 p_max(p_min.x + marker_size, p_min.y + marker_size);
        draw->AddRectFilled(p_min, p_max, exit_fill);
        draw->AddRect(p_min, p_max, marker_border);
        if (draw_labels) {
          draw->AddText(ImVec2(p_min.x + 2, p_min.y + 2), dark_label, "exit");
        }
      }
    }

    // Doors / Entrances (Distinct color: green)
    if (visibility.entrances) {
      for (const auto& door : map_auth.doors) {
        const ImVec2 p_min = ToScreen(map_id, door.x, door.y);
        const ImVec2 p_max(p_min.x + marker_size, p_min.y + marker_size);
        draw->AddRectFilled(p_min, p_max, entrance_fill);
        draw->AddRect(p_min, p_max, marker_border);
        if (draw_labels) {
          draw->AddText(ImVec2(p_min.x + 2, p_min.y + 2), dark_label,
                        "entrance");
        }
      }
    }

    // Sprites matching current state (Distinct color: red / magenta)
    if (visibility.sprites) {
      for (const auto& sprite : map_auth.sprites) {
        if (sprite.state != state) {
          continue;
        }
        DrawSpritePreview(canvas, map_id, sprite, layout);
        const ImVec2 p_min = ToScreen(map_id, sprite.x, sprite.y);
        const ImVec2 p_max(p_min.x + marker_size, p_min.y + marker_size);

        draw->AddRect(p_min, p_max, marker_border);
        if (draw_labels) {
          draw->AddText(ImVec2(p_min.x + 2, p_min.y + 2), light_label, "S");
        }
      }
    }
  }

  // Flight points matching world in Single mode, or all worlds in Unified.
  if (visibility.warps) {
    for (const auto& flight : document_->authoring().flight_points) {
      if (layout.IsSingleWorld() &&
          OverworldCanvasLayout::WorldForMap(flight.map_id) != world) {
        continue;
      }
      const ImVec2 p_min = ToScreen(flight.map_id, flight.x, flight.y);
      const ImVec2 p_max(p_min.x + marker_size, p_min.y + marker_size);
      draw->AddRectFilled(p_min, p_max, flight_fill);
      draw->AddRect(p_min, p_max, marker_border);
      if (draw_labels) {
        draw->AddText(ImVec2(p_min.x + 2, p_min.y + 2), dark_label, "flight");
      }
    }
  }
}

void LyraTerrainCanvas::HandleEntityInput(
    const gui::CanvasRuntime& canvas, int world, zelda3::Overworld& overworld,
    UndoManager& history, const OverworldCanvasLayout& layout,
    OverworldEntityVisibility visibility) {
  if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    placement_kind_ = 0;
  }
  CancelHiddenEntityPlacement(visibility);

  if (placement_kind_ == 0 || !canvas.hovered || !document_) {
    return;
  }

  if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    return;
  }

  if (!std::isfinite(canvas.scale) || canvas.scale <= 0) {
    return;
  }

  const ImVec2 mouse_pos = ImGui::GetIO().MousePos;
  const float canvas_x_px =
      (mouse_pos.x - canvas.canvas_p0.x - canvas.scrolling.x) / canvas.scale;
  const float canvas_y_px =
      (mouse_pos.y - canvas.canvas_p0.y - canvas.scrolling.y) / canvas.scale;

  if (!std::isfinite(canvas_x_px) || !std::isfinite(canvas_y_px)) {
    return;
  }

  const ImVec2 canvas_point(canvas_x_px, canvas_y_px);
  const auto target_map =
      layout.MapAt(canvas_point, world, zelda3::kExpandedMapCount);
  const auto world_point = layout.WorldLocalFromCanvas(canvas_point, world);
  if (!target_map || !world_point) {
    return;
  }

  const int tile_x =
      static_cast<int>(std::floor(world_point->local_position.x / 16.0f));
  const int tile_y =
      static_cast<int>(std::floor(world_point->local_position.y / 16.0f));
  if (tile_x < 0 || tile_x > 255 || tile_y < 0 || tile_y > 255) {
    return;
  }

  const int explicit_map_id = *target_map;
  const int local_x = tile_x % 32;
  const int local_y = tile_y % 32;

  core::LyraAuthoringState next_state = document_->authoring();

  if (placement_kind_ == 4) {
    // Flight point (allowed on any map 0..BF)
    if (explicit_map_id >= 0 && explicit_map_id <= 0xBF) {
      const uint32_t new_id = AllocateFlightPointId(next_state);
      next_state.flight_points.push_back({
          .id = new_id,
          .map_id = explicit_map_id,
          .x = local_x,
          .y = local_y,
          .name = "Flight point",
          .runtime_slot = std::nullopt,
      });
      absl::Status edit_status = EditAuthoring(next_state, overworld, history);
      if (edit_status.ok()) {
        placement_kind_ = 0;
      }
    }
    return;
  }

  // Sprites, doors, exits: only maps A0..BF
  if (explicit_map_id < Document::kFirstMap ||
      explicit_map_id >= Document::kFirstMap + Document::kMapCount) {
    return;
  }

  const int map_index = explicit_map_id - Document::kFirstMap;

  if (placement_kind_ == 1) {
    // Sprite
    const uint32_t new_id = AllocateSpriteId(next_state);
    next_state.maps[map_index].sprites.push_back({
        .id = new_id,
        .sprite_id = static_cast<uint8_t>(placement_type_),
        .x = local_x,
        .y = local_y,
        .state = std::clamp(placement_state_, 0, 2),
    });
    absl::Status edit_status = EditAuthoring(next_state, overworld, history);
    if (edit_status.ok()) {
      placement_kind_ = 0;
    }
  } else if (placement_kind_ == 2) {
    // Door / Entrance
    const uint32_t new_id = AllocateDoorId(next_state);
    next_state.maps[map_index].doors.push_back({
        .id = new_id,
        .x = local_x,
        .y = local_y,
        .entrance_id = std::nullopt,
    });
    absl::Status edit_status = EditAuthoring(next_state, overworld, history);
    if (edit_status.ok()) {
      placement_kind_ = 0;
    }
  } else if (placement_kind_ == 3) {
    // Exit
    const uint32_t new_id = AllocateExitId(next_state);
    next_state.maps[map_index].exits.push_back({
        .id = new_id,
        .room_id = 0,
        .x = local_x,
        .y = local_y,
        .exit_row = std::nullopt,
    });
    absl::Status edit_status = EditAuthoring(next_state, overworld, history);
    if (edit_status.ok()) {
      placement_kind_ = 0;
    }
  }
}

}  // namespace yaze::editor
