#include "app/editor/overworld/panels/tile16_inventory_panel.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"

namespace yaze::editor {
namespace {

constexpr int kMaxTile16Id = zelda3::kNumTile16Individual - 1;

zelda3::Tile16SwapMode ModeFromIndex(int idx) {
  switch (idx) {
    case 1:
      return zelda3::Tile16SwapMode::kSwapDefinitionsOnly;
    case 2:
      return zelda3::Tile16SwapMode::kRemapReferences;
    case 3:
      return zelda3::Tile16SwapMode::kRelocate;
    case 0:
    default:
      return zelda3::Tile16SwapMode::kSwapBoth;
  }
}

zelda3::Tile16SwapScope ScopeFromIndex(int idx) {
  switch (idx) {
    case 0:
      return zelda3::Tile16SwapScope::kSingleMap;
    case 2:
      return zelda3::Tile16SwapScope::kAllWorlds;
    case 1:
    default:
      return zelda3::Tile16SwapScope::kWorld;
  }
}

}  // namespace

void Tile16InventoryPanel::Draw(bool* p_open) {
  (void)p_open;
  auto* editor = CurrentOverworldEditor();
  if (editor == nullptr || !editor->IsRomLoaded()) {
    ImGui::TextDisabled("%s", tr("Load a ROM to inspect Tile16 inventory."));
    return;
  }
  if (editor->is_lyra_preview()) {
    ImGui::TextDisabled("%s",
                        tr("Lyra preview: Tile16 inventory is read-only."));
    return;
  }
  if (!editor->overworld().is_loaded()) {
    ImGui::TextDisabled("%s", tr("Overworld is not loaded."));
    return;
  }

  // Consume optional prefill from Tile16 Selector context menu.
  if (auto prefill = editor->ConsumeTile16InventoryPrefillA();
      prefill.has_value()) {
    swap_tile_a_ = std::clamp(*prefill, 0, kMaxTile16Id);
    override_safety_guard_ = false;
    swap_feedback_.clear();
  }

  // Rebuild inventory only when usage generation, world, map, or catalog shifts.
  const auto& usage = editor->tile16_usage_snapshot();
  const int cur_world = editor->current_world_id();
  const int cur_map = editor->current_map_id();
  const bool oost_w1 = editor->overworld().HasWorld1Tile16Bank();
  const bool cat_loaded = editor->tile16_catalog() != nullptr;
  if (inventory_dirty_ || !report_.has_value() ||
      cached_usage_gen_ != usage.generation || cached_world_ != cur_world ||
      cached_map_ != cur_map || cached_oost_w1_ != oost_w1 ||
      cached_catalog_loaded_ != cat_loaded) {
    RebuildInventory(editor);
  }
  if (filter_dirty_ && report_.has_value()) {
    RebuildFilteredOrder();
  }

  DrawHeaderSummary(editor);
  ImGui::Separator();
  DrawFilterControls(editor);
  ImGui::Separator();
  DrawInventoryTable(editor);
  ImGui::Separator();
  DrawSwapTool(editor);
}

void Tile16InventoryPanel::RebuildInventory(OverworldEditor* editor) {
  report_.reset();
  report_error_.clear();

  zelda3::Tile16InventoryBuildOptions opts;
  opts.target_world = editor->current_world_id();
  opts.selected_map_id = editor->current_map_id();
  opts.catalog = editor->tile16_catalog();
  opts.external_pins = editor->CollectTile16PinSources();

  auto built = zelda3::BuildTile16Inventory(editor->overworld(), opts);
  if (!built.ok()) {
    report_error_ = std::string(built.status().message());
    filtered_indices_.clear();
  } else {
    report_ = std::move(*built);
    if (report_->catalog_loaded && catalog_path_buf_[0] == '\0') {
      std::snprintf(catalog_path_buf_, sizeof(catalog_path_buf_), "%s",
                    report_->catalog_path.c_str());
    }
  }

  cached_usage_gen_ = editor->tile16_usage_snapshot_generation();
  cached_world_ = editor->current_world_id();
  cached_map_ = editor->current_map_id();
  cached_oost_w1_ = editor->overworld().HasWorld1Tile16Bank();
  cached_catalog_loaded_ = editor->tile16_catalog() != nullptr;
  inventory_dirty_ = false;
  filter_dirty_ = true;
}

void Tile16InventoryPanel::RebuildFilteredOrder() {
  if (!report_.has_value()) {
    filtered_indices_.clear();
    filter_dirty_ = false;
    return;
  }
  query_.search_text = search_buf_;
  filtered_indices_ = zelda3::FilterAndSortTile16Inventory(*report_, query_);
  filter_dirty_ = false;
}

void Tile16InventoryPanel::DrawHeaderSummary(OverworldEditor* editor) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const int world = editor->current_world_id();
  const char* world_name =
      world == 0 ? "Light World"
                 : (world == 1 ? "Eon Abyss (DW)" : "Special World");
  const std::string bank_label =
      editor->overworld().Tile16BankLabelForWorld(world);

