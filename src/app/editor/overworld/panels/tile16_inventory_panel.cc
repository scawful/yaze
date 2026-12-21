#include "app/editor/overworld/panels/tile16_inventory_panel.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "zelda3/overworld/tile16_reuse_analyzer.h"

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
    case 4:
      return zelda3::Tile16SwapMode::kReplaceOnPage;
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
    if (editor->overworld().descriptor_layout().revision == 5 &&
        editor->current_map_id() >= 0x80) {
      swap_mode_idx_ = 4;
      swap_scope_idx_ = 0;
    }
    swap_feedback_.clear();
    swap_section_open_requested_ = true;
  }

  // Rebuild inventory only when usage generation, world, map, or catalog shifts.
  const auto& usage = editor->tile16_usage_snapshot();
  const int cur_world = editor->current_world_id();
  const int cur_map = editor->current_map_id();
  const bool oost_w1 = editor->overworld().HasWorld1Tile16Bank();
  const bool oost_w2 = editor->overworld().HasWorld2Tile16Bank();
  const bool cat_loaded = editor->tile16_catalog() != nullptr;
  const bool terrain_loaded = editor->terrain_catalog() != nullptr;
  if (inventory_dirty_ || !report_.has_value() ||
      cached_usage_gen_ != usage.generation || cached_world_ != cur_world ||
      cached_map_ != cur_map || cached_oost_w1_ != oost_w1 ||
      cached_oost_w2_ != oost_w2 || cached_catalog_loaded_ != cat_loaded ||
      cached_terrain_loaded_ != terrain_loaded) {
    RebuildInventory(editor);
  }
  if (filter_dirty_ && report_.has_value()) {
    RebuildFilteredOrder();
  }

  DrawHeaderSummary(editor);
  DrawFilterControls(editor);

  // Keep search and the tile list reachable without opening a tool.
  if (swap_section_open_requested_) {
    swap_section_open_ = true;
    duplicates_section_open_ = label_section_open_ = false;
    swap_section_open_requested_ = false;
  }
  const auto& style = ImGui::GetStyle();
  const float right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  auto tool = [&](const char* label, bool& active, bool first = false) {
    const float w =
        ImGui::CalcTextSize(label, nullptr, true).x + 2 * style.FramePadding.x;
    if (!first &&
        ImGui::GetItemRectMax().x + style.ItemInnerSpacing.x + w <= right)
      ImGui::SameLine(0, style.ItemInnerSpacing.x);
    std::optional<gui::StyleColorGuard> highlight;
    if (active)
      highlight.emplace(ImGuiCol_Button,
                        ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    if (ImGui::SmallButton(label)) {
      const bool open = !active;
      swap_section_open_ = duplicates_section_open_ = label_section_open_ =
          false;
      active = open;
    }
  };
  const bool compact = ImGui::GetContentRegionAvail().x < gui::ScaledPx(430.0f);
  tool(compact ? tr("Swap###Tile16SwapTool")
               : tr("Swap / Replace / Relocate###Tile16SwapTool"),
       swap_section_open_, true);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Swap, replace or relocate $%03X / $%03X", swap_tile_a_,
                      swap_tile_b_);
  tool(tr("Tags##InvLabels"), label_section_open_);
  if (report_) {
    const auto label = absl::StrFormat("Duplicates (%zu)###InvDupes",
                                       report_->duplicate_groups.size());
    tool(label.c_str(), duplicates_section_open_);
  }
  if (swap_section_open_)
    DrawSwapTool(editor);
  else if (label_section_open_)
    DrawMaterialLabelEditor(editor);
  else if (duplicates_section_open_ && report_) {
    // Long reports scroll separately so they cannot displace the inventory.
    const float height =
        std::clamp(ImGui::GetContentRegionAvail().y * 0.4f,
                   gui::ScaledPx(80.0f), gui::ScaledPx(240.0f));
    if (ImGui::BeginChild("##InventoryDuplicates", ImVec2(0, height)))
      DrawDuplicatesSection(editor);
    ImGui::EndChild();
  }
  DrawInventoryTable(editor);
}

void Tile16InventoryPanel::RebuildInventory(OverworldEditor* editor) {
  report_.reset();
  report_error_.clear();

  std::map<int, core::TerrainTileAnnotation> terrain_index;
  if (const auto* terrain = editor->terrain_catalog()) {
    terrain_index = terrain->IndexByTileId();
  }

  zelda3::Tile16InventoryBuildOptions opts;
  opts.target_world = editor->current_world_id();
  opts.selected_map_id = editor->current_map_id();
  opts.catalog = editor->tile16_catalog();
  opts.external_pins = editor->CollectTile16PinSources();
  opts.terrain_by_tile = terrain_index.empty() ? nullptr : &terrain_index;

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

    // Attach per-map pixel duplicates for the current map when possible.
    zelda3::Tile16ReuseAuditOptions reuse_opts;
    reuse_opts.map_id = editor->current_map_id();
    for (const auto& [id, sources] : opts.external_pins) {
      (void)sources;
      reuse_opts.protected_ids.insert(id);
    }
    if (auto reuse = zelda3::AnalyzeOverworldMapTile16Reuse(editor->overworld(),
                                                            reuse_opts);
        reuse.ok()) {
      std::vector<zelda3::Tile16DuplicateGroupSummary> summaries;
      summaries.reserve(reuse->duplicate_groups.size());
      for (const auto& group : reuse->duplicate_groups) {
        zelda3::Tile16DuplicateGroupSummary summary;
        summary.canonical_id = group.canonical_id;
        summary.same_tile_types = group.same_tile_types;
        summary.member_ids = group.member_ids;
        summary.retireable_ids = group.retireable_ids;
        summaries.push_back(std::move(summary));
      }
      zelda3::AttachTile16DuplicateSummaries(&*report_, std::move(summaries));
    }
  }

  cached_usage_gen_ = editor->tile16_usage_snapshot_generation();
  cached_world_ = editor->current_world_id();
  cached_map_ = editor->current_map_id();
  cached_oost_w1_ = editor->overworld().HasWorld1Tile16Bank();
  cached_oost_w2_ = editor->overworld().HasWorld2Tile16Bank();
  cached_catalog_loaded_ = editor->tile16_catalog() != nullptr;
  cached_terrain_loaded_ = editor->terrain_catalog() != nullptr;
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

