#include "app/editor/graphics/sheet_browser_panel.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/graphics/graphics_usage_palette.h"
#include "app/editor/graphics/palette_controls_panel.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/graphics_sheet_labels.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "rom/rom.h"
#include "util/file_util.h"
#include "util/indexed_png.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_png.h"

namespace yaze {
namespace editor {

void SheetBrowserPanel::Initialize() {
  // Initialize with sensible defaults
  thumbnail_scale_ = 2.0f;
  columns_ = 2;
}

void SheetBrowserPanel::Draw(bool* p_open) {
  // WindowContent interface - delegate to existing Update() logic
  (void)Update();
}

absl::Status SheetBrowserPanel::Update() {
  if (rom_ != inventory_rom_ ||
      (!inventory_.has_value() && inventory_error_.empty())) {
    RefreshInventory();
  }
  DrawPendingSave();
  DrawSharedSheetWarning();
  if (ImGui::BeginTabBar("##SheetBrowserTabs")) {
    const bool show_sheets = ImGui::BeginTabItem(tr("Sheets"));
    gui::AutoRegisterLastItem("tab", "Sheets");
    if (show_sheets) {
      DrawSearchBar();
      DrawSheetGrid();
      ImGui::EndTabItem();
    }
    const bool show_custom = ImGui::BeginTabItem(tr("Custom Sheets"));
    gui::AutoRegisterLastItem("tab", "Custom Sheets");
    if (show_custom) {
      ImGui::BeginChild("##CustomSheetsTab", ImVec2(0, 0));
      DrawCustomSheetsTab();
      ImGui::EndChild();
      ImGui::EndTabItem();
    }
    const bool show_details = ImGui::BeginTabItem(tr("Details"));
    gui::AutoRegisterLastItem("tab", "Details");
    if (show_details) {
      ImGui::BeginChild("##SheetDetails", ImVec2(0, 0));
      DrawSelectedSheetInfo();
      if (ImGui::CollapsingHeader(tr("Catalog"))) {
        gui::AutoRegisterLastItem("header", "Catalog");
        ImGui::BeginChild("##CatalogTileTransfer", ImVec2(0, 220),
                          ImGuiChildFlags_Borders);
        DrawCatalogTileBrowser(catalog_browser_, *state_, undo_manager_,
                               SheetUsageSummary(state_->current_sheet_id));
        ImGui::EndChild();
      } else {
        gui::AutoRegisterLastItem("header", "Catalog");
      }
      // DrawPngTransfer owns its collapsing "PNG export and import" header.
      DrawPngTransfer(state_->current_sheet_id);
      ImGui::EndChild();
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  return absl::OkStatus();
}

void SheetBrowserPanel::SetDataSources(
    Rom* rom, zelda3::GameData* game_data,
    std::function<const project::YazeProject*()> project_getter) {
  if (rom_ != rom || game_data_ != game_data) {
    catalog_browser_.pending.reset();
    custom_manifest_loaded_ = false;
  }
  rom_ = rom;
  game_data_ = game_data;
  project_getter_ = std::move(project_getter);
}

bool SheetBrowserPanel::IsSourceBackedSheet(int sheet_id) const {
  return game_data_ != nullptr && game_data_->gfx_sheet_source.has_value() &&
         sheet_id >= 0 &&
         game_data_->gfx_sheet_source->sheets().contains(
             static_cast<uint16_t>(sheet_id));
}

void SheetBrowserPanel::RefreshCustomManifest() {
  custom_manifest_.reset();
  custom_manifest_error_.clear();
  custom_manifest_loaded_ = true;
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  if (project == nullptr) {
    custom_manifest_key_.clear();
    custom_manifest_error_ = "No project open";
    return;
  }
  custom_manifest_key_ =
      project->code_folder + "|" + project->graphics_sheets.custom_gfx_manifest;
  auto loaded = core::CustomGfxManifest::Load(*project);
  if (!loaded.ok()) {
    custom_manifest_error_ = std::string(loaded.status().message());
    return;
  }
  custom_manifest_ = std::move(*loaded);
}

void SheetBrowserPanel::DrawCustomSheetsTab() {
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  const std::string desired_key =
      project != nullptr ? (project->code_folder + "|" +
                            project->graphics_sheets.custom_gfx_manifest)
                         : std::string();
  if (!custom_manifest_loaded_ || desired_key != custom_manifest_key_) {
    RefreshCustomManifest();
  }

  if (ImGui::SmallButton(ICON_MD_REFRESH " Refresh")) {
    RefreshCustomManifest();
  }
  HOVER_HINT("Reload the project's custom planar graphics manifest from disk");

  if (!custom_manifest_.has_value()) {
    ImGui::Spacing();
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       custom_manifest_error_.empty()
                           ? "No custom graphics manifest loaded"
                           : custom_manifest_error_.c_str());
    ImGui::TextWrapped(
        "Configure custom_gfx_manifest=<relative-path> under [graphics_sheets] "
        "in the project file, or place %s inside the code folder.",
        core::CustomGfxManifest::kDefaultRelativePath);
    return;
  }

  const auto& manifest = *custom_manifest_;
  ImGui::SameLine();
  ImGui::TextDisabled("%zu asset(s)", manifest.assets.size());
  ImGui::TextDisabled("%s", std::filesystem::path(manifest.manifest_path)
                                .filename()
                                .string()
                                .c_str());

  // Collect optional v2 categories in deterministic order.
  std::vector<std::string> categories = {"All"};
  for (const auto& asset : manifest.assets) {
    if (!asset.category.empty() &&
        std::find(categories.begin(), categories.end(), asset.category) ==
            categories.end()) {
      categories.push_back(asset.category);
    }
  }
  if (custom_category_index_ >= static_cast<int>(categories.size())) {
    custom_category_index_ = 0;
  }

  ImGui::SetNextItemWidth(categories.size() > 1 ? 150.0f : -1.0f);
  ImGui::InputTextWithHint("##CustomSheetSearch", tr("Filter custom sheets..."),
                           &custom_search_);
  if (categories.size() > 1) {
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##CustomSheetCategory",
                          categories[custom_category_index_].c_str())) {
      for (int i = 0; i < static_cast<int>(categories.size()); ++i) {
        if (ImGui::Selectable(categories[i].c_str(),
                              i == custom_category_index_)) {
          custom_category_index_ = i;
        }
      }
      ImGui::EndCombo();
    }
  }

  if (!custom_status_.empty()) {
    ImGui::TextColored(
        custom_status_is_error_ ? gui::GetErrorColor() : gui::GetSuccessColor(),
        "%s", custom_status_.c_str());
  }
  ImGui::Separator();

  auto to_lower = [](std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    return text;
  };
  const std::string needle = to_lower(custom_search_);
  const std::string selected_category = custom_category_index_ > 0
                                            ? categories[custom_category_index_]
                                            : std::string();