  ImGui::Text("%s %s", ICON_MD_STORAGE, world_name);
  ImGui::SameLine();
  const ImVec4 bank_color = editor->overworld().HasDedicatedWorldTile16(world)
                                ? gui::GetSuccessVec4()
                                : gui::ConvertColorToImVec4(theme.info);
  ImGui::TextColored(bank_color, "[%s]", bank_label.c_str());
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Refresh##Tile16InvRefresh"))) {
    editor->MarkTile16UsageDirty();
    inventory_dirty_ = true;
  }

  if (!report_error_.empty()) {
    ImGui::TextColored(gui::GetErrorVec4(), "%s", report_error_.c_str());
    return;
  }
  if (!report_.has_value()) {
    return;
  }

  const auto& r = *report_;
  ImGui::TextDisabled(
      "Used: %d  |  Unused (0-ref): %d  |  1-Use: %d  |  Pinned: %d",
      r.used_tiles, r.unused_tiles, r.single_use_tiles, r.pinned_tiles);
  ImGui::SameLine();
  if (r.portal_64_tiles > 0) {
    ImGui::TextColored(gui::ConvertColorToImVec4(theme.accent), "  $64:%d",
                       r.portal_64_tiles);
    ImGui::SameLine();
  }
  if (r.minish_65_tiles > 0) {
    ImGui::TextColored(gui::GetWarningVec4(), "  $65:%d", r.minish_65_tiles);
  } else {
    ImGui::NewLine();
  }

  // Optional catalog loader row
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 110.0f);
  ImGui::InputTextWithHint("##Tile16CatalogPath",
                           tr("abyss_tile16_catalog.json path (auto-detected)"),
                           catalog_path_buf_, sizeof(catalog_path_buf_));
  ImGui::SameLine();
  if (ImGui::Button(tr("Load JSON##LoadCatalogBtn"))) {
    if (catalog_path_buf_[0] != '\0') {
      auto status = editor->LoadTile16Catalog(catalog_path_buf_);
      if (status.ok()) {
        catalog_status_ = "Loaded catalog";
        inventory_dirty_ = true;
      } else {
        catalog_status_ = std::string(status.message());
      }
    }
  }
  if (!catalog_status_.empty()) {
    ImGui::TextDisabled("%s", catalog_status_.c_str());
  } else if (r.catalog_loaded) {
    ImGui::TextDisabled("Catalog active: %d tagged tiles",
                        r.catalog_matched_tiles);
  }
}

