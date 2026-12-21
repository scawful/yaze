#include "app/editor/overworld/entity/overworld_door_inspector.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/core/undo_manager.h"
#include "app/editor/overworld/entity/entity_mutation_service.h"
#include "app/editor/overworld/entity/exit_door_draw.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/overworld_undo_actions.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/i18n/tr.h"
#include "zelda3/overworld/tile16_reuse_analyzer.h"

namespace yaze {
namespace editor {
namespace {

ImU32 SnesBgr555ToImU32(uint16_t bgr555) {
  const float r = static_cast<float>(bgr555 & 0x1F) / 31.0f;
  const float g = static_cast<float>((bgr555 >> 5) & 0x1F) / 31.0f;
  const float b = static_cast<float>((bgr555 >> 10) & 0x1F) / 31.0f;
  return ImColor(r, g, b, 1.0f);
}

absl::Status ApplyTile16BankEdit(OverworldEditor& editor, uint16_t tile16_id,
                                 const gfx::Tile16& after,
                                 const std::string& description) {
  auto* tiles = editor.overworld().mutable_tiles16();
  if (!tiles || tile16_id >= tiles->size()) {
    return absl::OutOfRangeError("Tile16 ID out of loaded bank range");
  }
  const gfx::Tile16 before = (*tiles)[tile16_id];
  auto restore = [&editor,
                  tile16_id](const gfx::Tile16& value) -> absl::Status {
    auto* live_tiles = editor.overworld().mutable_tiles16();
    if (!live_tiles || tile16_id >= live_tiles->size()) {
      return absl::FailedPreconditionError("Tile16 bank is no longer loaded");
    }
    (*live_tiles)[tile16_id] = value;
    editor.overworld().InvalidateMapCache(-1);
    editor.InvalidateGraphicsCache(-1);
    if (Rom* rom = editor.rom()) {
      rom->set_dirty(true);
    }
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(restore(after));
  if (auto* mutator = editor.entity_mutation_service();
      mutator && mutator->history()) {
    mutator->history()->Push(
        std::make_unique<OverworldRecordEditAction<gfx::Tile16>>(
            before, after, std::move(restore), description));
  }
  return absl::OkStatus();
}

}  // namespace

void OverworldDoorInspector::SyncRomState(OverworldEditor& editor) {
  const Rom* rom = editor.rom();
  const uint8_t* rom_data = rom ? rom->data() : nullptr;
  const std::string filename = rom ? rom->filename() : "";
  if (rom != inspected_rom_ || rom_data != inspected_rom_data_ ||
      filename != inspected_filename_) {
    inspected_rom_ = rom;
    inspected_rom_data_ = rom_data;
    inspected_filename_ = filename;
    catalog_.reset();
    trigger_scan_.reset();
    last_scanned_map_id_ = -1;
    edit_snapshot_.reset();
    animation_playing_ = false;
    catalog_status_ = absl::OkStatus();
    if (rom && rom->is_loaded()) {
      auto loaded = zelda3::LoadOverworldDoorCatalog(rom);
      if (loaded.ok()) {
        catalog_ = *loaded;
      } else {
        catalog_status_ = loaded.status();
      }
    }
  }
}

void OverworldDoorInspector::RefreshTriggerScan(OverworldEditor& editor) {
  if (!catalog_ || !editor.overworld().is_loaded()) {
    trigger_scan_.reset();
    return;
  }
  last_scanned_map_id_ = editor.current_map_id();
  trigger_scan_ = zelda3::ScanAreaDoorTriggerTiles(
      editor.overworld(), last_scanned_map_id_, catalog_->valid_door_types,
      /*include_unplaced_tile16_defs=*/!placed_triggers_only_);
}

void OverworldDoorInspector::Draw(OverworldEditor& editor) {
  SyncRomState(editor);

  if (!ImGui::CollapsingHeader(ICON_MD_DOOR_FRONT " Door Triggers & Animations",
                               ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }

  if (!editor.rom() || !editor.rom()->is_loaded()) {
    ImGui::TextDisabled(tr("Load a ROM to inspect door tables."));
    return;
  }
  if (!catalog_) {
    ImGui::TextDisabled("%s", catalog_status_.message().empty()
                                  ? "Door tables unavailable"
                                  : catalog_status_.ToString().c_str());
    return;
  }

  if (last_scanned_map_id_ != editor.current_map_id() &&
      editor.overworld().is_loaded()) {
    RefreshTriggerScan(editor);
  }

  if (ImGui::BeginTabBar("##OverworldDoorInspectorTabs")) {
    if (ImGui::BeginTabItem(tr("Triggers"))) {
      DrawTriggerScannerTab(editor);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(tr("Animations"))) {
      DrawAnimationEditorTab(editor);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(tr("ValidDoorTypes"))) {
      DrawValidDoorTypesTab(editor);
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
}

void OverworldDoorInspector::DrawTriggerScannerTab(OverworldEditor& editor) {
  if (ImGui::Button(ICON_MD_SEARCH " Scan Area")) {
    RefreshTriggerScan(editor);
  }
  ImGui::SameLine();
  if (ImGui::Checkbox(tr("Placed Only"), &placed_triggers_only_)) {
    RefreshTriggerScan(editor);
  }

  if (!trigger_scan_) {
    ImGui::TextDisabled(tr("Overworld maps not loaded."));
    return;
  }

  ImGui::TextDisabled("Area $%02X (%zu screen(s), %zu matching Tile16s)",
                      trigger_scan_->parent_map_id,
                      trigger_scan_->area_screen_ids.size(),
                      trigger_scan_->matches.size());

  if (trigger_scan_->matches.empty()) {
    ImGui::TextDisabled(tr("No door trigger Tile16 matches found."));
    return;
  }

  const float table_height = std::min(
      ImGui::GetFontSize() * 14.0f,
      ImGui::GetFontSize() *
          (2.5f + 2.0f * static_cast<float>(trigger_scan_->matches.size())));
  if (ImGui::BeginTable("##DoorTriggerMatches", 4,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_SizingStretchProp,
                        ImVec2(0.0f, table_height))) {
    ImGui::TableSetupColumn("Tile16", ImGuiTableColumnFlags_WidthFixed,
                            ImGui::GetFontSize() * 4.5f);
    ImGui::TableSetupColumn("Bottom Chars", ImGuiTableColumnFlags_WidthFixed,
                            ImGui::GetFontSize() * 7.0f);
    ImGui::TableSetupColumn("Rule");
    ImGui::TableSetupColumn("Map Cells");
    ImGui::TableHeadersRow();

    for (size_t i = 0; i < trigger_scan_->matches.size(); ++i) {
      const auto& m = trigger_scan_->matches[i];
      gui::IdScope row_scope(static_cast<int>(i));
      ImGui::TableNextRow();

      ImGui::TableNextColumn();
      if (ImGui::Button(absl::StrFormat("$%03X##pick", m.tile16_id).c_str())) {
        editor.RequestTile16Selection(m.tile16_id);
      }

      ImGui::TableNextColumn();
      ImGui::Text("$%03X / $%03X",
                  m.bottom_left_word & zelda3::kDoorTriggerBottomMask,
                  m.bottom_right_word & zelda3::kDoorTriggerBottomMask);

      ImGui::TableNextColumn();
      ImGui::TextWrapped("%s", m.match_rule.c_str());

      ImGui::TableNextColumn();
      if (m.placements.empty()) {
        ImGui::TextDisabled("Unplaced");
      } else {
        const size_t show_count = std::min<size_t>(m.placements.size(), 6);
        for (size_t p_idx = 0; p_idx < show_count; ++p_idx) {
          const auto& p = m.placements[p_idx];
          if (p_idx > 0 && (p_idx % 2) != 0) {
            ImGui::SameLine();
          }
          gui::IdScope cell_scope(static_cast<int>(p_idx));
          if (ImGui::Button(absl::StrFormat("S%02X(%d,%d)", p.screen_id,
                                            p.local_x, p.local_y)
                                .c_str())) {
            editor.LocateOverworldTile(p.screen_id, p.world_x, p.world_y);
          }
        }
        if (m.placements.size() > show_count) {
          ImGui::TextDisabled("+%zu more", m.placements.size() - show_count);
        }
      }
    }
    ImGui::EndTable();
  }
}

uint8_t OverworldDoorInspector::DrawTile16GridPreview(
    OverworldEditor& editor, const uint16_t* tile16_ids, int count, bool is_2x1,
    const zelda3::ExitDoorOverlayGeometry* door) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const int cols = 2;
  const int rows = is_2x1 ? 1 : 2;
  constexpr float kPixelScale = 3.0f;
  constexpr float kTilePx = 16.0f * kPixelScale;  // 48px
  const ImVec2 canvas_size(cols * kTilePx, rows * kTilePx);
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##DoorAnimPreview", canvas_size);

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const ImU32 border_u32 =
      ImGui::ColorConvertFloat4ToU32(static_cast<ImVec4>(theme.border));
  const ImU32 bg_u32 =
      ImGui::ColorConvertFloat4ToU32(static_cast<ImVec4>(theme.surface));
  const ImU32 text_u32 =
      ImGui::ColorConvertFloat4ToU32(static_cast<ImVec4>(theme.text_primary));
  draw_list->AddRectFilled(
      origin, ImVec2(origin.x + canvas_size.x, origin.y + canvas_size.y),
      bg_u32);

  uint8_t available = 0;

  for (int q = 0; q < count; ++q) {
    const int gx = q % 2;
    const int gy = q / 2;
    const ImVec2 cell_min(origin.x + static_cast<float>(gx) * kTilePx,
                          origin.y + static_cast<float>(gy) * kTilePx);
    const ImVec2 cell_max(cell_min.x + kTilePx, cell_min.y + kTilePx);
    const uint16_t tid = tile16_ids[q];

    const int page = door ? DoorArtPage(*door, q) : editor.current_map_id();
    if (const auto result = DoorArtPixels(editor.overworld(), page, tid)) {
      available |= 1u << q;
      const auto& pixels = *result;
      for (int py = 0; py < 16; ++py) {
        int px = 0;
        while (px < 16) {
          const uint16_t c = pixels[static_cast<size_t>(py * 16 + px)];
          int run = 1;
          while (px + run < 16 &&
                 pixels[static_cast<size_t>(py * 16 + px + run)] == c) {
            ++run;
          }
          draw_list->AddRectFilled(
              ImVec2(cell_min.x + static_cast<float>(px) * kPixelScale,
                     cell_min.y + static_cast<float>(py) * kPixelScale),
              ImVec2(cell_min.x + static_cast<float>(px + run) * kPixelScale,
                     cell_min.y + static_cast<float>(py + 1) * kPixelScale),
              SnesBgr555ToImU32(c));
          px += run;
        }
      }
    } else {
      draw_list->AddText(ImVec2(cell_min.x + 6.0f, cell_min.y + 16.0f),
                         text_u32,
                         door ? "N/A" : absl::StrFormat("$%04X", tid).c_str());
    }
    draw_list->AddRect(cell_min, cell_max, border_u32);
  }
  return available;
}

void OverworldDoorInspector::DrawDoorComparison(
    OverworldEditor& editor, const zelda3::ExitDoorOverlayGeometry& door) {
  using Style = zelda3::ExitDoorOverlayStyle;
  const auto style = door.style;
  if (!door.has_door())
    return;
  const int cells = door.height_px == 32 ? 4 : 2;
  const auto& grid = editor.overworld().GetMapTiles(door.parent_map_id / 64);
  std::array<uint16_t, 4> ground{};
  for (int i = 0; i < cells; ++i) {
    const int tile = DoorGroundTile(grid, door.world_x / 16 + i % 2,
                                    door.world_y / 16 + i / 2);
    if (DoorArtPage(door, i) < 0 || tile < 0 ||
        tile >= editor.EditableTile16Count()) {
      ImGui::TextDisabled("Ground outside this tile bank");
      return;
    }
    ground[i] = static_cast<uint16_t>(tile);
  }
  const auto draw = [&](const char* id, const char* title,
                        const uint16_t* tiles) {
    ImGui::PushID(id);
    ImGui::BeginGroup();
    ImGui::TextUnformatted(tr(title));
    const auto available =
        DrawTile16GridPreview(editor, tiles, cells, cells == 2, &door);
    if (ImGui::IsItemHovered()) {
      const auto start = ImGui::GetItemRectMin();
      const auto end = ImGui::GetItemRectMax();
      const auto p = ImGui::GetMousePos();
      const int cell = (p.x >= (start.x + end.x) * 0.5f ? 1 : 0) +
                       (cells == 4 && p.y >= (start.y + end.y) * 0.5f ? 2 : 0);
      const int tile = tiles[cell];
      const int page = DoorArtPage(door, cell);
      const int active = editor.current_map_id();
      const bool local = editor.overworld().HasPageTile16Override(page, tile);
      if (tile >= editor.EditableTile16Count()) {
        ImGui::SetTooltip("Tile16 $%03X is outside this bank.", tile);
      } else if (!(available & (1u << cell))) {
        ImGui::SetTooltip("Artwork unavailable on page $%02X for Tile16 $%03X.",
                          page, tile);
      } else if (active != page &&
                 (local ||
                  editor.overworld().HasPageTile16Override(active, tile))) {
        ImGui::SetTooltip("Open page $%02X to pick Tile16 $%03X.", page, tile);
      } else {
        ImGui::SetTooltip("Pick %s Tile16 $%03X on page $%02X",
                          local ? "local" : "shared", tile, page);
        if (ImGui::IsItemClicked())
          editor.RequestTile16Selection(tile);
      }
    }
    ImGui::EndGroup();
    ImGui::PopID();
  };
  const float width = ImGui::GetContentRegionAvail().x;
  draw("ExitGround", "Ground", ground.data());
  SyncRomState(editor);
  if (!catalog_) {
    ImGui::TextDisabled("Open artwork unavailable");
    return;
  }
  const uint16_t* ids = nullptr;
  int count = 2;
  const char* caption = "Open door";
  if (style == Style::kWooden) {
    ids = catalog_->wooden_door_open_tiles.data();
    if (!catalog_->wooden_door_rom_verified)
      caption = "Wooden reference";
  } else if (style == Style::kBombable) {
    ids = zelda3::kVanillaBombableDoorOpenTile16.data();
    caption = "Bombable reference";
  } else {
    const auto sequence =
        style == Style::kSanctuary
            ? zelda3::DoorAnimationSequenceId::kSanctuaryDoor
            : zelda3::DoorAnimationSequenceId::kCastlePalaceDoor;
    for (const auto& spec : zelda3::GetDoorAnimationSequences()) {
      if (spec.id != sequence || spec.frame_entry_indices.empty())
        continue;
      const int index = spec.frame_entry_indices.back();
      if (index < 0 ||
          index >= static_cast<int>(catalog_->animation_tiles.entries.size()))
        return;
      ids = catalog_->animation_tiles.entries[index].tile16_ids.data();
      count = 4;
      break;
    }
  }
  if (!ids || count != cells)
    return;
  if (width >= std::max(96.0f, ImGui::CalcTextSize(tr("Ground")).x) +
                   ImGui::GetStyle().ItemSpacing.x +
                   std::max(96.0f, ImGui::CalcTextSize(tr(caption)).x))
    ImGui::SameLine();
  draw("ExitOpenArt", caption, ids);
}

void OverworldDoorInspector::DrawAnimationEditorTab(OverworldEditor& editor) {
  const auto sequences = zelda3::GetDoorAnimationSequences();
  if (sequences.empty()) {
    return;
  }
  selected_sequence_index_ = std::clamp(selected_sequence_index_, 0,
                                        static_cast<int>(sequences.size()) - 1);

  const auto& spec = sequences[static_cast<size_t>(selected_sequence_index_)];
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::BeginCombo("##DoorAnimSequence", spec.name.c_str())) {
    for (size_t i = 0; i < sequences.size(); ++i) {
      const bool selected = static_cast<int>(i) == selected_sequence_index_;
      if (ImGui::Selectable(sequences[i].name.c_str(), selected)) {
        selected_sequence_index_ = static_cast<int>(i);
        selected_frame_index_ = 0;
      }
      if (selected) {
        ImGui::SetItemDefaultFocus();
      }
    }
    ImGui::EndCombo();
  }
  ImGui::TextWrapped("%s", spec.description.c_str());

  const int frame_count =
      spec.is_2x1_reference ? 1
                            : static_cast<int>(spec.frame_entry_indices.size());
  selected_frame_index_ =
      std::clamp(selected_frame_index_, 0, std::max(0, frame_count - 1));

  if (frame_count > 1 && animation_playing_) {
    animation_timer_sec_ += ImGui::GetIO().DeltaTime;
    if (animation_timer_sec_ >= animation_interval_sec_) {
      animation_timer_sec_ = 0.0f;
      selected_frame_index_ = (selected_frame_index_ + 1) % frame_count;
    }
  } else {
    animation_timer_sec_ = 0.0f;
  }

  if (frame_count > 1) {
    if (ImGui::Button(animation_playing_ ? ICON_MD_PAUSE " Pause"
                                         : ICON_MD_PLAY_ARROW " Play")) {
      animation_playing_ = !animation_playing_;
    }
    ImGui::SameLine();
    if (ImGui::Button("Prev")) {
      animation_playing_ = false;
      selected_frame_index_ =
          (selected_frame_index_ + frame_count - 1) % frame_count;
    }
    ImGui::SameLine();
    if (ImGui::Button("Next")) {
      animation_playing_ = false;
      selected_frame_index_ = (selected_frame_index_ + 1) % frame_count;
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
    if (ImGui::SliderInt("Frame", &selected_frame_index_, 0, frame_count - 1)) {
      animation_playing_ = false;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
    ImGui::SliderFloat("Sec", &animation_interval_sec_, 0.15f, 1.0f, "%.2fs");
  }

  if (spec.is_2x1_reference) {
    DrawTile16GridPreview(editor, catalog_->wooden_door_open_tiles.data(), 2,
                          /*is_2x1=*/true);
    ImGui::Text("Wooden Open Tiles: $%04X  $%04X (%s)",
                catalog_->wooden_door_open_tiles[0],
                catalog_->wooden_door_open_tiles[1],
                catalog_->wooden_door_rom_verified ? "ROM verified"
                                                   : "Vanilla default");
    ImGui::TextDisabled("Bombable Open Ref: $%04X  $%04X",
                        zelda3::kVanillaBombableDoorOpenTile16[0],
                        zelda3::kVanillaBombableDoorOpenTile16[1]);
    return;
  }

  const int entry_idx =
      spec.frame_entry_indices[static_cast<size_t>(selected_frame_index_)];
  auto& entry =
      catalog_->animation_tiles.entries[static_cast<size_t>(entry_idx)];
  ImGui::Text("Entry %d ($%06X / PC 0x%06X): %s", entry.rom_index,
              entry.snes_address, entry.pc_offset, entry.label.c_str());

  DrawTile16GridPreview(editor, entry.tile16_ids.data(), 4, /*is_2x1=*/false);

  static constexpr std::array<const char*, 4> kQuadLabels = {
      "Top-Left", "Top-Right", "Bottom-Left", "Bottom-Right"};
  auto* mutator = editor.entity_mutation_service();
  auto* live_tiles16 = editor.overworld().mutable_tiles16();

  for (int q = 0; q < 4; ++q) {
    gui::IdScope q_scope(q);
    uint16_t tid = entry.tile16_ids[static_cast<size_t>(q)];
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4.5f);
    if (ImGui::InputScalar(kQuadLabels[static_cast<size_t>(q)],
                           ImGuiDataType_U16, &tid, nullptr, nullptr, "%04X",
                           ImGuiInputTextFlags_CharsHexadecimal)) {
      if (!edit_snapshot_) {
        edit_snapshot_ = *catalog_;
      }
      entry.tile16_ids[static_cast<size_t>(q)] = tid;
    }
    if (ImGui::IsItemDeactivatedAfterEdit() && edit_snapshot_ && mutator) {
      const auto status = mutator->CommitDoorCatalogEdit(
          *edit_snapshot_, *catalog_, &(*catalog_),
          absl::StrFormat("Edit Map32UpdateTiles[%d]", entry.rom_index));
      edit_snapshot_.reset();
      if (!status.ok()) {
        editor.insert_error() = std::string(status.message());
      }
    }
    ImGui::SameLine();
    if (ImGui::Button("Pick")) {
      editor.RequestTile16Selection(entry.tile16_ids[static_cast<size_t>(q)]);
    }

    if (live_tiles16 &&
        entry.tile16_ids[static_cast<size_t>(q)] < live_tiles16->size()) {
      const uint16_t cur_tid = entry.tile16_ids[static_cast<size_t>(q)];
      gfx::Tile16 tile_def = (*live_tiles16)[cur_tid];
      if (ImGui::TreeNode(
              absl::StrFormat("Tile8 chars ($%03X)", cur_tid).c_str())) {
        static constexpr std::array<const char*, 4> kSubLabels = {
            "T0 (TL)", "T1 (TR)", "T2 (BL)", "T3 (BR)"};
        for (int s = 0; s < 4; ++s) {
          gui::IdScope sub_scope(s);
          uint16_t word = gfx::TileInfoToWord(tile_def.tiles_info[s]);
          ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4.5f);
          if (ImGui::InputScalar(kSubLabels[static_cast<size_t>(s)],
                                 ImGuiDataType_U16, &word, nullptr, nullptr,
                                 "%04X",
                                 ImGuiInputTextFlags_CharsHexadecimal)) {
            std::array<gfx::TileInfo, 4> infos = tile_def.tiles_info;
            infos[static_cast<size_t>(s)] = gfx::WordToTileInfo(word);
            const gfx::Tile16 updated(infos[0], infos[1], infos[2], infos[3]);
            (void)ApplyTile16BankEdit(
                editor, cur_tid, updated,
                absl::StrFormat("Edit Tile16 $%03X char", cur_tid));
            tile_def = (*live_tiles16)[cur_tid];
          }
          if ((s % 2) == 0) {
            ImGui::SameLine();
          }
        }
        ImGui::TreePop();
      }
    }
  }
}

void OverworldDoorInspector::DrawValidDoorTypesTab(OverworldEditor& editor) {
  ImGui::TextDisabled("ValidDoorTypes: $%06X (Low) / $%06X (High) · %d entries",
                      zelda3::kValidDoorTypesLowSnes,
                      zelda3::kValidDoorTypesHighSnes,
                      zelda3::kValidDoorTypesCount);
  auto* mutator = editor.entity_mutation_service();

  if (ImGui::BeginTable("##ValidDoorTypesTable", 3,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_SizingFixedFit,
                        ImVec2(0.0f, ImGui::GetFontSize() * 14.0f))) {
    ImGui::TableSetupColumn("Idx", ImGuiTableColumnFlags_WidthFixed,
                            ImGui::GetFontSize() * 3.0f);
    ImGui::TableSetupColumn("Low (BL)", ImGuiTableColumnFlags_WidthFixed,
                            ImGui::GetFontSize() * 6.0f);
    ImGui::TableSetupColumn("High (BR)", ImGuiTableColumnFlags_WidthFixed,
                            ImGui::GetFontSize() * 6.0f);
    ImGui::TableHeadersRow();

    for (int i = 0; i < zelda3::kValidDoorTypesCount; ++i) {
      gui::IdScope row_scope(i);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::Text("$%02X", i);

      auto edit_word = [&](const char* label, uint16_t* slot) {
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.0f);
        if (ImGui::InputScalar(label, ImGuiDataType_U16, slot, nullptr, nullptr,
                               "%04X", ImGuiInputTextFlags_CharsHexadecimal)) {
          if (!edit_snapshot_) {
            edit_snapshot_ = *catalog_;
          }
        }
        if (ImGui::IsItemDeactivatedAfterEdit() && edit_snapshot_ && mutator) {
          const auto status = mutator->CommitDoorCatalogEdit(
              *edit_snapshot_, *catalog_, &(*catalog_),
              absl::StrFormat("Edit ValidDoorTypes[%d]", i));
          edit_snapshot_.reset();
          if (status.ok()) {
            RefreshTriggerScan(editor);
          } else {
            editor.insert_error() = std::string(status.message());
          }
        }
      };

      edit_word("##LowWord",
                &catalog_->valid_door_types.low[static_cast<size_t>(i)]);
      edit_word("##HighWord",
                &catalog_->valid_door_types.high[static_cast<size_t>(i)]);
    }
    ImGui::EndTable();
  }
}

}  // namespace editor
}  // namespace yaze
