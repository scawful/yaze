#include "app/editor/overworld/ui/debug/usage_statistics_card.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::editor {

namespace {

int EffectiveWorldMapCount(const zelda3::Overworld* overworld, int world) {
  if (world != 2) {
    return 64;
  }
  const int map_count =
      overworld ? static_cast<int>(overworld->overworld_maps().size()) : 0;
  return std::clamp(std::max(0, map_count - 0x80), 0, 64);
}

std::string FormatBondBadges(uint32_t bond_flags) {
  std::vector<std::string> badges;
  if (bond_flags & zelda3::kExactEdgeTile8)
    badges.emplace_back("[Exact]");
  if (bond_flags & zelda3::kContinuedStripTile8)
    badges.emplace_back("[Strip]");
  if (bond_flags & zelda3::kMirrorClosureTile8)
    badges.emplace_back("[Mirror]");
  if (bond_flags & zelda3::kEmpiricalMapSeam)
    badges.emplace_back("[Seam]");
  if (bond_flags & zelda3::kTileTypeCompatible)
    badges.emplace_back("[Type]");
  return absl::StrJoin(badges, " ");
}

std::string QuadLabel(int q) {
  switch (q) {
    case 0:
      return "TL";
    case 1:
      return "TR";
    case 2:
      return "BL";
    case 3:
      return "BR";
    default:
      return "?";
  }
}

}  // namespace

UsageStatisticsCard::UsageStatisticsCard(zelda3::Overworld* overworld)
    : overworld_(overworld) {}

void UsageStatisticsCard::Draw(bool* p_open,
                               const UsageStatisticsActions* actions) {
  if (!overworld_ || !overworld_->is_loaded()) {
    ImGui::TextDisabled(tr("Overworld not loaded"));
    return;
  }

  if (ImGui::Begin("Usage Statistics", p_open)) {
    if (gui::BeginThemedTabBar("UsageTabs")) {
      if (ImGui::BeginTabItem(tr("Grid View"))) {
        DrawUsageGrid();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem(tr("States"))) {
        DrawUsageStates();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem(tr("Abstraction Catalog"))) {
        DrawAbstractionCatalogTab(actions);
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem(tr("Tile8 Connections"))) {
        DrawTileConnectionsTab(actions);
        ImGui::EndTabItem();
      }
      gui::EndThemedTabBar();
    }
  }
  ImGui::End();
}

void UsageStatisticsCard::DrawUsageGrid() {
  const int world = std::clamp(overworld_->current_world(), 0, 2);
  const int world_start = OverworldCanvasLayout::WorldStartMap(world);
  const int world_count = EffectiveWorldMapCount(overworld_, world);

  ImGui::Text(tr("Map Usage Grid (World %d)"), world);
  ImGui::Separator();

  if (ImGui::BeginTable(
          "UsageGrid", 8,
          ImGuiTableFlags_Borders | ImGuiTableFlags_SizingFixedFit)) {
    for (int y = 0; y < 8; y++) {
      ImGui::TableNextRow();
      for (int x = 0; x < 8; x++) {
        ImGui::TableNextColumn();
        const int local_id = y * 8 + x;
        if (local_id >= world_count) {
          ImGui::TextDisabled("--");
          continue;
        }

        const int map_id = world_start + local_id;
        const auto* map = overworld_->overworld_map(map_id);
        if (!map) {
          ImGui::TextDisabled("??");
          continue;
        }

        const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
        ImVec4 area_color = gui::GetSuccessVec4();  // Small
        const char* area_label = "Small";
        switch (map->area_size()) {
          case zelda3::AreaSizeEnum::LargeArea:
            area_color = gui::GetWarningVec4();
            area_label = "Large";
            break;
          case zelda3::AreaSizeEnum::WideArea:
            area_color = gui::ConvertColorToImVec4(theme.info);
            area_label = "Wide";
            break;
          case zelda3::AreaSizeEnum::TallArea:
            area_color = gui::ConvertColorToImVec4(theme.accent);
            area_label = "Tall";
            break;
          case zelda3::AreaSizeEnum::SmallArea:
          default:
            break;
        }

        const ImVec4 area_hover(area_color.x + 0.1f, area_color.y + 0.1f,
                                area_color.z + 0.1f, 1.0f);
        const std::string button_id =
            absl::StrFormat("%02X##usage_map_%d", map_id, map_id);
        {
          gui::StyleColorGuard area_colors(
              {{ImGuiCol_Button, area_color},
               {ImGuiCol_ButtonHovered, area_hover},
               {ImGuiCol_ButtonActive, area_color}});
          const float area_btn_w =
              std::max(gui::ScaledPx(34.0f),
                       ImGui::CalcTextSize("FF").x +
                           ImGui::GetStyle().FramePadding.x * 2.0f);
          ImGui::Button(button_id.c_str(), ImVec2(area_btn_w, 0.0f));
        }

        if (ImGui::IsItemHovered()) {
          ImGui::BeginTooltip();
          ImGui::Text(tr("Map %02X (%s)"), map_id, area_label);
          ImGui::Text(tr("Parent: %02X"), map->parent());
          ImGui::Text(tr("Quadrant: %d"), map->large_index());
          ImGui::EndTooltip();
        }
      }
    }
    ImGui::EndTable();
  }
}