void Tile16InventoryPanel::DrawFilterControls(OverworldEditor* editor) {
  (void)editor;
  const float avail = ImGui::GetContentRegionAvail().x;
  const float third = std::max(90.0f, (avail - 16.0f) / 3.0f);

  // Row 1: Scope | Sort | Usage
  const char* scope_items[] = {"Global", "Light World", "Eon Abyss (DW)",
                               "Special World", "Current Map"};
  int scope_idx = static_cast<int>(query_.scope);
  ImGui::SetNextItemWidth(third);
  if (ImGui::Combo("##InvScope", &scope_idx, scope_items,
                   IM_ARRAYSIZE(scope_items))) {
    query_.scope = static_cast<zelda3::Tile16InventoryScope>(scope_idx);
    filter_dirty_ = true;
  }
  ImGui::SameLine();

  const char* sort_items[] = {"Freq High -> Low", "Freq Low -> High",
                              "Unused (0-ref) First", "Tile ID"};
  int sort_idx = static_cast<int>(query_.sort);
  ImGui::SetNextItemWidth(third);
  if (ImGui::Combo("##InvSort", &sort_idx, sort_items,
                   IM_ARRAYSIZE(sort_items))) {
    query_.sort = static_cast<zelda3::Tile16InventorySort>(sort_idx);
    filter_dirty_ = true;
  }
  ImGui::SameLine();

  const char* usage_items[] = {"All Usage", "Used (>0)", "Unused (0-ref)",
                               "Single-Use (1)"};
  int usage_idx = static_cast<int>(query_.usage);
  ImGui::SetNextItemWidth(third);
  if (ImGui::Combo("##InvUsage", &usage_idx, usage_items,
                   IM_ARRAYSIZE(usage_items))) {
    query_.usage = static_cast<zelda3::Tile16InventoryUsageFilter>(usage_idx);
    filter_dirty_ = true;
  }

  // Row 2: Category | Hazard | Pin
  ImGui::SetNextItemWidth(third);
  const char* cat_preview =
      query_.category.empty() ? "All Categories" : query_.category.c_str();
  if (ImGui::BeginCombo("##InvCategory", cat_preview)) {
    if (ImGui::Selectable("All Categories", query_.category.empty())) {
      query_.category.clear();
      filter_dirty_ = true;
    }
    if (report_.has_value()) {
      for (const auto& cat : report_->available_categories) {
        const bool selected = (query_.category == cat);
        const int cnt = report_->category_counts.at(cat);
        const std::string item = absl::StrFormat("%s (%d)", cat, cnt);
        if (ImGui::Selectable(item.c_str(), selected)) {
          query_.category = cat;
          filter_dirty_ = true;
        }
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();

  const char* hazard_items[] = {"All Hazards", "Any Hazard ($64/$65)",
                                "$64 Portal Only", "$65 Minish Only",
                                "Clean Only"};
  int hazard_idx = static_cast<int>(query_.hazard);
  ImGui::SetNextItemWidth(third);
  if (ImGui::Combo("##InvHazard", &hazard_idx, hazard_items,
                   IM_ARRAYSIZE(hazard_items))) {
    query_.hazard = static_cast<zelda3::Tile16HazardFilter>(hazard_idx);
    filter_dirty_ = true;
  }
  ImGui::SameLine();

  const char* pin_items[] = {"All Pins", "ASM-Pinned Only", "Unpinned Only"};
  int pin_idx = static_cast<int>(query_.pin);
  ImGui::SetNextItemWidth(third);
  if (ImGui::Combo("##InvPins", &pin_idx, pin_items, IM_ARRAYSIZE(pin_items))) {
    query_.pin = static_cast<zelda3::Tile16PinFilter>(pin_idx);
    filter_dirty_ = true;
  }

  // Row 3: Search + match counter
  ImGui::SetNextItemWidth(avail - 110.0f);
  if (ImGui::InputTextWithHint("##InvSearch",
                               tr("Search ID (0x330), label, category, pin..."),
                               search_buf_, sizeof(search_buf_))) {
    filter_dirty_ = true;
  }
  ImGui::SameLine();
  ImGui::TextDisabled("%zu shown", filtered_indices_.size());
}

void Tile16InventoryPanel::DrawInventoryTable(OverworldEditor* editor) {
  if (!report_.has_value()) {
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const float table_height =
      std::max(160.0f, ImGui::GetContentRegionAvail().y - 235.0f);

  const ImGuiTableFlags flags =
      ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
      ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY |
      ImGuiTableFlags_SizingStretchProp;
  if (!ImGui::BeginTable("##Tile16InventoryTable", 7, flags,
                         ImVec2(0.0f, table_height))) {
    return;
  }
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed, 54.0f);
  ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthStretch, 1.3f);
  ImGui::TableSetupColumn("Category", ImGuiTableColumnFlags_WidthStretch, 0.9f);
  ImGui::TableSetupColumn("Refs", ImGuiTableColumnFlags_WidthFixed, 46.0f);
  ImGui::TableSetupColumn("LW/DW/SW", ImGuiTableColumnFlags_WidthFixed, 88.0f);
  ImGui::TableSetupColumn("Badges", ImGuiTableColumnFlags_WidthFixed, 82.0f);
  ImGui::TableSetupColumn("Swap", ImGuiTableColumnFlags_WidthFixed, 76.0f);
  ImGui::TableHeadersRow();

  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(filtered_indices_.size()));
  while (clipper.Step()) {
    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
      const auto& e = report_->entries[filtered_indices_[row]];
      const bool is_selected = (editor->current_tile16_id() == e.tile_id);

      ImGui::TableNextRow();
      ImGui::PushID(static_cast<int>(e.tile_id));

      // Col 0: Hex ID selectable
      ImGui::TableSetColumnIndex(0);
      const std::string id_str = absl::StrFormat("0x%03X", e.tile_id);
      if (ImGui::Selectable(id_str.c_str(), is_selected,
                            ImGuiSelectableFlags_SpanAllColumns |
                                ImGuiSelectableFlags_AllowOverlap)) {
        editor->RequestTile16Selection(e.tile_id);
      }
      if (ImGui::IsItemHovered() && !e.top_maps.empty()) {
        std::vector<std::string> map_tags;
        for (const auto& [mid, cnt] : e.top_maps) {
          map_tags.push_back(absl::StrFormat("$%02X(%d)", mid, cnt));
        }
        ImGui::SetTooltip(
            "Top maps: %s\nTileTypes: %02X %02X %02X %02X%s",
            absl::StrJoin(map_tags, ", ").c_str(), e.tile_types[0],
            e.tile_types[1], e.tile_types[2], e.tile_types[3],
            e.pin_sources.empty()
                ? ""
                : ("\nPins: " + absl::StrJoin(e.pin_sources, ", ")).c_str());
      }

      // Col 1: Label
      ImGui::TableSetColumnIndex(1);
      ImGui::TextUnformatted(e.label.c_str());

      // Col 2: Category
      ImGui::TableSetColumnIndex(2);
      ImGui::TextDisabled("%s", e.category.c_str());

      // Col 3: Scoped count
      ImGui::TableSetColumnIndex(3);
      const int scoped = e.CountForScope(query_.scope);
      if (scoped == 0) {
        ImGui::TextDisabled("0");
      } else {
        ImGui::Text("%d", scoped);
      }

      // Col 4: Per-world breakdown
      ImGui::TableSetColumnIndex(4);
      ImGui::TextDisabled("%d/%d/%d", e.world_counts[0], e.world_counts[1],
                          e.world_counts[2]);

      // Col 5: Hazard & ASM-pin badges
      ImGui::TableSetColumnIndex(5);
      bool any_badge = false;
      if (e.hazard_portal_64) {
        ImGui::TextColored(gui::ConvertColorToImVec4(theme.accent), "$64");
        any_badge = true;
      }
      if (e.hazard_minish_65) {
        if (any_badge)
          ImGui::SameLine();
        ImGui::TextColored(gui::GetWarningVec4(),
                           e.hazard_minish_mixed ? "$65*" : "$65");
        any_badge = true;
      }
      if (e.asm_pinned) {
        if (any_badge)
          ImGui::SameLine();
        ImGui::TextColored(gui::GetErrorVec4(), "PIN");
        any_badge = true;
      }
      if (!any_badge) {
        ImGui::TextDisabled("-");
      }

      // Col 6: Quick assign to Swap A / B
      ImGui::TableSetColumnIndex(6);
      if (ImGui::SmallButton("A##SetA")) {
        swap_tile_a_ = e.tile_id;
        override_safety_guard_ = false;
      }
      ImGui::SameLine();
      if (ImGui::SmallButton("B##SetB")) {
        swap_tile_b_ = e.tile_id;
        override_safety_guard_ = false;
      }

      ImGui::PopID();
    }
  }
  ImGui::EndTable();
}