int Tile16InventoryPanel::CountActiveAdvancedFilters() const {
  const zelda3::Tile16InventoryQuery defaults;
  int active = 0;
  if (query_.scope != defaults.scope) {
    ++active;
  }
  if (query_.sort != defaults.sort) {
    ++active;
  }
  if (!query_.category.empty()) {
    ++active;
  }
  if (query_.hazard != defaults.hazard) {
    ++active;
  }
  if (query_.pin != defaults.pin) {
    ++active;
  }
  if (!query_.material_tag.empty()) {
    ++active;
  }
  if (query_.duplicates != defaults.duplicates) {
    ++active;
  }
  return active;
}

void Tile16InventoryPanel::DrawHeaderSummary(OverworldEditor* editor) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImGuiStyle& style = ImGui::GetStyle();
  const int world = editor->current_world_id();
  const char* world_name =
      world == 0 ? "Light World"
                 : (world == 1 ? "Eon Abyss (DW)" : "Special World");
  const std::string bank_label =
      editor->overworld().Tile16BankLabelForWorld(world);

  const float header_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const auto inline_if_fits = [&](float width) {
    if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + width <= header_right)
      ImGui::SameLine();
  };
  ImGui::Text("%s %s", ICON_MD_STORAGE, world_name);
  inline_if_fits(ImGui::CalcTextSize(bank_label.c_str()).x +
                 ImGui::CalcTextSize("[]").x);
  const bool dedicated = editor->overworld().HasDedicatedWorldTile16(world);
  const bool shared_special =
      world == 2 && !dedicated && editor->overworld().oost_header().has_value();
  const ImVec4 bank_color =
      dedicated ? gui::GetSuccessVec4()
                : (shared_special ? gui::GetWarningVec4()
                                  : gui::ConvertColorToImVec4(theme.info));
  ImGui::TextColored(bank_color, "[%s]", bank_label.c_str());
  if (shared_special && ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Special World shares the Light World Tile16 bank.\n"
        "Activate OOST World-2 on the ROM to give Special its own 4096 IDs.");
  }

  const char* details_lbl = tr("Details##Tile16InvDetails");
  const char* refresh_lbl = tr("Refresh##Tile16InvRefresh");
  const float controls_w =
      ImGui::CalcTextSize("Details").x + ImGui::CalcTextSize("Refresh").x +
      style.FramePadding.x * 4.0f + style.ItemSpacing.x * 2.0f;
  inline_if_fits(controls_w);
  {
    std::optional<gui::StyleColorGuard> active_guard;
    if (show_details_) {
      active_guard.emplace(ImGuiCol_Button,
                           ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    }
    if (ImGui::SmallButton(details_lbl)) {
      show_details_ = !show_details_;
    }
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(refresh_lbl)) {
    editor->LoadTile16Protection();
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
  if (shared_special) {
    ImGui::TextColored(gui::GetWarningVec4(),
                       "%s Special uses shared LW bank (World-2 inactive)",
                       ICON_MD_WARNING);
  }
  if (!show_details_) {
    const bool tight = r.unused_tiles < 400;
    if (tight) {
      ImGui::TextColored(gui::GetWarningVec4(), "Used: %d · Free: %d",
                         r.used_tiles, r.unused_tiles);
    } else {
      ImGui::TextDisabled("Used: %d · Free: %d", r.used_tiles, r.unused_tiles);
    }
    if (r.portal_64_tiles > 0) {
      inline_if_fits(ImGui::CalcTextSize("$64:4096").x);
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.accent), "$64:%d",
                         r.portal_64_tiles);
    }
    if (r.minish_65_tiles > 0) {
      inline_if_fits(ImGui::CalcTextSize("$65:4096").x);
      ImGui::TextColored(gui::GetWarningVec4(), "$65:%d", r.minish_65_tiles);
    }
    return;
  }

  {
    const bool tight = r.unused_tiles < 400;
    const ImVec4 count_color =
        tight ? gui::GetWarningVec4() : gui::GetTextSecondaryVec4();
    ImGui::TextColored(
        count_color,
        "Used: %d  |  Unused (0-ref): %d  |  1-Use: %d  |  Pinned: %d",
        r.used_tiles, r.unused_tiles, r.single_use_tiles, r.pinned_tiles);
  }
  if (r.portal_64_tiles > 0) {
    ImGui::SameLine();
    ImGui::TextColored(gui::ConvertColorToImVec4(theme.accent), "  $64:%d",
                       r.portal_64_tiles);
  }
  if (r.minish_65_tiles > 0) {
    ImGui::SameLine();
    ImGui::TextColored(gui::GetWarningVec4(), "  $65:%d", r.minish_65_tiles);
  }

  // A cliff search is independent of cloning the currently selected tile.
  if (auto* toast = editor->dependencies_.toast_manager;
      toast && ImGui::SmallButton(tr("Find cliff tiles on this map"))) {
    zelda3::Tile16ReuseAuditOptions opts;
    opts.map_id = editor->current_map_id();
    opts.find_for_map = true;
    opts.role = zelda3::Tile16Role::kCliff;
    opts.max_candidates = 6;
    for (const auto& entry : editor->CollectTile16PinSources())
      opts.protected_ids.insert(entry.first);
    const auto reuse =
        zelda3::AnalyzeOverworldMapTile16Reuse(editor->overworld(), opts);
    if (!reuse.ok()) {
      toast->Show(std::string(reuse.status().message()), ToastType::kError);
    } else {
      std::vector<std::string> ids;
      for (const auto& candidate : reuse->role_candidates) {
        ids.push_back(absl::StrFormat("$%03X", candidate.tile_id));
        if (ids.size() == 3)
          break;
      }
      toast->Show(
          absl::StrFormat("Map $%02X cliff candidates: %s", opts.map_id,
                          ids.empty() ? "none" : absl::StrJoin(ids, ", ")),
          ToastType::kInfo);
    }
  }

  // Optional catalog loader row (tucked under Details)
  const char* load_label = tr("Load JSON##LoadCatalogBtn");
  const float load_btn_w = ImGui::CalcTextSize("Load JSON").x +
                           style.FramePadding.x * 2.0f + style.ItemSpacing.x;
  ImGui::SetNextItemWidth(std::max(
      gui::ScaledPx(120.0f), ImGui::GetContentRegionAvail().x - load_btn_w));
  ImGui::InputTextWithHint("##Tile16CatalogPath",
                           tr("abyss_tile16_catalog.json path (auto-detected)"),
                           catalog_path_buf_, sizeof(catalog_path_buf_));
  ImGui::SameLine();
  if (ImGui::Button(load_label)) {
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
  const ImGuiStyle& style = ImGui::GetStyle();
  const float avail = ImGui::GetContentRegionAvail().x;

  // Immediate row: Usage filter + Search + count + More Filters toggle
  const char* usage_items[] = {"All Usage", "Used (>0)", "Unused (0-ref)",
                               "Single-Use (1)"};
  float usage_w = gui::ScaledPx(112.0f);
  for (const char* item : usage_items) {
    usage_w = std::max(usage_w, ImGui::CalcTextSize(item).x +
                                    style.FramePadding.x * 2.0f +
                                    ImGui::GetFrameHeight());
  }
  usage_w = std::min(usage_w, std::max(gui::ScaledPx(96.0f), avail * 0.36f));

  const int active_adv = CountActiveAdvancedFilters();
  const std::string filters_btn_lbl =
      active_adv > 0
          ? absl::StrFormat("Filters (%d)##InvMoreFiltersBtn", active_adv)
          : std::string("Filters##InvMoreFiltersBtn");
  const std::string shown_lbl =
      absl::StrFormat("%zu shown", filtered_indices_.size());
  const float tail_w =
      ImGui::CalcTextSize(shown_lbl.c_str()).x +
      ImGui::CalcTextSize(active_adv > 0 ? "Filters (5)" : "Filters").x +
      style.FramePadding.x * 2.0f + style.ItemSpacing.x * 3.0f;

  int usage_idx = static_cast<int>(query_.usage);
  ImGui::SetNextItemWidth(usage_w);
  if (ImGui::Combo("##InvUsage", &usage_idx, usage_items,
                   IM_ARRAYSIZE(usage_items))) {
    query_.usage = static_cast<zelda3::Tile16InventoryUsageFilter>(usage_idx);
    filter_dirty_ = true;
  }

  ImGui::SameLine();
  const float search_min = gui::ScaledPx(110.0f);
  if (ImGui::GetContentRegionAvail().x < search_min + tail_w) {
    ImGui::NewLine();
  }
  ImGui::SetNextItemWidth(
      std::max(search_min, ImGui::GetContentRegionAvail().x - tail_w));
  if (editor->ConsumeTile16InventorySearchFocus()) {
    ImGui::SetKeyboardFocusHere();
  }
  if (ImGui::InputTextWithHint("##InvSearch", tr("ID, label or tag"),
                               search_buf_, sizeof(search_buf_))) {
    filter_dirty_ = true;
  }
  if (search_buf_[0] != '\0' && ImGui::IsItemActive() &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
    search_buf_[0] = '\0';
    filter_dirty_ = true;
  }
  ImGui::SameLine();
  ImGui::TextDisabled("%s", shown_lbl.c_str());
  ImGui::SameLine();
  {
    std::optional<gui::StyleColorGuard> active_guard;
    if (show_more_filters_ || active_adv > 0) {
      active_guard.emplace(ImGuiCol_Button,
                           ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    }
    if (ImGui::SmallButton(filters_btn_lbl.c_str())) {
      show_more_filters_ = !show_more_filters_;
    }
  }

  if (!show_more_filters_) {
    return;
  }

  const int filter_cols = avail >= gui::ScaledPx(420.0f)
                              ? 3
                              : (avail >= gui::ScaledPx(240.0f) ? 2 : 1);
  if (ImGui::BeginTable("##InvAdvancedFiltersGrid", filter_cols,
                        ImGuiTableFlags_SizingStretchSame)) {
    const char* scope_items[] = {"Global", "Light World", "Eon Abyss (DW)",
                                 "Special World", "Current Map"};
    const char* sort_items[] = {"Freq High -> Low", "Freq Low -> High",
                                "Unused (0-ref) First", "Tile ID"};
    const char* hazard_items[] = {"All Hazards", "Any Hazard ($64/$65)",
                                  "$64 Portal Only", "$65 Minish Only",
                                  "Clean Only"};
    const char* pin_items[] = {"All Pins", "ASM-Pinned Only", "Unpinned Only"};

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    int scope_idx = static_cast<int>(query_.scope);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##InvScope", &scope_idx, scope_items,
                     IM_ARRAYSIZE(scope_items))) {
      query_.scope = static_cast<zelda3::Tile16InventoryScope>(scope_idx);
      filter_dirty_ = true;
    }

    ImGui::TableNextColumn();
    int sort_idx = static_cast<int>(query_.sort);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##InvSort", &sort_idx, sort_items,
                     IM_ARRAYSIZE(sort_items))) {
      query_.sort = static_cast<zelda3::Tile16InventorySort>(sort_idx);
      filter_dirty_ = true;
    }

    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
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

    ImGui::TableNextColumn();
    int hazard_idx = static_cast<int>(query_.hazard);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##InvHazard", &hazard_idx, hazard_items,
                     IM_ARRAYSIZE(hazard_items))) {
      query_.hazard = static_cast<zelda3::Tile16HazardFilter>(hazard_idx);
      filter_dirty_ = true;
    }

    ImGui::TableNextColumn();
    int pin_idx = static_cast<int>(query_.pin);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##InvPins", &pin_idx, pin_items,
                     IM_ARRAYSIZE(pin_items))) {
      query_.pin = static_cast<zelda3::Tile16PinFilter>(pin_idx);
      filter_dirty_ = true;
    }

    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
    const char* tag_preview = query_.material_tag.empty()
                                  ? "All Material Tags"
                                  : query_.material_tag.c_str();
    if (ImGui::BeginCombo("##InvMaterialTag", tag_preview)) {
      if (ImGui::Selectable("All Material Tags", query_.material_tag.empty())) {
        query_.material_tag.clear();
        filter_dirty_ = true;
      }
      if (report_.has_value()) {
        for (const auto& tag : report_->available_material_tags) {
          const bool selected = (query_.material_tag == tag);
          const int cnt = report_->material_tag_counts.at(tag);
          const std::string item = absl::StrFormat("%s (%d)", tag, cnt);
          if (ImGui::Selectable(item.c_str(), selected)) {
            query_.material_tag = tag;
            filter_dirty_ = true;
          }
        }
      }
      ImGui::EndCombo();
    }

    ImGui::TableNextColumn();
    const char* dupe_items[] = {"All Tiles", "Duplicates Only",
                                "Retireable Dupes"};
    int dupe_idx = static_cast<int>(query_.duplicates);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##InvDuplicates", &dupe_idx, dupe_items,
                     IM_ARRAYSIZE(dupe_items))) {
      query_.duplicates = static_cast<zelda3::Tile16DuplicateFilter>(dupe_idx);
      filter_dirty_ = true;
    }

    if (active_adv > 0 || search_buf_[0] != '\0' ||
        query_.usage != zelda3::Tile16InventoryUsageFilter::kAll) {
      ImGui::TableNextColumn();
      if (ImGui::Button(tr("Reset Filters##InvResetFilters"),
                        ImVec2(-FLT_MIN, 0.0f))) {
        query_ = {};
        search_buf_[0] = '\0';
        filter_dirty_ = true;
      }
    }
    ImGui::EndTable();
  }
}