  int shown = 0;
  for (const auto& asset : manifest.assets) {
    if (!selected_category.empty() && asset.category != selected_category) {
      continue;
    }
    if (!needle.empty()) {
      const std::string haystack =
          to_lower(asset.id + " " + asset.label + " " + asset.category + " " +
                   asset.palette_label);
      if (haystack.find(needle) == std::string::npos) {
        continue;
      }
    }
    ++shown;
    gui::IdScope asset_scope(asset.id.c_str());
    std::string header = asset.label;
    if (!asset.category.empty()) {
      header += " [" + asset.category + "]";
    }
    header += absl::StrFormat(" (%zu pg)###CustomAsset_%s", asset.pages.size(),
                              asset.id);
    const ImGuiTreeNodeFlags flags =
        manifest.assets.size() <= 12 ? ImGuiTreeNodeFlags_DefaultOpen : 0;
    if (ImGui::CollapsingHeader(header.c_str(), flags)) {
      ImGui::TextDisabled("ID: %s | %dbpp | %dx%d", asset.id.c_str(), asset.bpp,
                          asset.sheet_width, asset.sheet_height);
      if (!asset.palette_label.empty()) {
        ImGui::TextWrapped("Palette: %s", asset.palette_label.c_str());
      }
      const uint16_t depth_mask = core::CustomGfxFullIndexMask(asset.bpp);
      if ((asset.allowed_index_mask & depth_mask) != depth_mask) {
        const std::string allowed_summary = core::FormatAllowedIndexSummary(
            asset.allowed_index_mask, asset.bpp);
        ImGui::TextColored(gui::GetWarningColor(),
                           ICON_MD_LOCK " Allowed indices: %s",
                           allowed_summary.c_str());
      }
      if (!asset.dma_budget.empty()) {
        ImGui::TextDisabled("Budget: %s", asset.dma_budget.c_str());
      }
      for (size_t page_idx = 0; page_idx < asset.pages.size(); ++page_idx) {
        const auto& page = asset.pages[page_idx];
        gui::IdScope page_scope(static_cast<int>(page_idx));
        std::string btn_label =
            absl::StrFormat(ICON_MD_EDIT " %s: %s", page.hex, page.label);
        if (!page.palette_key.empty() && page.palette_key != "primary") {
          btn_label += " [" + page.palette_key + "]";
        }
        if (ImGui::Button(btn_label.c_str())) {
          if (!custom_sheet_opener_) {
            custom_status_ = "Scratch editor callback is unavailable";
            custom_status_is_error_ = true;
          } else {
            const auto status = custom_sheet_opener_(manifest, asset, page_idx);
            if (status.ok()) {
              custom_status_ =
                  absl::StrFormat("Opened %s (%s)", asset.id, page.hex);
              custom_status_is_error_ = false;
            } else {
              custom_status_ = std::string(status.message());
              custom_status_is_error_ = true;
            }
          }
        }
      }
    }
  }
  if (shown == 0) {
    ImGui::TextDisabled(tr("No custom sheets match the current filter."));
  }
}

void SheetBrowserPanel::RefreshInventory() {
  inventory_.reset();
  inventory_error_.clear();
  inventory_rom_ = rom_;
  if (rom_ == nullptr || !rom_->is_loaded()) {
    inventory_error_ = "No ROM loaded";
    return;
  }
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  const auto options = core::BuildGfxSheetInventoryOptions(project);
  const auto areas = zelda3::CollectOverworldAreaGfx(*rom_, game_data_);
  const auto rooms = zelda3::CollectRoomGfx(*rom_);
  auto inventory = zelda3::BuildGfxSheetInventory(*rom_, areas, rooms, options);
  if (!inventory.ok()) {
    inventory_error_ = std::string(inventory.status().message());
    return;
  }
  inventory_ = std::move(*inventory);
}

namespace {

std::string HexList(const std::vector<int>& values) {
  if (values.empty()) {
    return "-";
  }
  return absl::StrJoin(values, " ", [](std::string* out, int value) {
    out->append(absl::StrFormat("%02X", value));
  });
}

void DrawUsageRow(const char* label, const std::vector<int>& values) {
  ImGui::TableNextRow();
  ImGui::TableSetColumnIndex(0);
  ImGui::TextUnformatted(label);
  ImGui::TableSetColumnIndex(1);
  ImGui::Text("%zu", values.size());
  ImGui::TableSetColumnIndex(2);
  ImGui::TextWrapped("%s", HexList(values).c_str());
}

}  // namespace

std::string SheetBrowserPanel::SheetLabel(uint16_t sheet) const {
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  return project != nullptr ? core::GetGraphicsSheetLabel(*project, sheet)
                            : std::string();
}

void SheetBrowserPanel::DrawSheetLabelEditor(uint16_t sheet_id) {
  if (label_edit_sheet_ != sheet_id) {
    label_edit_sheet_ = sheet_id;
    label_buffer_ = SheetLabel(sheet_id);
  }
  const bool can_edit = static_cast<bool>(label_setter_);
  {
    gui::DisabledScope disabled_edit(!can_edit);
    ImGui::SetNextItemWidth(-1);
    const bool submitted = ImGui::InputTextWithHint(
        "##SheetLabel", tr("Sheet label (stored in the project)"),
        &label_buffer_, ImGuiInputTextFlags_EnterReturnsTrue);
    if ((submitted || ImGui::IsItemDeactivatedAfterEdit()) && can_edit) {
      const absl::Status status = label_setter_(sheet_id, label_buffer_);
      label_status_ = status.ok() ? "Label set; save the project to keep it"
                                  : std::string(status.message());
    }
    if (ImGui::SmallButton(ICON_MD_UPLOAD_FILE " Import Spritesets CSV") &&
        label_importer_) {
      const std::string path = util::FileDialogWrapper::ShowOpenFileDialog();
      if (!path.empty()) {
        std::ifstream file(path);
        std::stringstream text;
        text << file.rdbuf();
        auto imported = label_importer_(text.str());
        label_status_ = imported.ok()
                            ? absl::StrFormat(
                                  "Imported %d sheet label(s); existing labels "
                                  "were kept",
                                  *imported)
                            : std::string(imported.status().message());
        label_edit_sheet_ = -1;  // reload the field
      }
    }
    HOVER_HINT(
        "Label sprite sheets from Oracle's \"Spritesets\" CSV: a cell like "
        "\"0x46 Cannon Soldiers\" names sheet 0x46 + 0x73.");
  }
  if (!can_edit) {
    ImGui::TextDisabled(
        tr("Open the project that owns this ROM to edit "
           "sheet labels."));
  }
  if (!label_status_.empty()) {
    ImGui::TextDisabled("%s", label_status_.c_str());
  }
}

void SheetBrowserPanel::DrawSelectedSheetInfo() {
  const uint16_t sheet_id = state_->current_sheet_id;
  if (!ImGui::CollapsingHeader(
          absl::StrFormat("Sheet 0x%02X usage and free space###SheetUsage",
                          sheet_id)
              .c_str(),
          ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  if (ImGui::SmallButton(ICON_MD_REFRESH " Refresh")) {
    RefreshInventory();
  }
  HOVER_HINT(
      "Re-read the ROM buffer (saved sheets, group tables, areas, "
      "rooms). Unsaved pixel edits are not included.");
  ImGui::SameLine();
  ImGui::Checkbox(tr("Show free 16x16"), &show_free_blocks_);
  HOVER_HINT("Outline empty, unreserved 16x16 blocks on the thumbnails");

  if (game_data_ && game_data_->gfx_sheet_source &&
      game_data_->gfx_sheet_source->sheets().contains(sheet_id)) {
    const auto& src_sheet = game_data_->gfx_sheet_source->sheets().at(sheet_id);
    DrawSheetLabelEditor(sheet_id);
    ImGui::TextColored(
        gui::GetInfoColor(), ICON_MD_SOURCE " Source-Backed Sheet (%s, %s)",
        src_sheet.is_global ? "Expanded $DF-$FE" : "Sprite Override",
        src_sheet.is_png ? "Indexed PNG 3bpp" : "Text Grid 3bpp");
    if (!src_sheet.flag.empty()) {
      ImGui::TextDisabled("Active define: !%s", src_sheet.flag.c_str());
    }
    ImGui::TextWrapped("Project source: %s", src_sheet.path.c_str());
    ImGui::TextWrapped(
        "Saved atomically to the repository source file on normal Save "
        "Project. Base ROM bytes are unchanged.");
    return;
  }
  if (!inventory_.has_value()) {
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       inventory_error_.empty() ? "Inventory not built"
                                                : inventory_error_.c_str());
    return;
  }
  if (sheet_id >= inventory_->sheets.size()) {
    return;
  }
  const auto& entry = inventory_->sheets[sheet_id];

  DrawSheetLabelEditor(sheet_id);
  ImGui::Text("%s  PC 0x%06X", zelda3::GfxSheetInventoryKindName(entry.kind),
              entry.pc);
  if (entry.stored_bytes.has_value()) {
    ImGui::SameLine();
    ImGui::Text(tr("stored %zu bytes"), *entry.stored_bytes);
  }
  if (entry.sprite_value.has_value()) {
    ImGui::SameLine();
    ImGui::Text(tr("sprite value 0x%02X"), *entry.sprite_value);
  }
  if (!entry.error.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), "%s", entry.error.c_str());
  }
  if (entry.reserved) {
    ImGui::TextColored(gui::GetErrorColor(),
                       ICON_MD_BLOCK " Reserved: never written, not free");
  }
  if (entry.flagged) {
    ImGui::TextColored(gui::GetWarningColor(),
                       ICON_MD_FLAG " Flagged: ask the owner before use");
  }
  if (entry.engine_loaded) {
    ImGui::TextColored(gui::GetInfoColor(),
                       ICON_MD_MEMORY " Engine-loaded (raw or 2bpp)");
  }
  if (!entry.labels.empty()) {
    ImGui::TextWrapped("%s", absl::StrJoin(entry.labels, "; ").c_str());
  }