void Tile16InventoryPanel::DrawSwapTool(OverworldEditor* editor) {
  ImGui::Text("%s %s", ICON_MD_SWAP_HORIZ,
              tr("Safe Tile16 Swap / Replace / Relocate"));

  // Source A & Target B inputs
  ImGui::SetNextItemWidth(76.0f);
  if (ImGui::InputInt("A (hex)##SwapA", &swap_tile_a_, 0, 0,
                      ImGuiInputTextFlags_CharsHexadecimal)) {
    swap_tile_a_ = std::clamp(swap_tile_a_, 0, kMaxTile16Id);
    override_safety_guard_ = false;
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Sel##SwapASel"))) {
    swap_tile_a_ = std::clamp(editor->current_tile16_id(), 0, kMaxTile16Id);
    override_safety_guard_ = false;
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(76.0f);
  if (ImGui::InputInt("B (hex)##SwapB", &swap_tile_b_, 0, 0,
                      ImGuiInputTextFlags_CharsHexadecimal)) {
    swap_tile_b_ = std::clamp(swap_tile_b_, 0, kMaxTile16Id);
    override_safety_guard_ = false;
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Sel##SwapBSel"))) {
    swap_tile_b_ = std::clamp(editor->current_tile16_id(), 0, kMaxTile16Id);
    override_safety_guard_ = false;
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Unused##SwapBUnused"))) {
    if (auto unused =
            FindNextUnusedTile16(editor->tile16_usage_snapshot(), swap_tile_b_);
        unused.has_value()) {
      swap_tile_b_ = *unused;
      override_safety_guard_ = false;
    }
  }

  // Mode & Scope row
  const char* mode_items[] = {
      "Swap A <-> B (Defs + Map Refs)", "Swap Definitions Only (A <-> B)",
      "Remap References Only (A -> B)", "Relocate (Copy Def A->B + Remap)"};
  ImGui::SetNextItemWidth(240.0f);
  if (ImGui::Combo("##SwapMode", &swap_mode_idx_, mode_items,
                   IM_ARRAYSIZE(mode_items))) {
    override_safety_guard_ = false;
  }
  ImGui::SameLine();

  const char* scope_items[] = {"Current Map", "Current World", "All Worlds"};
  ImGui::SetNextItemWidth(130.0f);
  if (ImGui::Combo("##SwapScope", &swap_scope_idx_, scope_items,
                   IM_ARRAYSIZE(scope_items))) {
    override_safety_guard_ = false;
  }

  if (swap_mode_idx_ == 3) {
    ImGui::Checkbox(tr("Clear source Tile16 A after relocate"),
                    &clear_source_on_relocate_);
  }

  // Build live preview request
  zelda3::Tile16SwapRequest req;
  req.tile_a = static_cast<uint16_t>(std::clamp(swap_tile_a_, 0, kMaxTile16Id));
  req.tile_b = static_cast<uint16_t>(std::clamp(swap_tile_b_, 0, kMaxTile16Id));
  req.mode = ModeFromIndex(swap_mode_idx_);
  req.scope = ScopeFromIndex(swap_scope_idx_);
  req.target_world = editor->current_world_id();
  req.target_map_id = editor->current_map_id();
  req.clear_source_on_relocate = clear_source_on_relocate_;
  req.allow_pinned = override_safety_guard_;
  req.allow_overwrite_used_target = override_safety_guard_;
  req.catalog = editor->tile16_catalog();
  req.external_pins = editor->CollectTile16PinSources();

  auto preview_or = zelda3::PreviewTile16Swap(editor->overworld(), req);
  if (!preview_or.ok()) {
    ImGui::TextColored(gui::GetWarningVec4(), "%s",
                       std::string(preview_or.status().message()).c_str());
    return;
  }
  const auto& preview = *preview_or;

  ImGui::TextDisabled(
      "Impact (%s): A=%d cells, B=%d cells (%d total across %zu maps)",
      preview.target_bank_label.c_str(), preview.affected_a_cells,
      preview.affected_b_cells, preview.total_affected_cells,
      preview.affected_maps.size());

  for (const auto& warn : preview.warnings) {
    ImGui::TextColored(gui::GetWarningVec4(), "%s %s", ICON_MD_WARNING,
                       warn.c_str());
  }

  if (preview.requires_force) {
    ImGui::Checkbox(tr("Override ASM-pin / overwrite safety guard"),
                    &override_safety_guard_);
  }

  const bool can_apply = !preview.requires_force || override_safety_guard_;
  ImGui::BeginDisabled(!can_apply);
  if (ImGui::Button(tr("Apply (Undoable)##ApplyTile16Swap"))) {
    req.allow_pinned = override_safety_guard_;
    req.allow_overwrite_used_target = override_safety_guard_;
    auto status = editor->ApplyUndoableTile16Swap(req);
    if (status.ok()) {
      swap_feedback_ = absl::StrFormat(
          "Applied %s: 0x%03X / 0x%03X (%d cells). Cmd/Ctrl+Z to undo.",
          zelda3::Tile16SwapModeName(req.mode), req.tile_a, req.tile_b,
          preview.total_affected_cells);
      swap_feedback_is_error_ = false;
      override_safety_guard_ = false;
      inventory_dirty_ = true;
    } else {
      swap_feedback_ = std::string(status.message());
      swap_feedback_is_error_ = true;
    }
  }
  ImGui::EndDisabled();

  if (!swap_feedback_.empty()) {
    ImGui::SameLine();
    ImGui::TextColored(
        swap_feedback_is_error_ ? gui::GetErrorVec4() : gui::GetSuccessVec4(),
        "%s", swap_feedback_.c_str());
  }
}

REGISTER_PANEL(Tile16InventoryPanel);

}  // namespace yaze::editor