void Tile16InventoryPanel::DrawInventoryTable(OverworldEditor* editor) {
  if (!report_.has_value()) {
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImGuiStyle& style = ImGui::GetStyle();
  const float cell_pad = style.CellPadding.x * 2.0f;
  const float table_height =
      std::max(gui::ScaledPx(160.0f), ImGui::GetContentRegionAvail().y);

  const int col_count = show_details_ ? 7 : 4;
  const ImGuiTableFlags flags =
      ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
      ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY |
      ImGuiTableFlags_SizingStretchProp;
  if (!ImGui::BeginTable("##Tile16InventoryTable", col_count, flags,
                         ImVec2(0.0f, table_height))) {
    return;
  }
  ImGui::TableSetupScrollFreeze(0, 1);
  const float id_col_w =
      std::max(gui::ScaledPx(54.0f), ImGui::CalcTextSize("0x3FF").x + cell_pad);
  const float refs_col_w =
      std::max(gui::ScaledPx(46.0f), ImGui::CalcTextSize("9999").x + cell_pad);
  const float flags_col_w = std::max(
      gui::ScaledPx(82.0f), ImGui::CalcTextSize("$64 $65* PIN").x + cell_pad);
  if (show_details_) {
    const float world_col_w = std::max(
        gui::ScaledPx(88.0f), ImGui::CalcTextSize("999/999/999").x + cell_pad);
    const float swap_col_w = std::max(
        gui::ScaledPx(76.0f),
        ImGui::CalcTextSize("A").x + ImGui::CalcTextSize("B").x +
            style.FramePadding.x * 4.0f + style.ItemSpacing.x + cell_pad);
    ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed, id_col_w);
    ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthStretch, 1.3f);
    ImGui::TableSetupColumn("Category", ImGuiTableColumnFlags_WidthStretch,
                            0.9f);
    ImGui::TableSetupColumn("Refs", ImGuiTableColumnFlags_WidthFixed,
                            refs_col_w);
    ImGui::TableSetupColumn("LW/DW/SW", ImGuiTableColumnFlags_WidthFixed,
                            world_col_w);
    ImGui::TableSetupColumn("Badges", ImGuiTableColumnFlags_WidthFixed,
                            flags_col_w);
    ImGui::TableSetupColumn("Swap", ImGuiTableColumnFlags_WidthFixed,
                            swap_col_w);
  } else {
    ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed, id_col_w);
    ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableSetupColumn("Refs", ImGuiTableColumnFlags_WidthFixed,
                            refs_col_w);
    ImGui::TableSetupColumn("Flags", ImGuiTableColumnFlags_WidthFixed,
                            flags_col_w);
  }
  ImGui::TableHeadersRow();

  const std::optional<int> first_unused = FindFirstUnusedTile16(
      editor->tile16_usage_snapshot(), editor->current_tile16_id());

  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(filtered_indices_.size()));
  while (clipper.Step()) {
    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
      const auto& e = report_->entries[filtered_indices_[row]];
      const bool is_selected = (editor->current_tile16_id() == e.tile_id);

      ImGui::TableNextRow();
      gui::IdScope row_scope(static_cast<int>(e.tile_id));

      // Col 0: Hex ID selectable + row context menu
      ImGui::TableSetColumnIndex(0);
      const std::string id_str = absl::StrFormat("0x%03X", e.tile_id);
      if (ImGui::Selectable(id_str.c_str(), is_selected,
                            ImGuiSelectableFlags_SpanAllColumns |
                                ImGuiSelectableFlags_AllowOverlap)) {
        editor->RequestTile16Selection(e.tile_id);
      }
      if (ImGui::BeginPopupContextItem("##Tile16InvRowMenu")) {
        if (ImGui::MenuItem(absl::StrFormat("%s %s (0x%03X)", ICON_MD_NEAR_ME,
                                            tr("Select Tile16"), e.tile_id)
                                .c_str())) {
          editor->RequestTile16Selection(e.tile_id);
        }
        if (ImGui::MenuItem(absl::StrFormat("%s %s", ICON_MD_EDIT,
                                            tr("Open in Tile16 Editor..."))
                                .c_str())) {
          editor->RequestTile16Selection(e.tile_id);
          if (auto* wm = editor->dependencies_.window_manager) {
            const size_t sid = wm->GetActiveSessionId();
            wm->OpenWindow(sid, OverworldPanelIds::kTile16Editor);
            wm->MarkWindowRecentlyUsed(OverworldPanelIds::kTile16Editor);
          }
        }
        if (ImGui::MenuItem(absl::StrFormat("%s %s", ICON_MD_CONTENT_COPY,
                                            tr("Clone to Next Unused Tile"))
                                .c_str(),
                            nullptr, false, first_unused.has_value())) {
          editor->RequestTile16Selection(e.tile_id);
          const auto clone_status = editor->CloneTile16ToFirstUnused();
          if (!clone_status.ok()) {
            swap_feedback_ = std::string(clone_status.message());
            swap_feedback_is_error_ = true;
          }
          inventory_dirty_ = true;
        }
        if (!e.top_maps.empty()) {
          const int top_map_id = e.top_maps.front().first;
          if (ImGui::MenuItem(absl::StrFormat("%s %s ($%02X)", ICON_MD_PLACE,
                                              tr("Jump to Top Map"), top_map_id)
                                  .c_str())) {
            editor->JumpToMap(top_map_id);
          }
        }
        ImGui::Separator();
        if (ImGui::MenuItem(absl::StrFormat("%s %s", ICON_MD_SWAP_HORIZ,
                                            tr("Set as Swap Source A"))
                                .c_str())) {
          swap_tile_a_ = e.tile_id;
          override_safety_guard_ = false;
          swap_section_open_requested_ = true;
        }
        if (ImGui::MenuItem(absl::StrFormat("%s %s", ICON_MD_SWAP_HORIZ,
                                            tr("Set as Swap Target B"))
                                .c_str())) {
          swap_tile_b_ = e.tile_id;
          override_safety_guard_ = false;
          swap_section_open_requested_ = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem(absl::StrFormat("%s %s (%s)", ICON_MD_CONTENT_COPY,
                                            tr("Copy Tile ID"), id_str)
                                .c_str())) {
          ImGui::SetClipboardText(id_str.c_str());
        }
        ImGui::EndPopup();
      }
      if (ImGui::IsItemHovered() &&
          (!e.top_maps.empty() || !e.category.empty() ||
           !e.pin_sources.empty())) {
        std::vector<std::string> map_tags;
        for (const auto& [mid, cnt] : e.top_maps) {
          map_tags.push_back(absl::StrFormat("$%02X(%d)", mid, cnt));
        }
        ImGui::SetTooltip(
            "%s%sTop maps: %s\nTileTypes: %02X %02X %02X %02X%s",
            e.category.empty()
                ? ""
                : absl::StrFormat("Category: %s\n", e.category).c_str(),
            absl::StrFormat("LW/DW/SW: %d/%d/%d\n", e.world_counts[0],
                            e.world_counts[1], e.world_counts[2])
                .c_str(),
            map_tags.empty() ? "none" : absl::StrJoin(map_tags, ", ").c_str(),
            e.tile_types[0], e.tile_types[1], e.tile_types[2], e.tile_types[3],
            e.pin_sources.empty()
                ? ""
                : ("\nPins: " + absl::StrJoin(e.pin_sources, ", ")).c_str());
      }

      // Col 1: Label
      ImGui::TableSetColumnIndex(1);
      ImGui::TextUnformatted(e.label.c_str());

      if (show_details_) {
        // Col 2: Category
        ImGui::TableSetColumnIndex(2);
        ImGui::TextDisabled("%s", e.category.c_str());
      }

      // Refs column (Col 2 compact / Col 3 details)
      ImGui::TableSetColumnIndex(show_details_ ? 3 : 2);
      const int scoped = e.CountForScope(query_.scope);
      if (scoped == 0) {
        ImGui::TextDisabled("0");
      } else {
        ImGui::Text("%d", scoped);
      }

      if (show_details_) {
        // Col 4: Per-world breakdown
        ImGui::TableSetColumnIndex(4);
        ImGui::TextDisabled("%d/%d/%d", e.world_counts[0], e.world_counts[1],
                            e.world_counts[2]);
      }

      // Flags/Badges column (Col 3 compact / Col 5 details)
      ImGui::TableSetColumnIndex(show_details_ ? 5 : 3);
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

      if (show_details_) {
        // Col 6: Quick assign to Swap A / B
        ImGui::TableSetColumnIndex(6);
        if (ImGui::SmallButton("A##SetA")) {
          swap_tile_a_ = e.tile_id;
          override_safety_guard_ = false;
          swap_section_open_requested_ = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("B##SetB")) {
          swap_tile_b_ = e.tile_id;
          override_safety_guard_ = false;
          swap_section_open_requested_ = true;
        }
      }
    }
  }
  ImGui::EndTable();
}