  const auto free_blocks = entry.FreeBlocks();
  if (entry.has_block_stats) {
    ImGui::Text(tr("Free 16x16 blocks: %zu of 16  (empty 8x8 tiles: %d)"),
                free_blocks.size(), entry.empty_8x8);
    if (!free_blocks.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("[%s]", HexList(free_blocks).c_str());
    }
    if (!entry.reserved_blocks.empty()) {
      ImGui::Text(tr("Reserved blocks: %s"),
                  absl::StrJoin(entry.reserved_blocks, " ").c_str());
    }
  }

  if (ImGui::BeginTable("##SheetUsedBy", 3,
                        ImGuiTableFlags_SizingStretchProp |
                            ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_BordersInnerH)) {
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Used by"), "used_by").c_str(),
                            ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Ids (hex)"), "ids").c_str());
    ImGui::TableHeadersRow();
    const auto& use = entry.usage;
    if (entry.sprite_value.has_value()) {
      DrawUsageRow(tr("Spritesets"), use.spritesets);
      DrawUsageRow(tr("OW areas (sprites)"), use.ow_areas_sprite);
      DrawUsageRow(tr("Rooms (sprites)"), use.rooms_sprite);
    }
    DrawUsageRow(tr("Main blocksets"), use.main_blocksets);
    DrawUsageRow(tr("Room blocksets"), use.room_blocksets);
    DrawUsageRow(tr("OW areas (static)"), use.ow_areas_static);
    ImGui::EndTable();
  }
  if (entry.unreferenced) {
    ImGui::TextDisabled(tr("No table references this sheet."));
  }
  ImGui::Separator();
}

std::string SheetBrowserPanel::SheetUsageSummary(uint16_t sheet_id) const {
  if (!inventory_.has_value() || sheet_id >= inventory_->sheets.size()) {
    return {};
  }
  const auto& use = inventory_->sheets[sheet_id].usage;
  std::vector<std::string> parts;
  auto add = [&parts](size_t count, const char* what) {
    if (count > 0) {
      parts.push_back(absl::StrFormat("%zu %s", count, what));
    }
  };
  add(use.main_blocksets.size(), "main blocksets");
  add(use.room_blocksets.size(), "room blocksets");
  add(use.spritesets.size(), "spritesets");
  add(use.ow_areas_static.size() + use.ow_areas_sprite.size(), "OW areas");
  add(use.rooms_sprite.size(), "rooms");
  return parts.empty() ? std::string("no table uses it")
                       : "used by " + absl::StrJoin(parts, ", ");
}

void SheetBrowserPanel::DrawSharedSheetWarning() {
  const uint16_t sheet_id = state_->current_sheet_id;
  if (!shared_sheet_query_ || !shared_sheet_query_(sheet_id))
    return;
  ImGui::TextColored(gui::GetWarningColor(),
                     ICON_MD_WARNING " Sheet 0x%02X is shared with other areas",
                     sheet_id);
  HOVER_HINT(
      "The project's graphics source does not own this vanilla sheet, so Save "
      "Project writes it directly into the ROM (in place when it fits, or "
      "relocated into manifest-registered free space when it grows). Every "
      "area that loads it changes too.");
}

