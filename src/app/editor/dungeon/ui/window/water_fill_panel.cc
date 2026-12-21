#include "app/editor/dungeon/ui/window/water_fill_panel.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <fstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/core/undo_manager.h"
#include "app/editor/dungeon/dungeon_undo_actions.h"
#include "app/editor/dungeon/oracle_water_markers.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "core/features.h"
#include "imgui/imgui.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/water_fill_zone.h"

namespace yaze::editor {

namespace {

WaterFillSnapshot CaptureWaterFillSnapshot(const zelda3::Room& room) {
  WaterFillSnapshot snap;
  snap.sram_bit_mask = room.water_fill_sram_bit_mask();
  const auto& tiles = room.water_fill_zone().tiles;
  for (size_t i = 0; i < tiles.size(); ++i) {
    if (tiles[i] != 0) {
      snap.offsets.push_back(static_cast<uint16_t>(i));
    }
  }
  return snap;
}

void RestoreWaterFillSnapshot(DungeonRoomStore* rooms, Rom* rom, int room_id,
                              const WaterFillSnapshot& snap) {
  if (!rooms || room_id < 0 || room_id >= static_cast<int>(rooms->size())) {
    return;
  }
  auto& room = (*rooms)[room_id];
  room.ClearWaterFillZone();
  room.set_water_fill_sram_bit_mask(snap.sram_bit_mask);
  for (uint16_t off : snap.offsets) {
    room.SetWaterFillTile(static_cast<int>(off % 64),
                          static_cast<int>(off / 64),
                          /*filled=*/true);
  }
  room.MarkWaterFillDirty();
  if (rom) {
    rom->set_dirty(true);
  }
}

}  // namespace

bool WaterFillPanel::ApplyRoomWaterFillMutation(
    int room_id, const std::function<bool(zelda3::Room&)>& mutate) {
  if (!viewer_ || !viewer_->rooms() || room_id < 0 ||
      room_id >= static_cast<int>(viewer_->rooms()->size()) || !mutate) {
    return false;
  }
  auto* rooms = viewer_->rooms();
  Rom* rom = viewer_->rom();

  if (interaction_) {
    const auto* ctx =
        interaction_->entity_coordinator().tile_handler().context();
    if (ctx && ctx->rooms == rooms && ctx->on_mutation &&
        ctx->on_invalidate_cache) {
      const bool changed = interaction_->EditRoomWaterFill(room_id, mutate);
      if (changed && rom) {
        rom->set_dirty(true);
      }
      return changed;
    }
  }

  if (interaction_) {
    interaction_->HandleMouseRelease();
  }
  auto& room = (*rooms)[room_id];
  WaterFillSnapshot before;
  if (undo_manager_) {
    before = CaptureWaterFillSnapshot(room);
  }
  const bool changed = mutate(room);
  if (!changed) {
    return false;
  }
  room.MarkWaterFillDirty();
  if (rom) {
    rom->set_dirty(true);
  }
  if (undo_manager_) {
    auto after = CaptureWaterFillSnapshot(room);
    if (before.sram_bit_mask != after.sram_bit_mask ||
        before.offsets != after.offsets) {
      undo_manager_->Push(std::make_unique<DungeonWaterFillAction>(
          room_id, std::move(before), std::move(after),
          [rooms, rom](int rid, const WaterFillSnapshot& snap) {
            RestoreWaterFillSnapshot(rooms, rom, rid, snap);
          }));
    }
  }
  if (interaction_) {
    if (const auto* ctx =
            interaction_->entity_coordinator().tile_handler().context();
        ctx && ctx->current_room_id == room_id) {
      ctx->NotifyMutation(MutationDomain::kWaterFill);
      ctx->NotifyInvalidateCache(MutationDomain::kWaterFill);
    }
  }
  return true;
}

void WaterFillPanel::Draw(bool* p_open) {
  (void)p_open;
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  if (!viewer_ || !viewer_->HasRooms() || !viewer_->rom() ||
      !viewer_->rom()->is_loaded() || !viewer_->rooms()) {
    ImGui::TextDisabled(ICON_MD_INFO " No dungeon rooms loaded.");
    return;
  }

  auto* rooms = viewer_->rooms();
  gui::AutoWidgetScope widget_scope("Dungeon/WaterFill");
  const int room_id = viewer_->current_room_id();
  const bool room_id_valid =
      (room_id >= 0 && room_id < static_cast<int>(rooms->size()));

  const size_t rom_size = viewer_->rom()->vector().size();
  const bool reserved_region_present =
      zelda3::HasWaterFillReservedRegion(rom_size);
  const bool save_enabled =
      core::FeatureFlags::get().dungeon.kSaveWaterFillZones;
  if (!reserved_region_present) {
    ImGui::TextColored(theme.agent.status_error, ICON_MD_ERROR
                       " WaterFill reserved region missing (use an "
                       "expanded-collision Oracle ROM)");
    ImGui::TextDisabled(
        tr("Expected ROM >= 0x%X bytes (WaterFill end). Current ROM is %zu "
           "bytes."),
        zelda3::kWaterFillTableEnd, rom_size);
    ImGui::Separator();
  }

  if (!save_enabled) {
    ImGui::TextColored(theme.warning, ICON_MD_LOCK
                       " Read-only: Water Fill saving is disabled");
    if (UsesOracleWaterMarkers(viewer_->project())) {
      if (room_id == 0x27) {
        ImGui::TextWrapped(tr("Open Custom Collision, enable Paint Mode and "
                              "choose Gate fill (F5). Save and Build to update "
                              "the flooded area."));
      } else {
        ImGui::TextWrapped(tr("Room $27 uses Gate fill in Custom Collision. "
                              "The dam in $25 uses separate high and low "
                              "room layouts."));
      }
    } else {
      ImGui::TextWrapped(
          tr("Set save_dungeon_water_fill_zones=true in the .yaze project and "
             "reopen it before authoring zones."));
    }
    if (interaction_ && interaction_->mode_manager().GetMode() ==
                            InteractionMode::PaintWaterFill) {
      interaction_->SetPaintMode(InteractionMode::Select);
    }
    ImGui::Separator();
  }

  bool show_overlay = viewer_->show_water_fill_overlay();
  if (ImGui::Checkbox(tr("Show Water Fill Overlay"), &show_overlay)) {
    viewer_->set_show_water_fill_overlay(show_overlay);
  }

  ImGui::Separator();
  ImGui::TextUnformatted(tr("Authoring"));

  util::FileDialogOptions json_options;
  json_options.filters.push_back({"Water Fill Zones", "json"});
  json_options.filters.push_back({"All Files", "*"});

  {
    gui::DisabledScope disabled_authoring(!reserved_region_present ||
                                          !save_enabled);
    if (ImGui::Button(ICON_MD_UPLOAD " Import Zones...")) {
      std::string path =
          util::FileDialogWrapper::ShowOpenFileDialog(json_options);
      if (!path.empty()) {
        try {
          std::string contents = util::LoadFile(path);
          auto zones_or = zelda3::LoadWaterFillZonesFromJsonString(contents);
          if (!zones_or.ok()) {
            last_io_error_ = std::string(zones_or.status().message());
            last_io_status_.clear();
          } else {
            auto zones = std::move(zones_or.value());
            size_t applied = 0;
            for (const auto& z : zones) {
              if (z.room_id < 0 ||
                  z.room_id >= static_cast<int>(rooms->size())) {
                continue;
              }
              if (ApplyRoomWaterFillMutation(z.room_id,
                                             [&](zelda3::Room& room) {
                                               ApplyZoneToRoom(z, &room);
                                               return true;
                                             })) {
                ++applied;
              }
            }
            if (applied > 0 && viewer_->rom()) {
              viewer_->rom()->set_dirty(true);
            }
            viewer_->set_show_water_fill_overlay(true);
            last_io_status_ = absl::StrFormat("Imported %zu zone(s) from %s",
                                              zones.size(), path.c_str());
            last_io_error_.clear();
          }
        } catch (const std::exception& e) {
          last_io_error_ = e.what();
          last_io_status_.clear();
        }
      }
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_TUNE " Normalize Masks Now")) {
      auto zones = CollectZones(*rooms);
      auto st = zelda3::NormalizeWaterFillZoneMasks(&zones);
      if (!st.ok()) {
        last_io_error_ = std::string(st.message());
        last_io_status_.clear();
      } else {
        int changed = 0;
        for (const auto& z : zones) {
          if (z.room_id < 0 || z.room_id >= static_cast<int>(rooms->size())) {
            continue;
          }
          if ((*rooms)[z.room_id].water_fill_sram_bit_mask() !=
              z.sram_bit_mask) {
            if (ApplyRoomWaterFillMutation(z.room_id, [&](zelda3::Room& room) {
                  if (room.water_fill_sram_bit_mask() == z.sram_bit_mask) {
                    return false;
                  }
                  room.set_water_fill_sram_bit_mask(z.sram_bit_mask);
                  return true;
                })) {
              ++changed;
            }
          }
        }
        if (changed > 0) {
          if (viewer_->rom()) {
            viewer_->rom()->set_dirty(true);
          }
          viewer_->set_show_water_fill_overlay(true);
        }
        last_io_status_ =
            absl::StrFormat("Normalized masks (%d room(s) updated)", changed);
        last_io_error_.clear();
      }
    }
  }

  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_DOWNLOAD " Export Zones...")) {
    auto zones = CollectZones(*rooms);
    auto json_or = zelda3::DumpWaterFillZonesToJsonString(zones);
    if (!json_or.ok()) {
      last_io_error_ = std::string(json_or.status().message());
      last_io_status_.clear();
    } else {
      std::string path = util::FileDialogWrapper::ShowSaveFileDialog(
          "water_fill_zones.json", "json");
      if (!path.empty()) {
        std::ofstream file(path);
        if (!file.is_open()) {
          last_io_error_ =
              absl::StrFormat("Cannot write file: %s", path.c_str());
          last_io_status_.clear();
        } else {
          file << *json_or;
          file.close();
          last_io_status_ = absl::StrFormat("Exported %zu zone(s) to %s",
                                            zones.size(), path.c_str());
          last_io_error_.clear();
        }
      }
    }
  }

  if (!last_io_error_.empty()) {
    ImGui::TextColored(theme.agent.status_error, ICON_MD_ERROR " %s",
                       last_io_error_.c_str());
  } else if (!last_io_status_.empty()) {
    ImGui::TextColored(theme.agent.status_success, ICON_MD_CHECK_CIRCLE " %s",
                       last_io_status_.c_str());
  }

  ImGui::TextWrapped(tr(
      "Import/export uses a room-indexed JSON format. Normalize masks before "
      "saving to avoid duplicate SRAM bits."));

  ImGui::Separator();
  if (!room_id_valid) {
    ImGui::TextDisabled(ICON_MD_INFO " Invalid room ID.");
  } else {
    auto& room = (*rooms)[room_id];
    const bool room_loaded = room.IsLoaded();
    if (!room_loaded) {
      ImGui::TextDisabled(
          ICON_MD_INFO
          " Room not loaded yet (open it to paint and validate sprites).");
    }

    if (!interaction_) {
      ImGui::TextDisabled(
          tr("Painting requires an active interaction context."));
    } else {
      // Brush controls are shared across paint modes.
      auto& state = interaction_->mode_manager().GetModeState();
      int brush_radius = std::clamp(state.paint_brush_radius, 0, 8);
      if (ImGui::SliderInt(tr("Brush Radius"), &brush_radius, 0, 8)) {
        state.paint_brush_radius = brush_radius;
      }
      ImGui::SameLine();
      ImGui::TextDisabled(tr("%dx%d"), (brush_radius * 2) + 1,
                          (brush_radius * 2) + 1);

      bool is_painting = (interaction_->mode_manager().GetMode() ==
                          InteractionMode::PaintWaterFill);
      const bool can_paint =
          reserved_region_present && room_loaded && save_enabled;
      {
        gui::DisabledScope disabled(!can_paint);
        if (ImGui::Checkbox(tr("Paint Mode"), &is_painting)) {
          if (is_painting) {
            interaction_->SetPaintMode(InteractionMode::PaintWaterFill);
            viewer_->set_show_water_fill_overlay(true);
          } else {
            interaction_->SetPaintMode(InteractionMode::Select);
          }
        }
      }

      if (is_painting) {
        ImGui::TextColored(theme.warning,
                           tr("Left-drag paints; Alt-drag erases"));
      }
    }

    const int tile_count = room.WaterFillTileCount();
    ImGui::Separator();
    ImGui::Text(tr("Zone Tiles: %d"), tile_count);
    if (tile_count > zelda3::kWaterFillMaxTiles) {
      ImGui::TextColored(theme.agent.status_error,
                         ICON_MD_ERROR " Zone exceeds the 64x64 room grid");
    }

    if (room_loaded) {
      bool has_switch_sprite = false;
      for (const auto& spr : room.GetSprites()) {
        if (spr.id() == 0x04 || spr.id() == 0x21) {
          has_switch_sprite = true;
          break;
        }
      }
      if (!has_switch_sprite) {
        ImGui::TextColored(
            theme.warning, ICON_MD_WARNING
            " No PullSwitch (0x04) / PushSwitch (0x21) sprite found");
      }
    } else {
      ImGui::TextDisabled(tr("Sprite checks require the room to be loaded."));
    }

    ImGui::Separator();
    uint8_t mask = room.water_fill_sram_bit_mask();
    std::string preview =
        (mask == 0) ? "Auto (0x00)" : absl::StrFormat("0x%02X", mask);
    {
      gui::DisabledScope disabled(!reserved_region_present || !save_enabled ||
                                  !RoomEditContext(room_id));
      const bool mask_open =
          ImGui::BeginCombo(tr("SRAM Bit Mask ($7EF411)"), preview.c_str());
      gui::AutoRegisterLastItem("combo", "WaterFillMask");
      if (mask_open) {
        auto option = [&](const char* label, uint8_t val) {
          const bool selected = (mask == val);
          if (ImGui::Selectable(label, selected) && mask != val) {
            EditRoomWaterFill(room_id, [val](zelda3::Room& edited) {
              edited.set_water_fill_sram_bit_mask(val);
            });
            mask = val;
          }
          gui::AutoRegisterLastItem("selectable",
                                    absl::StrFormat("WaterFillMask%02X", val));
        };

        option("Auto (0x00)", 0x00);
        option("Bit 0 (0x01)", 0x01);
        option("Bit 1 (0x02)", 0x02);
        option("Bit 2 (0x04)", 0x04);
        option("Bit 3 (0x08)", 0x08);
        option("Bit 4 (0x10)", 0x10);
        option("Bit 5 (0x20)", 0x20);
        option("Bit 6 (0x40)", 0x40);
        option("Bit 7 (0x80)", 0x80);

        ImGui::EndCombo();
      }

      ImGui::Separator();
      if (ImGui::Button(tr("Clear Water Fill Zone")) &&
          (room.WaterFillTileCount() != 0 ||
           room.water_fill_sram_bit_mask() != 0)) {
        EditRoomWaterFill(
            room_id, [](zelda3::Room& edited) { edited.ClearWaterFillZone(); });
      }
      gui::AutoRegisterLastItem("button", "WaterFillClear");
    }

    ImGui::TextWrapped(
        tr("Water fill zones are serialized as compact tile offset lists. "
           "Up to 8 zones must fit the shared 8 KiB table. "
           "Large zones require Oracle's water-fill v2 runtime."));
  }

  // Overview: show all rooms that currently have zone data, plus global
  // constraints (max 8 rooms / unique SRAM masks).
  ImGui::Separator();
  if (ImGui::CollapsingHeader(tr("Zone Overview"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    struct ZoneRow {
      int room_id = 0;
      int tiles = 0;
      uint8_t mask = 0;
      bool dirty = false;
    };

    std::vector<ZoneRow> rows;
    rows.reserve(8);
    std::unordered_map<uint8_t, int> mask_counts;
    int rooms_over_tile_limit = 0;
    int rooms_unassigned_mask = 0;

    for (int rid = 0; rid < static_cast<int>(rooms->size()); ++rid) {
      const auto* r = rooms->GetIfMaterialized(rid);
      if (r == nullptr) {
        continue;
      }
      const int tiles = r->WaterFillTileCount();
      if (tiles <= 0) {
        continue;
      }
      rows.push_back(ZoneRow{rid, tiles, r->water_fill_sram_bit_mask(),
                             r->water_fill_dirty()});
      if (tiles > zelda3::kWaterFillMaxTiles) {
        rooms_over_tile_limit++;
      }
      if (r->water_fill_sram_bit_mask() == 0) {
        rooms_unassigned_mask++;
      } else {
        mask_counts[r->water_fill_sram_bit_mask()]++;
      }
    }

    std::sort(rows.begin(), rows.end(), [](const ZoneRow& a, const ZoneRow& b) {
      return a.room_id < b.room_id;
    });

    int duplicate_masks = 0;
    for (const auto& [mask, count] : mask_counts) {
      if (mask != 0 && count > 1) {
        duplicate_masks++;
      }
    }

    ImGui::Text(tr("Rooms with zones: %zu / 8"), rows.size());
    if (rows.size() > 8) {
      ImGui::TextColored(theme.agent.status_error,
                         ICON_MD_ERROR " Too many rooms with zones (max 8)");
    }
    if (rooms_over_tile_limit > 0) {
      ImGui::TextColored(theme.agent.status_error,
                         ICON_MD_ERROR " %d room(s) exceed the 64x64 grid",
                         rooms_over_tile_limit);
    }
    if (duplicate_masks > 0) {
      ImGui::TextColored(theme.agent.status_error,
                         ICON_MD_ERROR
                         " Duplicate SRAM bit masks detected (%d mask(s))",
                         duplicate_masks);
    }
    if (rooms_unassigned_mask > 0) {
      ImGui::TextColored(theme.warning,
                         ICON_MD_WARNING
                         " %d room(s) use Auto mask (assigned on save)",
                         rooms_unassigned_mask);
    }

    if (ImGui::BeginTable("##WaterFillZoneOverview", 6,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_SizingFixedFit)) {
      ImGui::TableSetupColumn("Room");
      ImGui::TableSetupColumn("Tiles");
      ImGui::TableSetupColumn("Mask");
      ImGui::TableSetupColumn("Dirty");
      ImGui::TableSetupColumn("Dup?");
      ImGui::TableSetupColumn("Action");
      ImGui::TableHeadersRow();

      for (const auto& row : rows) {
        const bool is_current = (row.room_id == room_id);
        const bool is_dup = (row.mask != 0 && mask_counts.contains(row.mask) &&
                             mask_counts[row.mask] > 1);

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (is_current) {
          ImGui::TextColored(theme.primary, tr("0x%02X"), row.room_id);
        } else {
          ImGui::Text(tr("0x%02X"), row.room_id);
        }

        ImGui::TableNextColumn();
        ImGui::Text("%d", row.tiles);

        ImGui::TableNextColumn();
        if (row.mask == 0) {
          ImGui::TextDisabled(tr("Auto"));
        } else {
          ImGui::Text(tr("0x%02X"), row.mask);
        }

        ImGui::TableNextColumn();
        ImGui::TextUnformatted(row.dirty ? "Yes" : "No");

        ImGui::TableNextColumn();
        if (is_dup) {
          ImGui::TextColored(theme.agent.status_error, ICON_MD_ERROR);
        } else {
          ImGui::TextDisabled("-");
        }

        ImGui::TableNextColumn();
        if (viewer_->CanNavigateRooms()) {
          gui::IdScope room_scope(row.room_id);
          if (ImGui::SmallButton(tr("Open"))) {
            viewer_->NavigateToRoom(row.room_id);
          }
        } else {
          ImGui::TextDisabled("-");
        }
      }

      ImGui::EndTable();
    }
  }
}

std::vector<zelda3::WaterFillZoneEntry> WaterFillPanel::CollectZones(
    const DungeonRoomStore& rooms) {
  std::vector<zelda3::WaterFillZoneEntry> zones;
  zones.reserve(8);
  for (int room_id = 0; room_id < static_cast<int>(rooms.size()); ++room_id) {
    const auto* room = rooms.GetIfMaterialized(room_id);
    if (room == nullptr) {
      continue;
    }
    const int tile_count = room->WaterFillTileCount();
    if (tile_count <= 0) {
      continue;
    }

    zelda3::WaterFillZoneEntry z;
    z.room_id = room_id;
    z.sram_bit_mask = room->water_fill_sram_bit_mask();
    z.fill_offsets.reserve(static_cast<size_t>(tile_count));

    const auto& map = room->water_fill_zone().tiles;
    for (size_t i = 0; i < map.size(); ++i) {
      if (map[i] != 0) {
        z.fill_offsets.push_back(static_cast<uint16_t>(i));
      }
    }
    zones.push_back(std::move(z));
  }
  return zones;
}

void WaterFillPanel::ApplyZoneToRoom(const zelda3::WaterFillZoneEntry& z,
                                     zelda3::Room* room) {
  if (room == nullptr) {
    return;
  }
  room->ClearWaterFillZone();
  room->set_water_fill_sram_bit_mask(z.sram_bit_mask);
  for (uint16_t off : z.fill_offsets) {
    const int x = static_cast<int>(off % 64);
    const int y = static_cast<int>(off / 64);
    room->SetWaterFillTile(x, y, true);
  }
}

}  // namespace yaze::editor