void Tile16InventoryPanel::DrawSwapTool(OverworldEditor* editor) {
  if (!swap_feedback_.empty()) {
    ImGui::TextColored(
        swap_feedback_is_error_ ? gui::GetErrorVec4() : gui::GetSuccessVec4(),
        "%s", swap_feedback_.c_str());
  }

  const ImGuiStyle& style = ImGui::GetStyle();
  const float avail = ImGui::GetContentRegionAvail().x;
  const float hex_w =
      std::max(gui::ScaledPx(76.0f), ImGui::CalcTextSize("0x3FF").x +
                                         style.FramePadding.x * 2.0f +
                                         gui::ScaledPx(8.0f));

  // Source A & Target B inputs (wrap B onto a second line on narrow sidebars)
  ImGui::SetNextItemWidth(hex_w);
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
  if (avail >= gui::ScaledPx(420.0f)) {
    ImGui::SameLine();
  }
  ImGui::SetNextItemWidth(hex_w);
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
  const auto& usage = editor->tile16_usage_snapshot();
  const bool reference_data_ready =
      usage.asm_data_available && editor->tile16_protection_status_.ok();
  {
    gui::DisabledScope disable_unused(!report_ || !reference_data_ready);
    if (ImGui::SmallButton(tr("Find unused##SwapBUnused"))) {
      const int count = report_->total_tiles;
      bool found = false;
      for (int n = 1; n <= count; ++n) {
        const int id = (swap_tile_b_ + n) % count;
        const auto& entry = report_->entries[id];
        if (id == swap_tile_a_ || entry.asm_pinned || entry.total_count ||
            id >= static_cast<int>(usage.map_counts.size()) ||
            usage.map_counts[id] ||
            editor->overworld().HasPageTile16Override(editor->current_map_id(),
                                                      id))
          continue;
        swap_tile_b_ = id;
        override_safety_guard_ = false;
        found = true;
        break;
      }
      swap_feedback_ =
          found ? "" : "No unused target is available on this page.";
      swap_feedback_is_error_ = !found;
    }
  }
  if (report_ && swap_tile_a_ < report_->total_tiles) {
    const auto& source = report_->entries[swap_tile_a_];
    if (!source.pin_sources.empty())
      ImGui::TextWrapped("A reserved by %s",
                         absl::StrJoin(source.pin_sources, ", ").c_str());
  }

  // Mode & Scope row
  const char* mode_items[] = {
      "Swap A <-> B (Defs + Map Refs)", "Swap Definitions Only (A <-> B)",
      "Remap References Only (A -> B)", "Relocate (Copy Def A->B + Remap)",
      "Replace on this page (keep artwork)"};
  const char* scope_items[] = {"Current Map", "Current World", "All Worlds"};
  float scope_w = gui::ScaledPx(130.0f);
  for (const char* s : scope_items) {
    scope_w = std::max(scope_w, ImGui::CalcTextSize(s).x +
                                    style.FramePadding.x * 2.0f +
                                    ImGui::GetFrameHeight());
  }
  const bool stack_mode_scope = avail < gui::ScaledPx(360.0f);
  const float mode_w = stack_mode_scope
                           ? avail
                           : std::max(gui::ScaledPx(160.0f),
                                      avail - scope_w - style.ItemSpacing.x);
  ImGui::SetNextItemWidth(mode_w);
  if (ImGui::Combo("##SwapMode", &swap_mode_idx_, mode_items,
                   IM_ARRAYSIZE(mode_items))) {
    override_safety_guard_ = false;
  }
  if (!stack_mode_scope) {
    ImGui::SameLine();
    ImGui::SetNextItemWidth(scope_w);
  } else {
    ImGui::SetNextItemWidth(avail);
  }
  const bool page_replace = swap_mode_idx_ == 4;
  if (page_replace)
    swap_scope_idx_ = 0;
  {
    gui::DisabledScope disable_scope(page_replace);
    if (ImGui::Combo("##SwapScope", &swap_scope_idx_, scope_items,
                     IM_ARRAYSIZE(scope_items))) {
      override_safety_guard_ = false;
    }
  }
  if (page_replace && !reference_data_ready) {
    ImGui::TextWrapped(
        "Cannot check unused IDs: %s",
        editor->tile16_protection_status_.ok()
            ? usage.asm_note.c_str()
            : editor->tile16_protection_status_.ToString().c_str());
    return;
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

  if (page_replace) {
    ImGui::TextWrapped(
        "Copy A's four quadrants to B on page $%02X. Both shared definitions "
        "stay intact.",
        req.target_map_id);
    if (report_ && req.tile_a < report_->entries.size()) {
      const auto& types = report_->entries[req.tile_a].tile_types;
      ImGui::Text("Page collision: %02X %02X %02X %02X", types[0], types[1],
                  types[2], types[3]);
    }
  }
  if (!preview.first_placements.empty()) {
    std::vector<std::string> locations;
    for (const auto& cell : preview.first_placements)
      locations.push_back(
          absl::StrFormat("$%02X (%d,%d)", cell.map_id, cell.x, cell.y));
    ImGui::TextWrapped(
        "Placements: %s%s", absl::StrJoin(locations, ", ").c_str(),
        preview.total_affected_cells > static_cast<int>(locations.size()) ? " …"
                                                                          : "");
  }
  for (const auto& warn : preview.warnings) {
    ImGui::TextColored(gui::GetWarningVec4(), "%s %s", ICON_MD_WARNING,
                       warn.c_str());
  }

  if (preview.requires_force) {
    ImGui::Checkbox(tr("Override ASM-pin / overwrite safety guard"),
                    &override_safety_guard_);
  }

  const bool can_apply = !preview.requires_force || override_safety_guard_;
  {
    gui::DisabledScope disable_apply(!can_apply);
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
  }
}

void Tile16InventoryPanel::DrawDuplicatesSection(OverworldEditor* editor) {
  if (!report_.has_value()) {
    return;
  }
  const int group_count = static_cast<int>(report_->duplicate_groups.size());
  if (group_count == 0) {
    ImGui::TextDisabled("%s",
                        tr("No pixel-duplicate Tile16 groups on this map."));
    return;
  }

  ImGui::TextWrapped("%s", tr("Remap changes world references only."));
  if (override_safety_guard_) {
    ImGui::TextColored(gui::GetWarningVec4(), "%s",
                       tr("Force enabled in Swap"));
    if (ImGui::SmallButton(tr("Disable Force")))
      override_safety_guard_ = false;
  }

  for (size_t gi = 0; gi < report_->duplicate_groups.size(); ++gi) {
    const auto& group = report_->duplicate_groups[gi];
    gui::IdScope group_scope(static_cast<int>(gi));
    std::string members;
    for (size_t i = 0; i < group.member_ids.size(); ++i) {
      if (i > 0) {
        members += ", ";
      }
      members += absl::StrFormat("0x%03X", group.member_ids[i]);
    }
    ImGui::BulletText("Canonical 0x%03X  [%s]%s", group.canonical_id,
                      members.c_str(),
                      group.same_tile_types ? "" : "  (collision differs)");
    for (uint16_t retire_id : group.retireable_ids) {
      gui::IdScope retire_scope(static_cast<int>(retire_id));
      ImGui::Indent();
      const bool blocked = !group.same_tile_types && !override_safety_guard_;
      {
        gui::DisabledScope disable_remap(blocked);
        if (ImGui::SmallButton(absl::StrFormat("Remap 0x%03X -> 0x%03X",
                                               retire_id, group.canonical_id)
                                   .c_str())) {
          zelda3::Tile16SwapRequest req;
          req.tile_a = retire_id;
          req.tile_b = group.canonical_id;
          req.mode = zelda3::Tile16SwapMode::kRemapReferences;
          req.scope = zelda3::Tile16SwapScope::kWorld;
          req.target_world = editor->current_world_id();
          req.target_map_id = editor->current_map_id();
          req.allow_pinned = override_safety_guard_;
          req.allow_overwrite_used_target = override_safety_guard_;
          req.catalog = editor->tile16_catalog();
          req.external_pins = editor->CollectTile16PinSources();
          auto status = editor->ApplyUndoableTile16Swap(req);
          if (status.ok()) {
            swap_feedback_ = absl::StrFormat(
                "Remapped duplicate 0x%03X -> canonical 0x%03X. Cmd/Ctrl+Z to "
                "undo.",
                retire_id, group.canonical_id);
            swap_feedback_is_error_ = false;
            inventory_dirty_ = true;
          } else {
            swap_feedback_ = std::string(status.message());
            swap_feedback_is_error_ = true;
          }
        }
      }
      if (blocked &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s",
            tr("Collision types differ. Enable Force in Swap tool first."));
      }
      ImGui::Unindent();
    }
  }
  if (!swap_feedback_.empty()) {
    ImGui::TextColored(
        swap_feedback_is_error_ ? gui::GetWarningVec4() : gui::GetSuccessVec4(),
        "%s", swap_feedback_.c_str());
  }
}