void UsageStatisticsCard::DrawUsageStates() {
  const int world = std::clamp(overworld_->current_world(), 0, 2);
  const int world_start = OverworldCanvasLayout::WorldStartMap(world);
  const int world_count = EffectiveWorldMapCount(overworld_, world);

  int small_count = 0;
  int large_count = 0;
  int wide_count = 0;
  int tall_count = 0;
  int parent_count = 0;

  for (int local_id = 0; local_id < world_count; ++local_id) {
    const int map_id = world_start + local_id;
    const auto* map = overworld_->overworld_map(map_id);
    if (!map) {
      continue;
    }

    if (map->parent() == map_id) {
      parent_count++;
    }

    switch (map->area_size()) {
      case zelda3::AreaSizeEnum::LargeArea:
        large_count++;
        break;
      case zelda3::AreaSizeEnum::WideArea:
        wide_count++;
        break;
      case zelda3::AreaSizeEnum::TallArea:
        tall_count++;
        break;
      case zelda3::AreaSizeEnum::SmallArea:
      default:
        small_count++;
        break;
    }
  }

  ImGui::Text(tr("Global Usage Statistics"));
  ImGui::Separator();
  ImGui::Text(tr("Current World: %d"), world);
  ImGui::Text(tr("Total Maps: %d"), world_count);
  ImGui::Text(tr("Small Maps: %d"), small_count);
  ImGui::Text(tr("Large Maps: %d"), large_count);
  ImGui::Text(tr("Wide Maps: %d"), wide_count);
  ImGui::Text(tr("Tall Maps: %d"), tall_count);
  ImGui::Text(tr("Parent Areas: %d"), parent_count);
}

void UsageStatisticsCard::RefreshCatalog() {
  catalog_.reset();
  catalog_error_.clear();
  catalog_overworld_ = overworld_;
  catalog_map_count_ =
      overworld_ ? static_cast<int>(overworld_->overworld_maps().size()) : -1;
  if (!overworld_ || !overworld_->is_loaded()) {
    catalog_error_ = "Overworld not loaded";
    return;
  }
  zelda3::TileAbstractionCatalogOptions options;
  options.presets_path = presets_path_buf_;
  auto result = zelda3::BuildTileAbstractionCatalog(*overworld_, options);
  if (!result.ok()) {
    catalog_error_ = std::string(result.status().message());
    return;
  }
  catalog_ = std::move(*result);
}