void SheetBrowserPanel::DrawPendingSave() {
  if (!save_planner_ || state_->modified_sheets.empty()) {
    return;
  }
  if (!ImGui::CollapsingHeader(
          absl::StrFormat("Pending graphics save (%zu)###PendingSave",
                          state_->modified_sheets.size())
              .c_str(),
          ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  if (ImGui::SmallButton(ICON_MD_FACT_CHECK " Check save plan")) {
    auto plan = save_planner_();
    save_plan_sheets_ = state_->modified_sheets;
    if (plan.ok()) {
      save_plan_ = std::move(*plan);
      save_plan_error_.clear();
    } else {
      save_plan_.clear();
      save_plan_error_ = std::string(plan.status().message());
    }
  }
  HOVER_HINT(
      "Checks every dirty sheet against its source or ROM save contract. "
      "Source sheets are published by normal Save Project; compiled ROM bytes "
      "stay unchanged.");
  if (!save_plan_error_.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), "%s", save_plan_error_.c_str());
    return;
  }
  if (save_plan_.empty()) {
    ImGui::TextDisabled("%s", tr("Check the plan before saving graphics."));
    return;
  }
  if (save_plan_sheets_ != state_->modified_sheets) {
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       tr("Edits changed since the check; check again."));
  }
  for (const auto& entry : save_plan_) {
    const ImVec4 color =
        !entry.refusal.empty() ? gui::GetErrorColor()
        : entry.placement == zelda3::GfxSheetPlacement::kRelocated
            ? gui::GetWarningColor()
            : gui::GetSuccessColor();
    ImGui::TextColored(color, "%s",
                       DescribeGraphicsSavePlanEntry(entry).c_str());
    if (shared_sheet_query_ && shared_sheet_query_(entry.sheet_id)) {
      ImGui::SameLine();
      ImGui::TextColored(gui::GetWarningColor(), "%s", tr("shared sheet"));
    }
    const std::string usage = SheetUsageSummary(entry.sheet_id);
    if (!usage.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("%s", usage.c_str());
    }
  }
}

void SheetBrowserPanel::SetPngStatus(std::string message, bool is_error) {
  png_status_ = std::move(message);
  png_status_is_error_ = is_error;
}

absl::StatusOr<zelda3::SheetPalette> SheetBrowserPanel::PngPalette(
    int sheet_id) {
  if (png_palette_mode_ == 0) {
    return zelda3::GrayscaleSheetPalette();
  }
  if (rom_ == nullptr || game_data_ == nullptr || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("Open a ROM to use room palettes");
  }
  if (png_palette_mode_ == 4) {
    const auto* target = state_->SourceTarget();
    if (target == nullptr || state_->game_data != game_data_ ||
        target->sheet_id != sheet_id || target->palette.size() != 8) {
      return absl::FailedPreconditionError(
          "Use Edit Graphics from a source tile to supply its palette");
    }
    zelda3::SheetPalette palette;
    for (int i = 0; i < 8; ++i) {
      const auto rgb = target->palette[i].rgb();
      palette[i] = {static_cast<uint8_t>(rgb.x), static_cast<uint8_t>(rgb.y),
                    static_cast<uint8_t>(rgb.z)};
    }
    return palette;
  }
  if (png_palette_mode_ == 3) {
    auto context = zelda3::ResolveRoomSheetPalette(
        *rom_, *game_data_, png_room_, png_room_slot_, png_palette_row_);
    if (!context.ok())
      return context.status();
    if (sheet_id != context->background.sheets[png_room_slot_]) {
      return absl::FailedPreconditionError(
          "Choose a room slot that loads the selected sheet");
    }
    return context->colors;
  }
  return png_palette_mode_ == 1
             ? zelda3::RoomBackgroundSheetPalette(*rom_, *game_data_, png_room_,
                                                  png_palette_row_)
             : zelda3::RoomSpriteSheetPalette(
                   *rom_, *game_data_, png_room_, png_palette_row_,
                   zelda3::IsHighHalfSpriteSheet(sheet_id));
}