void Tile16InventoryPanel::DrawMaterialLabelEditor(OverworldEditor* editor) {
  const int selected = editor->current_tile16_id();
  if (selected < 0 || selected > kMaxTile16Id) {
    ImGui::TextDisabled("%s", tr("Select a Tile16 to edit material tags."));
    return;
  }

  if (label_edit_tile_ != selected) {
    label_edit_tile_ = selected;
    label_name_buf_[0] = '\0';
    label_category_buf_[0] = '\0';
    label_tags_buf_[0] = '\0';
    label_entry_id_buf_[0] = '\0';
    label_review_idx_ = 0;
    label_feedback_.clear();
    if (report_.has_value() &&
        static_cast<size_t>(selected) < report_->entries.size()) {
      const auto& e = report_->entries[selected];
      if (e.has_terrain) {
        std::snprintf(label_name_buf_, sizeof(label_name_buf_), "%s",
                      e.terrain.name.c_str());
        std::snprintf(label_category_buf_, sizeof(label_category_buf_), "%s",
                      e.terrain.category.c_str());
        std::snprintf(label_entry_id_buf_, sizeof(label_entry_id_buf_), "%s",
                      e.terrain.entry_id.c_str());
        std::snprintf(label_tags_buf_, sizeof(label_tags_buf_), "%s",
                      absl::StrJoin(e.material_tags, ",").c_str());
        label_review_idx_ = e.terrain.review_state == "reviewed" ? 1 : 0;
      } else {
        std::snprintf(label_name_buf_, sizeof(label_name_buf_), "%s",
                      e.label.c_str());
        std::snprintf(label_category_buf_, sizeof(label_category_buf_), "%s",
                      e.category.empty() ? "ground" : e.category.c_str());
        std::snprintf(label_entry_id_buf_, sizeof(label_entry_id_buf_),
                      "tile.%03x", selected);
      }
    }
  }

  ImGui::Text("Tile 0x%03X", selected);
  if (!editor->terrain_catalog_path().empty()) {
    ImGui::TextDisabled("%s", editor->terrain_catalog_path().c_str());
  } else {
    ImGui::TextDisabled(
        "%s", tr("No terrain_catalog_file in project — save will ask to create "
                 "one."));
  }
  ImGui::InputTextWithHint("##InvLabelName", tr("Display name"),
                           label_name_buf_, sizeof(label_name_buf_));
  ImGui::InputTextWithHint("##InvLabelCat", tr("Category (ground/relief/...)"),
                           label_category_buf_, sizeof(label_category_buf_));
  ImGui::InputTextWithHint("##InvLabelTags",
                           tr("Material tags csv (grass,sand,cliff_face)"),
                           label_tags_buf_, sizeof(label_tags_buf_));
  ImGui::InputTextWithHint("##InvLabelId", tr("Entry id"), label_entry_id_buf_,
                           sizeof(label_entry_id_buf_));
  const char* review_items[] = {"suggested", "reviewed"};
  ImGui::Combo("##InvLabelReview", &label_review_idx_, review_items,
               IM_ARRAYSIZE(review_items));

  if (ImGui::Button(tr("Save Material Label##InvSaveLabel"))) {
    auto ensure = editor->EnsureTerrainCatalogForEdit();
    if (!ensure.ok()) {
      label_feedback_ = std::string(ensure.message());
      label_feedback_is_error_ = true;
    } else if (auto* catalog = editor->mutable_terrain_catalog()) {
      std::vector<std::string> tags;
      for (absl::string_view part : absl::StrSplit(label_tags_buf_, ',')) {
        part = absl::StripAsciiWhitespace(part);
        if (!part.empty()) {
          tags.emplace_back(part);
        }
      }
      auto upsert = catalog->UpsertTileLabel(
          core::kAlttpOverworldTile16Adapter, selected, label_entry_id_buf_,
          label_name_buf_, label_category_buf_, review_items[label_review_idx_],
          tags);
      if (!upsert.ok()) {
        label_feedback_ = std::string(upsert.message());
        label_feedback_is_error_ = true;
      } else {
        auto save = editor->SaveTerrainCatalog();
        if (!save.ok()) {
          label_feedback_ = std::string(save.message());
          label_feedback_is_error_ = true;
        } else {
          label_feedback_ =
              absl::StrFormat("Saved material label for 0x%03X (%s).", selected,
                              review_items[label_review_idx_]);
          label_feedback_is_error_ = false;
          inventory_dirty_ = true;
        }
      }
    }
  }

  if (!label_feedback_.empty()) {
    ImGui::TextColored(label_feedback_is_error_ ? gui::GetWarningVec4()
                                                : gui::GetSuccessVec4(),
                       "%s", label_feedback_.c_str());
  }
}

REGISTER_PANEL(Tile16InventoryPanel);

}  // namespace yaze::editor