void UsageStatisticsCard::RefreshConnections(int map_id, uint16_t tile_id,
                                             zelda3::CardinalDir dir) {
  connections_.reset();
  connections_error_.clear();
  connections_overworld_ = overworld_;
  connections_map_id_ = map_id;
  connections_tile_id_ = tile_id;
  connections_dir_ = dir;
  if (!overworld_ || !overworld_->is_loaded()) {
    connections_error_ = "Overworld not loaded";
    return;
  }
  auto result =
      zelda3::RankDirectionalConnections(*overworld_, map_id, tile_id, dir, 32);
  if (!result.ok()) {
    connections_error_ = std::string(result.status().message());
    return;
  }
  connections_ = std::move(*result);
}

void UsageStatisticsCard::DrawAbstractionCatalogTab(
    const UsageStatisticsActions* actions) {
  const int map_count =
      overworld_ ? static_cast<int>(overworld_->overworld_maps().size()) : -1;
  if (!catalog_.has_value() && catalog_error_.empty()) {
    RefreshCatalog();
  } else if (catalog_overworld_ != overworld_ ||
             catalog_map_count_ != map_count) {
    RefreshCatalog();
  }

  if (gui::ThemedButton(tr("Refresh Catalog"))) {
    RefreshCatalog();
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(
      std::min(gui::ScaledPx(220.0f),
               std::max(gui::ScaledPx(100.0f),
                        ImGui::GetContentRegionAvail().x * 0.45f)));
  ImGui::InputTextWithHint("##PresetJsonPath", tr("Optional presets JSON path"),
                           presets_path_buf_, sizeof(presets_path_buf_));
  ImGui::SameLine();
  if (gui::ThemedButton(tr("Load Presets"))) {
    RefreshCatalog();
  }

  if (!catalog_error_.empty()) {
    ImGui::TextDisabled(tr("Catalog unavailable: %s"), catalog_error_.c_str());
    return;
  }
  if (!catalog_.has_value()) {
    return;
  }

  const auto& cat = *catalog_;
  std::array<int, 6> status_counts{};
  for (const auto& entry : cat.tile16_entries) {
    ++status_counts[static_cast<int>(entry.status)];
  }
  int unused_loaded_chrs = 0;
  for (const auto& sheet : cat.loaded_sheets) {
    unused_loaded_chrs +=
        static_cast<int>(sheet.unused_chrs_on_loaded_sheets.size());
  }

  ImGui::Text(tr("Screens: %d | Global Tile16: %d | Page overrides: %d"),
              cat.screens_scanned, cat.global_tile16_count,
              cat.page_tile16_row_count);
  ImGui::Text(
      tr("L0 Loaded sheets: %zu (CHRs: %zu, unused CHRs: %d) | L3 Tile32: "
         "%d/%d used (%d 1-use, %zu orphans, %d free)"),
      cat.loaded_sheets.size(), cat.sheet_chrs.size(), unused_loaded_chrs,
      cat.tile32_pool.placed_unique, cat.tile32_pool.pool_capacity,
      cat.tile32_pool.single_use_tile32_count,
      cat.tile32_pool.orphan_tile32_ids.size(), cat.tile32_pool.free_capacity);
  ImGui::TextDisabled(tr("L2 Placed:%d  PageUsed:%d  Pinned:%d  PresetOnly:%d  "
                         "T32Orphan:%d  Free:%d | L4 Presets:%zu"),
                      status_counts[0], status_counts[1], status_counts[2],
                      status_counts[3], status_counts[4], status_counts[5],
                      cat.formations.size());

  ImGui::Separator();
  const char* level_labels[] = {"L0 Sheets", "L1 Tile8", "L2 Tile16",
                                "L3 Tile32", "L4 Formations"};
  for (int lvl = 0; lvl < 5; ++lvl) {
    if (lvl > 0)
      ImGui::SameLine();
    if (ImGui::RadioButton(level_labels[lvl], catalog_level_ == lvl)) {
      catalog_level_ = lvl;
    }
  }

  const int active_map =
      actions ? actions->current_map_id : overworld_->current_map_id();
  ImGui::Checkbox(
      absl::StrFormat("Current map ($%02X) only", active_map).c_str(),
      &catalog_current_map_only_);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(
      std::min(gui::ScaledPx(160.0f),
               std::max(gui::ScaledPx(96.0f),
                        ImGui::GetContentRegionAvail().x * 0.45f)));
  ImGui::InputTextWithHint("##CatalogFilter", tr("Filter ID/sheet/name"),
                           catalog_search_buf_, sizeof(catalog_search_buf_));
  if (catalog_level_ == 2) {
    ImGui::SameLine();
    const char* status_items[] = {"All",    "Placed",     "PageUsed",
                                  "Pinned", "PresetOnly", "T32Orphan",
                                  "Free"};
    int combo_idx = catalog_status_filter_ + 1;
    ImGui::SetNextItemWidth(std::max(
        gui::ScaledPx(120.0f), ImGui::CalcTextSize("PresetOnly").x +
                                   ImGui::GetStyle().FramePadding.x * 2.0f +
                                   ImGui::GetFrameHeight()));
    if (ImGui::Combo("##L2Status", &combo_idx, status_items,
                     IM_ARRAYSIZE(status_items))) {
      catalog_status_filter_ = combo_idx - 1;
    }
  }

  const std::string needle = [&]() {
    std::string s = catalog_search_buf_;
    for (char& ch : s) {
      ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
  }();
  const auto matches_needle = [&](const std::string& hay) {
    if (needle.empty())
      return true;
    std::string lower = hay;
    for (char& ch : lower) {
      ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return lower.find(needle) != std::string::npos;
  };

  if (catalog_level_ == 0) {
    if (ImGui::BeginTable("L0SheetTable", 6,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_ScrollY,
                          ImVec2(0, 260))) {
      ImGui::TableSetupColumn("Sheet");
      ImGui::TableSetupColumn("CHR");
      ImGui::TableSetupColumn("Slots");
      ImGui::TableSetupColumn("G16 / P16");
      ImGui::TableSetupColumn("Placed");
      ImGui::TableSetupColumn("Screens");
      ImGui::TableHeadersRow();
      std::vector<const zelda3::SheetChrUsage*> rows;
      for (const auto& c : cat.sheet_chrs) {
        if (catalog_current_map_only_) {
          auto it = c.map_placement_counts.find(active_map);
          if (it == c.map_placement_counts.end() || it->second == 0)
            continue;
        }
        const std::string key_str =
            absl::StrFormat("%02x chr %d", c.sheet_id, c.local_chr);
        if (!matches_needle(key_str))
          continue;
        rows.push_back(&c);
      }
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(rows.size()));
      while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
          const auto* c = rows[row];
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::Text("$%02X", c->sheet_id);
          ImGui::TableNextColumn();
          ImGui::Text("%2d", c->local_chr);
          ImGui::TableNextColumn();
          ImGui::Text("%s", absl::StrJoin(c->vram_slots, ",").c_str());
          ImGui::TableNextColumn();
          ImGui::Text("%d / %d", c->global_tile16_defs(),
                      c->page_tile16_defs());
          ImGui::TableNextColumn();
          ImGui::Text("%d", c->map_placements);
          ImGui::TableNextColumn();
          ImGui::Text("%d", c->screen_count());
        }
      }
      ImGui::EndTable();
    }
  } else if (catalog_level_ == 1) {
    if (ImGui::BeginTable("L1Tile8Table", 6,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_ScrollY,
                          ImVec2(0, 260))) {
      ImGui::TableSetupColumn("Tile8");
      ImGui::TableSetupColumn("Slot:CHR");
      ImGui::TableSetupColumn("Type");
      ImGui::TableSetupColumn("Defs (G/P)");
      ImGui::TableSetupColumn("Placed");
      ImGui::TableSetupColumn("Screens");
      ImGui::TableHeadersRow();
      std::vector<const zelda3::VramTile8Usage*> rows;
      for (const auto& t8 : cat.tile8_usages) {
        if (t8.global_quadrant_uses == 0 &&
            t8.page_override_quadrant_uses == 0 && t8.map_placements == 0) {
          continue;
        }
        if (!matches_needle(
                absl::StrFormat("%03x %02x", t8.tile8_id, t8.tile_type))) {
          continue;
        }
        rows.push_back(&t8);
      }
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(rows.size()));
      while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
          const auto* t8 = rows[row];
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::Text("$%03X", t8->tile8_id);
          ImGui::TableNextColumn();
          ImGui::Text("s%d:%02d", t8->slot, t8->local_chr);
          ImGui::TableNextColumn();
          ImGui::Text("$%02X", t8->tile_type);
          ImGui::TableNextColumn();
          ImGui::Text("%d / %d", t8->global_quadrant_uses,
                      t8->page_override_quadrant_uses);
          ImGui::TableNextColumn();
          ImGui::Text("%d", t8->map_placements);
          ImGui::TableNextColumn();
          ImGui::Text("%d", t8->screen_count);
        }
      }
      ImGui::EndTable();
    }
  } else if (catalog_level_ == 2) {
    if (ImGui::BeginTable("L2Tile16Table", 6,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_ScrollY,
                          ImVec2(0, 260))) {
      ImGui::TableSetupColumn("Tile16");
      ImGui::TableSetupColumn("Scope");
      ImGui::TableSetupColumn("Status");
      ImGui::TableSetupColumn("Placed");
      ImGui::TableSetupColumn("T32/P4");
      ImGui::TableSetupColumn("Select");
      ImGui::TableHeadersRow();
      std::vector<const zelda3::Tile16UsageEntry*> rows;
      for (const auto& e : cat.tile16_entries) {
        if (catalog_status_filter_ >= 0 &&
            static_cast<int>(e.status) != catalog_status_filter_) {
          continue;
        }
        if (catalog_current_map_only_) {
          const bool on_page =
              e.page_map_id.has_value() && *e.page_map_id == active_map;
          const auto it = e.map_placement_counts.find(active_map);
          const bool placed_here =
              it != e.map_placement_counts.end() && it->second > 0;
          if (!on_page && !placed_here)
            continue;
        }
        const std::string tag = absl::StrFormat(
            "%03x %s", e.tile_id, zelda3::Tile16UsageStatusName(e.status));
        if (!matches_needle(tag))
          continue;
        rows.push_back(&e);
      }
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(rows.size()));
      while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
          const auto* e = rows[row];
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::Text("$%03X", e->tile_id);
          ImGui::TableNextColumn();
          if (e->page_map_id.has_value()) {
            ImGui::Text("Page $%02X", *e->page_map_id);
          } else {
            ImGui::TextDisabled("Global");
          }
          ImGui::TableNextColumn();
          ImGui::Text("%s", zelda3::Tile16UsageStatusName(e->status));
          ImGui::TableNextColumn();
          ImGui::Text("%d (%ds)", e->map_placements, e->screen_count);
          ImGui::TableNextColumn();
          ImGui::Text("%zu / %zu", e->tile32_ids.size(), e->preset_ids.size());
          ImGui::TableNextColumn();
          const bool can_select = actions && actions->select_tile16;
          {
            gui::DisabledScope disabled(!can_select);
            if (ImGui::SmallButton(
                    absl::StrFormat("Use##l2_%d_%u", row, e->tile_id)
                        .c_str())) {
              actions->select_tile16(static_cast<int>(e->tile_id));
            }
          }
        }
      }
      ImGui::EndTable();
    }
  } else if (catalog_level_ == 3) {
    if (ImGui::BeginTable("L3Tile32Table", 4,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_ScrollY,
                          ImVec2(0, 260))) {
      ImGui::TableSetupColumn("Tile32");
      ImGui::TableSetupColumn("Quad Tile16s");
      ImGui::TableSetupColumn("Placed");
      ImGui::TableSetupColumn("Screens");
      ImGui::TableHeadersRow();
      std::vector<const zelda3::Tile32UsageEntry*> rows;
      for (const auto& t32 : cat.tile32_entries) {
        if (catalog_current_map_only_) {
          auto it = t32.map_placement_counts.find(active_map);
          if (it == t32.map_placement_counts.end() || it->second == 0)
            continue;
        }
        if (!matches_needle(absl::StrFormat("%04x", t32.tile32_id)))
          continue;
        rows.push_back(&t32);
      }
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(rows.size()));
      while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
          const auto* t32 = rows[row];
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::Text("$%04X", t32->tile32_id);
          ImGui::TableNextColumn();
          ImGui::Text("$%03X/$%03X/$%03X/$%03X", t32->definition.tile0_,
                      t32->definition.tile1_, t32->definition.tile2_,
                      t32->definition.tile3_);
          ImGui::TableNextColumn();
          ImGui::Text("%d", t32->placement_count);
          ImGui::TableNextColumn();
          ImGui::Text("%d", t32->screen_count);
        }
      }
      ImGui::EndTable();
    }
  } else {
    if (cat.formations.empty()) {
      ImGui::TextDisabled(tr("No L4 formation presets loaded."));
    } else if (ImGui::BeginTable("L4FormationTable", 5,
                                 ImGuiTableFlags_Borders |
                                     ImGuiTableFlags_RowBg |
                                     ImGuiTableFlags_ScrollY,
                                 ImVec2(0, 260))) {
      ImGui::TableSetupColumn("ID");
      ImGui::TableSetupColumn("Name");
      ImGui::TableSetupColumn("Size");
      ImGui::TableSetupColumn("Compat");
      ImGui::TableSetupColumn("Placed");
      ImGui::TableHeadersRow();
      for (const auto& f : cat.formations) {
        if (!matches_needle(f.id + " " + f.name))
          continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("%s", f.id.c_str());
        ImGui::TableNextColumn();
        ImGui::Text("%s", f.name.c_str());
        ImGui::TableNextColumn();
        ImGui::Text("%dx%d", f.width, f.height);
        ImGui::TableNextColumn();
        ImGui::Text("%zu maps", f.compatible_maps.size());
        ImGui::TableNextColumn();
        ImGui::Text("%d (%zu screens)", f.placement_count, f.screens.size());
      }
      ImGui::EndTable();
    }
  }
}