void SheetBrowserPanel::DrawPngTransfer(uint16_t sheet_id) {
  if (!ImGui::CollapsingHeader(tr("PNG export and import###SheetPng"))) {
    gui::AutoRegisterLastItem("header", "PNG export and import");
    return;
  }
  gui::AutoRegisterLastItem("header", "PNG export and import");
  ImGui::BeginChild("##SheetTransfer", ImVec2(0, 220), ImGuiChildFlags_Borders);
  // The Arena holds the last loaded ROM's sheets; only work on this one's.
  const bool arena_is_ours = game_data_ != nullptr &&
                             gfx::Arena::Get().gfx_sheets_owner() == game_data_;
  if (!arena_is_ours) {
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       tr("The sheets in memory belong to another open ROM."));
    ImGui::EndChild();
    return;
  }

  const char* modes[] = {tr("Grayscale"), tr("Background row (left half)"),
                         tr("Room sprite row"), tr("Room background slot"),
                         tr("Selected source tile")};
  ImGui::SetNextItemWidth(180.0f);
  ImGui::Combo(tr("Palette##png"), &png_palette_mode_, modes,
               IM_ARRAYSIZE(modes));
  {
    gui::DisabledScope disabled_room(png_palette_mode_ == 4);
    ImGui::SetNextItemWidth(90.0f);
    ImGui::InputInt(tr("Room##png"), &png_room_, 1, 16,
                    ImGuiInputTextFlags_CharsHexadecimal);
    png_room_ = std::clamp(png_room_, 0, 295);
    if (png_palette_mode_ != 0) {
      ImGui::SameLine();
      ImGui::SetNextItemWidth(90.0f);
      ImGui::SliderInt(tr("Row##png"), &png_palette_row_, 0, 7);
    }
    HOVER_HINT(
        "The room picks the palette rows and, for room PNGs, the room's 8 "
        "background sheets.");
  }
  if (png_palette_mode_ == 4) {
    const auto* target = state_->SourceTarget();
    ImGui::TextWrapped(
        "%s", target != nullptr
                  ? target->label.c_str()
                  : "Use Edit Graphics from the tile you want to work on.");
  }
  if (png_palette_mode_ == 3 && rom_ != nullptr && game_data_ != nullptr) {
    const auto room = zelda3::LoadRoomHeaderFromRom(rom_, png_room_);
    const auto set = zelda3::ResolveRoomBackgroundSet(*game_data_, png_room_,
                                                      room.blockset());
    std::vector<int> matches;
    for (int slot = 0; slot < 8; ++slot) {
      if (set.sheets[slot] == sheet_id)
        matches.push_back(slot);
    }
    if (std::find(matches.begin(), matches.end(), png_room_slot_) ==
        matches.end()) {
      png_room_slot_ = matches.size() == 1 ? matches.front() : -1;
    }
    auto slot_label = [&](int slot) {
      return absl::StrFormat(
          "Slot %d / %s half", slot,
          zelda3::DungeonBackgroundPaletteOffset(set.main_blockset, slot) == 8
              ? "right"
              : "left");
    };
    const std::string selected =
        png_room_slot_ < 0 ? (matches.empty() ? "Sheet not loaded by this room"
                                              : "Choose a loaded slot")
                           : slot_label(png_room_slot_);
    if (ImGui::BeginCombo(tr("Loaded slot##png"), selected.c_str())) {
      for (int slot : matches) {
        if (ImGui::Selectable(slot_label(slot).c_str(),
                              slot == png_room_slot_)) {
          png_room_slot_ = slot;
        }
      }
      ImGui::EndCombo();
    }
    HOVER_HINT(
        "Uses the saved room header and its default entrance graphics. "
        "Inherited entrance "
        "choices may differ from a particular gameplay route. PNG "
        "indices stay 0-7; slot 7's animation overlay is not included.");
  }
  ImGui::SetNextItemWidth(320.0f);
  ImGui::InputTextWithHint("File##PngPath", tr("empty: choose in a dialog"),
                           &png_path_);
  HOVER_HINT(
      "PNG path for the export and import buttons. Leave it empty to choose "
      "the file in a dialog.");
  ImGui::SetNextItemWidth(90.0f);
  ImGui::InputInt(tr("At block##png"), &png_first_block_);
  png_first_block_ = std::clamp(png_first_block_, 0, 15);
  HOVER_HINT(
      "The 16x16 block (0-15, 8 per row) where an imported sheet PNG starts; "
      "pick a free block from the usage list above.");

  const auto& sheets = gfx::Arena::Get().gfx_sheets();
  const std::vector<uint8_t> pixels = sheet_id < sheets.size()
                                          ? sheets[sheet_id].vector()
                                          : std::vector<uint8_t>{};
  util::FileDialogOptions png_filter;
  png_filter.filters.push_back({"PNG image", "png"});
  // The typed path wins; otherwise ask with a dialog.
  auto save_path = [this](const std::string& default_name) {
    return png_path_.empty() ? util::FileDialogWrapper::ShowSaveFileDialog(
                                   default_name, "png")
                             : png_path_;
  };
  auto open_path = [this, &png_filter]() {
    return png_path_.empty()
               ? util::FileDialogWrapper::ShowOpenFileDialog(png_filter)
               : png_path_;
  };

  if (ImGui::Button(ICON_MD_FILE_DOWNLOAD " Export sheet PNG")) {
    auto palette = PngPalette(sheet_id);
    auto png = palette.ok()
                   ? ExportSheetPixelsPng(sheet_id, pixels, *palette)
                   : absl::StatusOr<std::vector<uint8_t>>(palette.status());
    if (!png.ok()) {
      SetPngStatus(std::string(png.status().message()), true);
    } else {
      const std::string path =
          save_path(absl::StrFormat("sheet_%02X", sheet_id));
      if (!path.empty()) {
        const absl::Status status = util::WriteBinaryFile(path, *png);
        SetPngStatus(
            status.ok() ? "Exported " + path : std::string(status.message()),
            !status.ok());
      }
    }
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_FILE_UPLOAD " Import into sheet")) {
    auto palette = PngPalette(sheet_id);
    const std::string path = palette.ok() ? open_path() : std::string();
    if (!palette.ok()) {
      SetPngStatus(std::string(palette.status().message()), true);
    } else if (!path.empty()) {
      auto bytes = util::ReadBinaryFile(path);
      auto preview =
          bytes.ok() ? PreviewSheetPngImport(sheet_id, pixels, *bytes, *palette,
                                             png_first_block_)
                     : absl::StatusOr<SheetPngImportPreview>(bytes.status());
      if (!preview.ok()) {
        png_pending_.clear();
        SetPngStatus(std::string(preview.status().message()), true);
      } else {
        png_pending_ = {*preview};
        SetPngStatus("Preview of " + path, false);
      }
    }
  }

  {
    gui::DisabledScope disabled_room_png(png_palette_mode_ >= 3);
    if (ImGui::Button(ICON_MD_FILE_DOWNLOAD " Export room PNG")) {
      auto palette = PngPalette();
      if (!palette.ok()) {
        SetPngStatus(std::string(palette.status().message()), true);
      } else if (rom_ != nullptr && game_data_ != nullptr) {
        const auto sets =
            zelda3::ResolveAllRoomBackgroundSets(*rom_, *game_data_);
        auto png =
            zelda3::ExportRoomBackgroundPng(*rom_, sets[png_room_], *palette);
        if (!png.ok()) {
          SetPngStatus(std::string(png.status().message()), true);
        } else {
          const std::string path =
              save_path(absl::StrFormat("room_%03X_background", png_room_));
          if (!path.empty()) {
            const absl::Status status = util::WriteBinaryFile(path, *png);
            SetPngStatus(status.ok() ? "Exported " + path +
                                           " (sheets as saved in the ROM)"
                                     : std::string(status.message()),
                         !status.ok());
          }
        }
      }
    }
    HOVER_HINT(
        "128x256: the room's 8 background sheets in slot order, read from the "
        "ROM (save pixel edits first to include them). This legacy layout uses "
        "one uniform palette for all slots.");
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_FILE_UPLOAD " Import room PNG")) {
      auto palette = PngPalette();
      const std::string path = palette.ok() ? open_path() : std::string();
      if (!palette.ok()) {
        SetPngStatus(std::string(palette.status().message()), true);
      } else if (!path.empty() && rom_ != nullptr && game_data_ != nullptr) {
        const auto sets =
            zelda3::ResolveAllRoomBackgroundSets(*rom_, *game_data_);
        auto bytes = util::ReadBinaryFile(path);
        auto previews =
            bytes.ok()
                ? PreviewRoomPngImport(*rom_, sets[png_room_], *bytes, *palette)
                : absl::StatusOr<std::vector<SheetPngImportPreview>>(
                      bytes.status());
        png_pending_.clear();
        if (!previews.ok()) {
          SetPngStatus(std::string(previews.status().message()), true);
        } else {
          // The room preview starts from the ROM's sheets, so it would discard
          // unsaved pixel edits to the same sheets.
          std::vector<std::string> unsaved;
          for (const auto& preview : *previews) {
            if (state_->modified_sheets.count(preview.sheet_id) != 0) {
              unsaved.push_back(absl::StrFormat("0x%02X", preview.sheet_id));
            }
          }
          if (!unsaved.empty()) {
            SetPngStatus(absl::StrFormat("Save or discard the pixel edits to "
                                         "sheet(s) %s before a room import",
                                         absl::StrJoin(unsaved, ", ")),
                         true);
          } else {
            png_pending_ = *previews;
            SetPngStatus("Preview of " + path, false);
          }
        }
      }
    }
  }
  if (png_palette_mode_ >= 3) {
    ImGui::TextWrapped(
        "Room slot colors apply to one sheet. Use Export sheet "
        "PNG for the selected slot.");
  }
  if (!png_status_.empty()) {
    ImGui::TextColored(
        png_status_is_error_ ? gui::GetErrorColor() : gui::GetInfoColor(), "%s",
        png_status_.c_str());
  }
  if (png_pending_.empty()) {
    ImGui::EndChild();
    return;
  }
  bool any_change = false;
  for (const auto& preview : png_pending_) {
    ImGui::BulletText("%s", DescribeSheetPngImport(preview).c_str());
    any_change = any_change || !preview.changed_tiles.empty();
  }
  {
    gui::DisabledScope disabled_apply(!any_change);
    if (ImGui::Button(ICON_MD_CHECK " Apply import")) {
      std::vector<std::string> errors;
      for (const auto& preview : png_pending_) {
        const absl::Status status =
            ApplySheetPngImport(preview, *state_, undo_manager_);
        if (!status.ok()) {
          errors.push_back(std::string(status.message()));
        }
      }
      SetPngStatus(
          errors.empty()
              ? std::string("Imported; save the ROM to write the sheets")
              : absl::StrJoin(errors, "; "),
          !errors.empty());
      png_pending_.clear();
    }
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_CLOSE " Cancel")) {
    png_pending_.clear();
    SetPngStatus("Import cancelled", false);
  }
  ImGui::EndChild();
}

bool SheetBrowserPanel::PassesBrowserFilter(int sheet_id) const {
  const auto id = static_cast<uint16_t>(sheet_id);
  switch (browser_mode_) {
    case BrowserMode::kAll:
      return !show_only_modified_ || state_->modified_sheets.count(id) > 0;
    case BrowserMode::kModified:
      return state_->modified_sheets.count(id) > 0;
    case BrowserMode::kUsed:
      if (!inventory_ ||
          sheet_id >= static_cast<int>(inventory_->sheets.size()))
        return false;
      return !inventory_->sheets[sheet_id].unreferenced;
    case BrowserMode::kUnused:
      if (!inventory_ ||
          sheet_id >= static_cast<int>(inventory_->sheets.size()))
        return true;
      return inventory_->sheets[sheet_id].unreferenced;
    case BrowserMode::kSourceTargets: {
      if (!state_->source_context ||
          state_->source_context->owner != state_->game_data)
        return false;
      for (const auto& target : state_->source_context->targets) {
        if (target.sheet_id == id)
          return true;
      }
      return false;
    }
  }
  return true;
}

void SheetBrowserPanel::DrawHoverInspector(int sheet_id,
                                           const gfx::Bitmap& bitmap) {
  const bool is_modified =
      state_->modified_sheets.count(static_cast<uint16_t>(sheet_id)) > 0;
  ImGui::BeginTooltip();
  ImGui::Text(tr("Sheet: 0x%02X (%d)"), sheet_id, sheet_id);
  if (const std::string label = SheetLabel(static_cast<uint16_t>(sheet_id));
      !label.empty()) {
    ImGui::TextUnformatted(label.c_str());
  }
  if (bitmap.is_active()) {
    ImGui::Text(tr("Size: %dx%d | Depth: %d bpp"), bitmap.width(),
                bitmap.height(), bitmap.depth());
  } else {
    ImGui::Text(tr("(Inactive)"));
  }
  if (is_modified) {
    ImGui::TextColored(gui::GetModifiedColor(), "%s", tr("Modified"));
  }
  const bool is_source_backed = IsSourceBackedSheet(sheet_id);
  if (is_source_backed) {
    const auto& src_sheet = game_data_->gfx_sheet_source->sheets().at(
        static_cast<uint16_t>(sheet_id));
    const std::string filename =
        std::filesystem::path(src_sheet.path).filename().string();
    ImGui::TextColored(gui::GetInfoColor(), "Source-Backed (%s)",
                       filename.c_str());
    ImGui::TextDisabled(
        "%s | %s", src_sheet.is_global ? "Expanded $DF-$FE" : "Sprite Override",
        src_sheet.is_png ? "Indexed PNG" : "Text Grid");
  }
  const std::string usage = SheetUsageSummary(static_cast<uint16_t>(sheet_id));
  if (!usage.empty())
    ImGui::TextWrapped("%s", usage.c_str());
  if (inventory_ && sheet_id < static_cast<int>(inventory_->sheets.size())) {
    const auto& entry = inventory_->sheets[sheet_id];
    if (!is_source_backed) {
      if (entry.reserved) {
        ImGui::TextColored(gui::GetErrorColor(), "%s", tr("Reserved"));
      } else if (entry.flagged) {
        ImGui::TextColored(gui::GetWarningColor(), "%s", tr("Flagged"));
      }
    }
    if (entry.has_block_stats) {
      ImGui::Text(tr("Free 16x16 blocks: %zu"), entry.FreeBlocks().size());
    }
    const auto& use = entry.usage;
    int shown = 0;
    auto chip = [&](const char* label, const std::vector<int>& ids) {
      if (ids.empty() || shown >= 3)
        return;
      ImGui::BulletText("%s: %s", label, HexList(ids).c_str());
      ++shown;
    };
    chip("Spritesets", use.spritesets);
    chip("Main blocksets", use.main_blocksets);
    chip("Room blocksets", use.room_blocksets);
    chip("OW areas", use.ow_areas_static);
    chip("Rooms (sprites)", use.rooms_sprite);
    if (!entry.labels.empty()) {
      ImGui::TextUnformatted(absl::StrJoin(entry.labels, "; ").c_str());
    }
  }
  if (const auto* sel =
          state_->PreviewPalette(static_cast<uint16_t>(sheet_id))) {
    ImGui::Text(tr("Preview: %s[%d] row %d"), sel->group.c_str(), sel->palette,
                sel->row);
  }
  ImGui::TextDisabled("%s", tr("Drag to Scratch to capture this sheet"));
  ImGui::EndTooltip();
}