void UsageStatisticsCard::DrawTileConnectionsTab(
    const UsageStatisticsActions* actions) {
  const int map_id =
      actions ? actions->current_map_id : overworld_->current_map_id();
  const int tile_id = actions ? actions->current_tile16_id : 0;

  if (connections_overworld_ != overworld_ || connections_map_id_ != map_id ||
      connections_tile_id_ != tile_id) {
    RefreshConnections(map_id, static_cast<uint16_t>(std::max(0, tile_id)),
                       connections_dir_);
  }

  ImGui::Text(tr("Map $%02X  |  Anchor Tile16: $%03X"), map_id, tile_id);
  ImGui::SameLine();
  if (gui::ThemedButton(tr("Refresh"))) {
    RefreshConnections(map_id, static_cast<uint16_t>(std::max(0, tile_id)),
                       connections_dir_);
  }

  const std::array<std::pair<const char*, zelda3::CardinalDir>, 4> dirs = {
      {{"North", zelda3::CardinalDir::kNorth},
       {"East", zelda3::CardinalDir::kEast},
       {"South", zelda3::CardinalDir::kSouth},
       {"West", zelda3::CardinalDir::kWest}}};
  for (size_t i = 0; i < dirs.size(); ++i) {
    if (i > 0)
      ImGui::SameLine();
    if (ImGui::RadioButton(dirs[i].first, connections_dir_ == dirs[i].second)) {
      RefreshConnections(map_id, static_cast<uint16_t>(std::max(0, tile_id)),
                         dirs[i].second);
    }
  }

  if (!connections_error_.empty()) {
    ImGui::TextDisabled(tr("Connections unavailable: %s"),
                        connections_error_.c_str());
    return;
  }
  if (!connections_.has_value()) {
    return;
  }

  const auto& res = *connections_;
  ImGui::TextDisabled(
      tr("Source screen: $%02X | Evaluated: %d | Rejected broken slots: %d"),
      res.source_map_id, res.candidates_evaluated, res.rejected_broken_slots);

  if (ImGui::BeginTable(
          "AnchorQuadTable", 6,
          ImGuiTableFlags_Borders | ImGuiTableFlags_SizingFixedFit)) {
    ImGui::TableSetupColumn("Quad");
    ImGui::TableSetupColumn("Sheet");
    ImGui::TableSetupColumn("Slot:CHR");
    ImGui::TableSetupColumn("Tile8");
    ImGui::TableSetupColumn("Pal/Flip");
    ImGui::TableSetupColumn("Type");
    ImGui::TableHeadersRow();
    for (int q = 0; q < 4; ++q) {
      const auto& cq = res.anchor_quadrants[q];
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::Text("%s", QuadLabel(q).c_str());
      ImGui::TableNextColumn();
      if (!cq.valid) {
        ImGui::TextDisabled("BROKEN");
      } else if (cq.sheet_id >= 0) {
        ImGui::Text("$%02X", cq.sheet_id);
      } else {
        ImGui::TextDisabled("--");
      }
      ImGui::TableNextColumn();
      ImGui::Text("s%d:%02d", cq.slot, cq.local_chr);
      ImGui::TableNextColumn();
      ImGui::Text("$%03X", cq.tile8_id);
      ImGui::TableNextColumn();
      ImGui::Text("p%d %s%s", cq.palette, cq.flip_x ? "X" : "-",
                  cq.flip_y ? "Y" : "-");
      ImGui::TableNextColumn();
      ImGui::Text("$%02X", cq.tile_type);
    }
    ImGui::EndTable();
  }

  ImGui::Separator();
  if (ImGui::BeginTable("ConnectionCandidateTable", 6,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_ScrollY,
                        ImVec2(0, 240))) {
    ImGui::TableSetupColumn("Tile16");
    ImGui::TableSetupColumn("Score");
    ImGui::TableSetupColumn("Seams (G/A/M)");
    ImGui::TableSetupColumn("EdgePx");
    ImGui::TableSetupColumn("Bonds");
    ImGui::TableSetupColumn("Select");
    ImGui::TableHeadersRow();
    for (size_t i = 0; i < res.candidates.size(); ++i) {
      const auto& c = res.candidates[i];
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::Text("$%03X%s", c.tile_id, c.is_page_override ? " (P)" : "");
      ImGui::TableNextColumn();
      ImGui::Text("%.1f", c.score);
      ImGui::TableNextColumn();
      ImGui::Text("%d / %d / %d", c.empirical_seam_count,
                  c.same_area_seam_count, c.same_map_seam_count);
      ImGui::TableNextColumn();
      ImGui::Text("%d/16", c.seam_pixel_matches);
      ImGui::TableNextColumn();
      ImGui::TextDisabled("%s", FormatBondBadges(c.bond_flags).c_str());
      ImGui::TableNextColumn();
      const bool can_select = actions && actions->select_tile16;
      {
        gui::DisabledScope disabled(!can_select);
        if (ImGui::SmallButton(
                absl::StrFormat("Use##conn_%zu_%u", i, c.tile_id).c_str())) {
          actions->select_tile16(static_cast<int>(c.tile_id));
        }
      }
    }
    ImGui::EndTable();
  }
}

}  // namespace yaze::editor