void SheetBrowserPanel::DrawSearchBar() {
  ImGui::Text(tr("Search:"));
  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetHexInputWidth());
  if (ImGui::InputText("##SheetSearch", search_buffer_, sizeof(search_buffer_),
                       ImGuiInputTextFlags_CharsHexadecimal)) {
    // Parse hex input for sheet number
    if (strlen(search_buffer_) > 0) {
      int value = static_cast<int>(strtol(search_buffer_, nullptr, 16));
      if (value >= 0 && value < static_cast<int>(gfx::kGraphicsSheetCapacity) &&
          game_data_ && game_data_->sheet_store.HasSheet(value) &&
          game_data_->gfx_bitmaps[value].is_active()) {
        state_->SelectSheet(static_cast<uint16_t>(value));
        ApplyUsageDefaultPaletteIfNeeded(*state_, static_cast<uint16_t>(value),
                                         inventory_)
            .IgnoreError();
      }
    }
  }
  HOVER_HINT("Enter a loaded hex sheet number (00-FE; FF is reserved)");

  ImGui::SameLine();
  const char* mode_labels[] = {"All", "Used", "Unused", "Modified", "Source"};
  int mode = static_cast<int>(browser_mode_);
  ImGui::SetNextItemWidth(ImGui::CalcTextSize("Modified").x +
                          ImGui::GetFrameHeight() * 2);
  if (ImGui::Combo("##BrowserMode", &mode, mode_labels,
                   IM_ARRAYSIZE(mode_labels))) {
    browser_mode_ = static_cast<BrowserMode>(mode);
    show_only_modified_ = browser_mode_ == BrowserMode::kModified;
  }
  gui::AutoRegisterLastItem("combo", "Sheet browser mode");
  HOVER_HINT(
      "All sheets, table-used, unreferenced, dirty, or source-context targets");

  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_TUNE "##SheetFilters")) {
    ImGui::OpenPopup("Sheet filters");
  }
  gui::AutoRegisterLastItem("button", "Sheet filters");
  HOVER_HINT("Filter range, modified sheets, and thumbnail size");
  if (ImGui::BeginPopup("Sheet filters")) {
    ImGui::SetNextItemWidth(70);
    ImGui::DragInt("First", &filter_min_, 1.0f, 0,
                   gfx::kGraphicsSheetCapacity - 1, "%02X");
    ImGui::SetNextItemWidth(70);
    ImGui::DragInt("Last", &filter_max_, 1.0f, 0,
                   gfx::kGraphicsSheetCapacity - 1, "%02X");
    filter_min_ = std::clamp(filter_min_, 0,
                             static_cast<int>(gfx::kGraphicsSheetCapacity) - 1);
    filter_max_ = std::clamp(filter_max_, filter_min_,
                             static_cast<int>(gfx::kGraphicsSheetCapacity) - 1);
    if (ImGui::Checkbox(tr("Modified only"), &show_only_modified_)) {
      browser_mode_ =
          show_only_modified_ ? BrowserMode::kModified : BrowserMode::kAll;
    }
    ImGui::Separator();
    DrawBatchOperations();
    ImGui::EndPopup();
  }

  // Display only: recolors the Arena sheets, never the ROM or project.
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(tr("Palette:"));
  HOVER_HINT("Show every sheet in this palette; display only");
  ImGui::SameLine();
  {
    gui::IdScope palette_scope("BrowserPalette");
    DrawGraphicsPreviewPaletteSelector(
        *state_, GraphicsPaletteSelectorLayout::kInline,
        GraphicsPaletteSelectorScope::kAllSheets);
  }

  // Quick scope toggles for source-backed sheets and expanded slots ($DF-$FE).
  const size_t source_count =
      (game_data_ && game_data_->gfx_sheet_source)
          ? game_data_->gfx_sheet_source->sheets().size()
          : 0;
  auto& arena_sheets = gfx::Arena::Get().gfx_sheets();
  int expanded_active_count = 0;
  for (int i = 0xDF; i <= 0xFE && i < zelda3::kNumGfxSheets; ++i) {
    if (arena_sheets[i].is_active()) {
      ++expanded_active_count;
    }
  }
  auto draw_filter_pill = [&](const std::string& label,
                              SheetRangeFilter target) {
    const bool active = (range_filter_ == target);
    std::optional<gui::StyleColorGuard> guard;
    if (active) {
      guard.emplace(ImGuiCol_Button, gui::GetSelectedColor());
    }
    if (ImGui::SmallButton(label.c_str())) {
      range_filter_ = target;
    }
  };
  draw_filter_pill("All", SheetRangeFilter::kAll);
  if (source_count > 0) {
    ImGui::SameLine();
    draw_filter_pill(absl::StrFormat("Source (%zu)", source_count),
                     SheetRangeFilter::kSourceBacked);
    HOVER_HINT("Source-backed PNG / text-grid sheets");
  }
  if (expanded_active_count > 0) {
    ImGui::SameLine();
    draw_filter_pill(absl::StrFormat("Expanded (%d)", expanded_active_count),
                     SheetRangeFilter::kExpandedSource);
    HOVER_HINT("Expanded global sheets ($DF-$FE)");
  }
}

void SheetBrowserPanel::DrawBatchOperations() {
  if (ImGui::Button(ICON_MD_SELECT_ALL " Select All")) {
    for (int i = filter_min_; i <= filter_max_; i++) {
      state_->selected_sheets.insert(static_cast<uint16_t>(i));
    }
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_DESELECT " Clear")) {
    state_->selected_sheets.clear();
  }

  if (!state_->selected_sheets.empty()) {
    ImGui::SameLine();
    ImGui::Text(tr("(%zu selected)"), state_->selected_sheets.size());
  }

  // Thumbnail size slider
  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetSliderWidth());
  ImGui::SliderFloat("##Scale", &thumbnail_scale_, 1.0f, 4.0f, "%.1fx");
}

void SheetBrowserPanel::DrawSheetGrid() {
  ImGui::BeginChild("##SheetGridChild", ImVec2(0, 0), ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_AlwaysVerticalScrollbar);

  auto& sheets = gfx::Arena::Get().gfx_sheets();

  // Calculate thumbnail size
  const float fit_scale =
      std::min(thumbnail_scale_,
               std::max(0.25f, (ImGui::GetContentRegionAvail().x - 12) / 128));
  const float thumb_width = 128 * fit_scale;
  const float thumb_height = 32 * fit_scale;
  const float padding = 4.0f;

  // Calculate columns based on available width
  float available_width = ImGui::GetContentRegionAvail().x;
  columns_ = std::max(
      1, static_cast<int>(available_width / (thumb_width + padding * 2)));

  std::vector<int> visible_sheets;
  visible_sheets.reserve(zelda3::kNumGfxSheets);
  for (int i = filter_min_; i <= filter_max_ && i < zelda3::kNumGfxSheets;
       ++i) {
    if (!sheets[i].is_active()) {
      continue;
    }
    if (!PassesBrowserFilter(i)) {
      continue;
    }
    if (range_filter_ == SheetRangeFilter::kSourceBacked &&
        !IsSourceBackedSheet(i)) {
      continue;
    }
    if (range_filter_ == SheetRangeFilter::kExpandedSource &&
        (i < 0xDF || i > 0xFE)) {
      continue;
    }
    visible_sheets.push_back(i);
  }

  if (visible_sheets.empty()) {
    if (range_filter_ == SheetRangeFilter::kExpandedSource) {
      ImGui::TextDisabled(
          tr("No expanded source sheets ($DF-$FE) match the current filter."));
    } else if (range_filter_ == SheetRangeFilter::kSourceBacked) {
      ImGui::TextDisabled(
          tr("No source-backed sheets match the current filter."));
    }
  } else {
    const int total_rows =
        (static_cast<int>(visible_sheets.size()) + columns_ - 1) / columns_;
    const float row_height =
        thumb_height + 24.0f + ImGui::GetStyle().ItemSpacing.y;
    ImGuiListClipper clipper;
    clipper.Begin(total_rows, row_height);
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        for (int col = 0; col < columns_; ++col) {
          const size_t idx = static_cast<size_t>(row) * columns_ + col;
          if (idx >= visible_sheets.size()) {
            break;
          }
          if (col > 0) {
            ImGui::SameLine();
          }
          const int sheet_id = visible_sheets[idx];
          gui::IdScope id_scope(sheet_id);
          DrawSheetThumbnail(sheet_id, sheets[sheet_id]);
        }
      }
    }
  }

  ImGui::EndChild();
}

void SheetBrowserPanel::DrawSheetThumbnail(int sheet_id, gfx::Bitmap& bitmap) {
  const float fit_scale =
      std::min(thumbnail_scale_,
               std::max(0.25f, (ImGui::GetContentRegionAvail().x - 12) / 128));
  const float thumb_width = 128 * fit_scale;
  const float thumb_height = 32 * fit_scale;

  bool is_selected =
      state_->current_sheet_id == static_cast<uint16_t>(sheet_id);
  bool is_multi_selected =
      state_->selected_sheets.count(static_cast<uint16_t>(sheet_id)) > 0;
  bool is_modified =
      state_->modified_sheets.count(static_cast<uint16_t>(sheet_id)) > 0;

  // Selection highlight
  std::optional<gui::StyleColorGuard> sel_bg_guard;
  if (is_selected) {
    ImVec4 sel_bg = gui::GetSelectedColor();
    sel_bg.w = 0.3f;
    sel_bg_guard.emplace(ImGuiCol_ChildBg, sel_bg);
  } else if (is_multi_selected) {
    ImVec4 multi_bg = gui::GetModifiedColor();
    multi_bg.w = 0.3f;
    sel_bg_guard.emplace(ImGuiCol_ChildBg, multi_bg);
  }

  ImGui::BeginChild(absl::StrFormat("##Sheet%02X", sheet_id).c_str(),
                    ImVec2(thumb_width + 8, thumb_height + 24),
                    ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);

  gui::BitmapPreviewOptions preview_opts;
  preview_opts.canvas_size = ImVec2(thumb_width + 1, thumb_height + 1);
  preview_opts.dest_pos = ImVec2(2, 2);
  preview_opts.dest_size = ImVec2(thumb_width - 2, thumb_height - 2);
  preview_opts.grid_step = 8.0f * fit_scale;
  preview_opts.draw_context_menu = false;
  preview_opts.ensure_texture = true;

  gui::CanvasFrameOptions frame_opts;
  frame_opts.canvas_size = preview_opts.canvas_size;
  frame_opts.draw_context_menu = preview_opts.draw_context_menu;
  frame_opts.draw_grid = preview_opts.draw_grid;
  frame_opts.grid_step = preview_opts.grid_step;
  frame_opts.draw_overlay = preview_opts.draw_overlay;
  frame_opts.render_popups = preview_opts.render_popups;

  {
    thumbnail_canvas_.GetConfig().role = gui::CanvasRole::kPreviewOnly;
    auto rt = gui::BeginCanvas(thumbnail_canvas_, frame_opts);
    gui::DrawBitmapPreview(rt, bitmap, preview_opts);

    // Sheet label with modification indicator
    std::string label = absl::StrFormat("%02X", sheet_id);
    if (is_modified) {
      label += "*";
    }

    // Draw label with background
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    ImVec2 text_pos = ImGui::GetCursorScreenPos();
    ImVec2 text_size = ImGui::CalcTextSize(label.c_str());
    const gui::Color badge_tone = is_modified ? theme.warning : theme.success;
    thumbnail_canvas_.AddRectFilledAt(
        ImVec2(2, 2), ImVec2(text_size.x + 4, text_size.y + 2),
        ImGui::GetColorU32(gui::ConvertColorToImVec4(
            badge_tone.Darker(0.15f).WithAlpha(is_modified ? 0.78f : 0.71f))));

    thumbnail_canvas_.AddTextAt(ImVec2(4, 2), label,
                                ImGui::GetColorU32(gui::ConvertColorToImVec4(
                                    badge_tone.Lighter(0.25f))));
    if (is_modified) {
      // Dirty dot: unsaved pixel edits in this sheet.
      const ImVec2 dot =
          ImVec2(thumbnail_canvas_.zero_point().x + thumb_width - 8,
                 thumbnail_canvas_.zero_point().y + thumb_height - 8);
      ImGui::GetWindowDrawList()->AddCircleFilled(
          dot, 4.0f, ImGui::GetColorU32(gui::GetModifiedColor()));
    }

    const bool is_source_backed = IsSourceBackedSheet(sheet_id);
    if (is_source_backed) {
      constexpr const char* kSrcBadge = "SRC";
      const ImVec2 badge_size = ImGui::CalcTextSize(kSrcBadge);
      const ImVec2 badge_pos(thumb_width - badge_size.x - 4, 2);
      thumbnail_canvas_.AddRectFilledAt(
          badge_pos, ImVec2(badge_size.x + 4, badge_size.y + 2),
          ImGui::GetColorU32(
              gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.88f))));
      thumbnail_canvas_.AddTextAt(ImVec2(badge_pos.x + 2, badge_pos.y),
                                  kSrcBadge,
                                  ImGui::GetColorU32(gui::GetOnPrimaryVec4()));
    }

    if (inventory_.has_value() &&
        sheet_id < static_cast<int>(inventory_->sheets.size())) {
      const auto& entry = inventory_->sheets[sheet_id];
      const float block_w = preview_opts.dest_size.x / 8.0f;
      const float block_h = preview_opts.dest_size.y / 2.0f;
      if (show_free_blocks_) {
        const ImU32 free_block_color =
            ImGui::GetColorU32(gui::ConvertColorToImVec4(
                (entry.flagged ? theme.warning : theme.success)
                    .WithAlpha(0.27f)));
        for (int block : entry.FreeBlocks()) {
          thumbnail_canvas_.AddRectFilledAt(
              ImVec2(preview_opts.dest_pos.x + (block % 8) * block_w,
                     preview_opts.dest_pos.y + (block / 8) * block_h),
              ImVec2(block_w, block_h), free_block_color);
        }
      }
      const char* badge =
          is_source_backed
              ? nullptr
              : (entry.reserved ? "RES" : (entry.flagged ? "ASK" : nullptr));
      if (badge != nullptr) {
        const ImVec2 badge_size = ImGui::CalcTextSize(badge);
        const ImVec2 badge_pos(thumb_width - badge_size.x - 4, 2);
        const gui::Color status_tone =
            entry.reserved ? theme.error : theme.warning;
        thumbnail_canvas_.AddRectFilledAt(
            badge_pos, ImVec2(badge_size.x + 4, badge_size.y + 2),
            ImGui::GetColorU32(
                gui::ConvertColorToImVec4(status_tone.WithAlpha(0.86f))));
        thumbnail_canvas_.AddTextAt(
            ImVec2(badge_pos.x + 2, badge_pos.y), badge,
            ImGui::GetColorU32(gui::GetOnPrimaryVec4()));
      }
    }
    gui::EndCanvas(thumbnail_canvas_, rt, frame_opts);
  }

  // Click handling
  if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
    if (ImGui::GetIO().KeyCtrl) {
      // Ctrl+click for multi-select
      if (is_multi_selected) {
        state_->selected_sheets.erase(static_cast<uint16_t>(sheet_id));
      } else {
        state_->selected_sheets.insert(static_cast<uint16_t>(sheet_id));
      }
    } else {
      // Normal click to select
      state_->SelectSheet(static_cast<uint16_t>(sheet_id));
      ApplyUsageDefaultPaletteIfNeeded(*state_, static_cast<uint16_t>(sheet_id),
                                       inventory_)
          .IgnoreError();
    }
  }

  // Double-click to open in new tab
  if (ImGui::IsItemHovered() &&
      ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    state_->open_sheets.insert(static_cast<uint16_t>(sheet_id));
  }

  gui::BeginGfxSheetDragSource(static_cast<uint16_t>(sheet_id));

  ImGui::EndChild();

  sel_bg_guard.reset();

  // Tooltip with sheet info
  if (ImGui::IsItemHovered()) {
    DrawHoverInspector(sheet_id, bitmap);
  }
}

}  // namespace editor
}  // namespace yaze
