#include "app/editor/graphics/link_sprite_panel.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"
#include "util/log.h"
#include "zelda3/graphics/project_graphics_asset_catalog.h"
#include "zelda3/palette_constants.h"

namespace yaze {
namespace editor {
namespace {

constexpr size_t kArmorPaletteBytes = 30;  // 15 BGR555 words after index 0.

gfx::SnesPalette PaletteFromBgr555Words(const std::array<uint16_t, 16>& words) {
  gfx::SnesPalette pal;
  pal.Resize(16);
  for (size_t i = 0; i < 16; ++i) {
    pal[i] = gfx::SnesColor(words[i]);
  }
  return pal;
}

gfx::SnesPalette ReadRomArmorPalette(const Rom* rom, int armor_index) {
  gfx::SnesPalette pal;
  pal.Resize(16);
  pal[0] = gfx::SnesColor(0, 0, 0);
  if (rom != nullptr && rom->is_loaded()) {
    const uint32_t base =
        zelda3::PaletteAddress::kArmor +
        static_cast<uint32_t>(std::max(0, armor_index)) * kArmorPaletteBytes;
    if (base + kArmorPaletteBytes <= rom->size()) {
      for (size_t i = 0; i < 15; ++i) {
        auto word = rom->ReadWord(base + static_cast<uint32_t>(i * 2));
        if (word.ok()) {
          pal[i + 1] = gfx::SnesColor(*word);
        }
      }
      return pal;
    }
  }
  pal[1] = gfx::SnesColor(248, 248, 248);
  pal[2] = gfx::SnesColor(240, 216, 64);
  pal[3] = gfx::SnesColor(168, 88, 32);
  pal[4] = gfx::SnesColor(248, 208, 152);
  pal[5] = gfx::SnesColor(40, 40, 40);
  pal[6] = gfx::SnesColor(64, 184, 72);
  pal[7] = gfx::SnesColor(24, 120, 40);
  return pal;
}

bool IsPlayerOrMaskAsset(const core::CustomGfxAsset& asset) {
  return asset.category == "masks" || asset.category == "player" ||
         asset.pages.size() == LinkSpritePanel::kNumLinkSheets;
}

}  // namespace

LinkSpritePanel::LinkSpritePanel(GraphicsEditorState* state, Rom* rom)
    : state_(state), rom_(rom) {}

void LinkSpritePanel::Initialize() {
  preview_canvas_.SetCanvasSize(
      ImVec2(128 * preview_zoom_, 32 * preview_zoom_));
}

void LinkSpritePanel::RefreshCustomForms() {
  const std::string prev_asset_id =
      ActiveCustomForm() != nullptr ? ActiveCustomForm()->id : std::string();

  custom_manifest_.reset();
  mask_asset_indices_.clear();
  custom_manifest_loaded_ = true;

  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  if (project == nullptr) {
    custom_manifest_key_.clear();
    if (selected_form_index_ != 0) {
      selected_form_index_ = 0;
      sheets_loaded_ = false;
    }
    return;
  }

  custom_manifest_key_ =
      project->code_folder + "|" + project->graphics_sheets.custom_gfx_manifest;
  auto loaded = core::CustomGfxManifest::Load(*project);
  if (!loaded.ok()) {
    if (selected_form_index_ != 0) {
      selected_form_index_ = 0;
      sheets_loaded_ = false;
    }
    return;
  }

  custom_manifest_ = std::move(*loaded);
  for (size_t i = 0; i < custom_manifest_->assets.size(); ++i) {
    if (IsPlayerOrMaskAsset(custom_manifest_->assets[i])) {
      mask_asset_indices_.push_back(i);
    }
  }

  if (!prev_asset_id.empty()) {
    int found = 0;
    for (size_t i = 0; i < mask_asset_indices_.size(); ++i) {
      if (custom_manifest_->assets[mask_asset_indices_[i]].id ==
          prev_asset_id) {
        found = static_cast<int>(i) + 1;
        break;
      }
    }
    selected_form_index_ = found;
  } else if (selected_form_index_ >
             static_cast<int>(mask_asset_indices_.size())) {
    selected_form_index_ = 0;
  }
}

const core::CustomGfxAsset* LinkSpritePanel::ActiveCustomForm() const {
  if (!custom_manifest_.has_value() || selected_form_index_ <= 0) {
    return nullptr;
  }
  const size_t idx = static_cast<size_t>(selected_form_index_ - 1);
  if (idx >= mask_asset_indices_.size()) {
    return nullptr;
  }
  return &custom_manifest_->assets[mask_asset_indices_[idx]];
}

void LinkSpritePanel::Draw(bool* p_open) {
  (void)p_open;
  (void)Update();
}

absl::Status LinkSpritePanel::Update() {
  const project::YazeProject* project =
      project_getter_ ? project_getter_() : nullptr;
  const std::string desired_key =
      project != nullptr ? (project->code_folder + "|" +
                            project->graphics_sheets.custom_gfx_manifest)
                         : std::string();
  if (!custom_manifest_loaded_ || desired_key != custom_manifest_key_) {
    RefreshCustomForms();
  }

  if (!sheets_loaded_) {
    if (selected_form_index_ > 0) {
      auto status =
          LoadCustomFormSheets(static_cast<size_t>(selected_form_index_ - 1));
      if (!status.ok()) {
        ImGui::TextColored(gui::GetErrorColor(),
                           "Failed to load custom mask/player sheets: %s",
                           std::string(status.message()).c_str());
        return status;
      }
    } else if (rom_ && rom_->is_loaded()) {
      auto status = LoadLinkSheets();
      if (!status.ok()) {
        ImGui::TextColored(gui::GetErrorColor(),
                           tr("Failed to load Link sheets: %s"),
                           status.message().data());
        return status;
      }
    }
  }

  DrawToolbar();
  ImGui::Separator();

  // Split layout: left side grid, right side preview
  float panel_width = ImGui::GetContentRegionAvail().x;
  float grid_width = std::min(310.0f, panel_width * 0.42f);

  // Left column: Sheet grid
  ImGui::BeginChild("##LinkSheetGrid", ImVec2(grid_width, 0),
                    ImGuiChildFlags_Borders);
  DrawSheetGrid();
  ImGui::EndChild();

  ImGui::SameLine();

  // Right column: Preview and controls
  ImGui::BeginChild("##LinkPreviewArea", ImVec2(0, 0), ImGuiChildFlags_Borders);
  DrawPreviewCanvas();
  ImGui::Separator();
  DrawPaletteSelector();
  ImGui::Separator();
  DrawInfoPanel();
  if (!action_status_.empty()) {
    ImGui::Separator();
    ImGui::TextColored(
        action_status_is_error_ ? gui::GetErrorColor() : gui::GetSuccessColor(),
        "%s", action_status_.c_str());
  }
  ImGui::EndChild();

  return absl::OkStatus();
}

void LinkSpritePanel::DrawToolbar() {
  // Form / Mask switcher (ROM Link + all project mask/player forms).
  const auto* active_custom = ActiveCustomForm();
  const std::string current_form_label =
      active_custom != nullptr
          ? absl::StrFormat("%s [%s]", active_custom->label.c_str(),
                            active_custom->id.c_str())
          : std::string("ROM Link (Base ROM — 14 sheets)");

  ImGui::TextUnformatted("Form:");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(320.0f);
  if (ImGui::BeginCombo("##PlayerMaskFormSelect", current_form_label.c_str())) {
    if (ImGui::Selectable("ROM Link (Base ROM — 14 sheets)",
                          selected_form_index_ == 0)) {
      selected_form_index_ = 0;
      selected_sheet_ = 0;
      sheets_loaded_ = false;
      action_status_.clear();
    }
    if (custom_manifest_.has_value()) {
      for (size_t i = 0; i < mask_asset_indices_.size(); ++i) {
        const auto& asset = custom_manifest_->assets[mask_asset_indices_[i]];
        const std::string item_label =
            absl::StrFormat("%s (%zu pg)###Form_%s", asset.label.c_str(),
                            asset.pages.size(), asset.id.c_str());
        if (ImGui::Selectable(
                item_label.c_str(),
                selected_form_index_ == static_cast<int>(i) + 1)) {
          selected_form_index_ = static_cast<int>(i) + 1;
          selected_sheet_ = 0;
          sheets_loaded_ = false;
          action_status_.clear();
        }
      }
    }
    ImGui::EndCombo();
  }
  HOVER_HINT(
      "Switch between Base ROM Link and custom project Mask/Player forms "
      "(Farore, Deku, Zora, Wolf, Bunny, Minish, Garo, GBC, Moosh, Horse)");

  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_REFRESH " Reload")) {
    RefreshCustomForms();
    sheets_loaded_ = false;
    action_status_ = "Reloaded forms from manifest/ROM.";
    action_status_is_error_ = false;
  }

  if (selected_form_index_ == 0) {
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_FILE_UPLOAD " Import ZSPR")) {
      ImportZspr();
    }
    HOVER_HINT("Import a .zspr Link sprite file into ROM");

    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_RESTORE " Reset")) {
      ResetToVanilla();
    }
  } else {
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_EDIT " Edit Selected Page in Scratch Pad")) {
      OpenSheetInPixelEditor();
    }
    HOVER_HINT(
        "Opens the selected sheet page in the Graphics Scratch Pad with its "
        "palette, guardrails, and 1-click Save & Sync to Repo");
  }

  if (loaded_zspr_.has_value() && selected_form_index_ == 0) {
    ImGui::SameLine();
    ImGui::TextColored(gui::GetSuccessColor(),
                       ICON_MD_CHECK_CIRCLE " Loaded: %s",
                       loaded_zspr_->metadata.display_name.c_str());
  }

  if (has_unsaved_changes_ && selected_form_index_ == 0) {
    ImGui::SameLine();
    ImGui::TextColored(gui::GetWarningColor(), ICON_MD_EDIT " [Unsaved]");
  }
}

void LinkSpritePanel::DrawSheetGrid() {
  const auto* active_custom = ActiveCustomForm();
  if (active_custom != nullptr) {
    ImGui::Text("%s (%zu pg)", active_custom->id.c_str(), link_sheets_.size());
  } else {
    ImGui::Text(tr("Link Sheets (%zu)"), link_sheets_.size());
  }
  ImGui::Separator();

  int col = 0;
  for (int i = 0; i < static_cast<int>(link_sheets_.size()); i++) {
    if (col > 0) {
      ImGui::SameLine();
    }

    {
      gui::IdScope sheet_scope(i);
      DrawSheetThumbnail(i);
    }

    col++;
    if (col >= 4) {
      col = 0;
    }
  }
}

void LinkSpritePanel::DrawSheetThumbnail(int sheet_index) {
  if (sheet_index < 0 || sheet_index >= static_cast<int>(link_sheets_.size())) {
    return;
  }
  bool is_selected = (selected_sheet_ == sheet_index);

  std::optional<gui::StyleColorGuard> sel_bg_guard;
  if (is_selected) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    sel_bg_guard.emplace(
        ImGuiCol_ChildBg,
        gui::ConvertColorToImVec4(theme.selection_primary.WithAlpha(0.4f)));
  }

  ImGui::BeginChild(absl::StrFormat("##LinkSheet%d", sheet_index).c_str(),
                    ImVec2(kThumbnailSize + kThumbnailPadding,
                           kThumbnailSize / 4 + 26 + kThumbnailPadding),
                    ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);

  auto& sheet = link_sheets_[static_cast<size_t>(sheet_index)];
  if (sheet.is_active()) {
    if (!sheet.texture() && sheet.surface()) {
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::CREATE,
          const_cast<gfx::Bitmap*>(&sheet));
    }

    if (sheet.texture()) {
      ImVec2 cursor_pos = ImGui::GetCursorScreenPos();
      ImGui::GetWindowDrawList()->AddImage(
          (ImTextureID)(intptr_t)sheet.texture(), cursor_pos,
          ImVec2(cursor_pos.x + kThumbnailSize,
                 cursor_pos.y + kThumbnailSize / 4),
          ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE);  // 128x32 aspect
    }
  }

  if (ImGui::IsWindowHovered() &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    selected_sheet_ = sheet_index;
  }

  if (ImGui::IsWindowHovered() &&
      ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    selected_sheet_ = sheet_index;
    OpenSheetInPixelEditor();
  }

  ImGui::SetCursorPosY(ImGui::GetCursorPosY() + kThumbnailSize / 4 + 2);
  ImGui::Text("%d", sheet_index);

  ImGui::EndChild();
  sel_bg_guard.reset();

  if (ImGui::IsItemHovered()) {
    ImGui::BeginTooltip();
    const auto* active_custom = ActiveCustomForm();
    if (active_custom != nullptr &&
        static_cast<size_t>(sheet_index) < active_custom->pages.size()) {
      const auto& page = active_custom->pages[static_cast<size_t>(sheet_index)];
      ImGui::Text("%s (%s)", page.label.c_str(), page.hex.c_str());
      ImGui::TextUnformatted("Double-click to edit in Scratch Pad");
    } else {
      ImGui::Text(tr("Link Sheet %d"), sheet_index);
      ImGui::TextUnformatted(
          "Select a custom form (e.g. mc_link_sheet / farore_link) to edit & "
          "sync to repo");
    }
    ImGui::EndTooltip();
  }
}

void LinkSpritePanel::DrawPreviewCanvas() {
  if (link_sheets_.empty()) {
    ImGui::TextDisabled("No sheets loaded.");
    return;
  }
  selected_sheet_ =
      std::clamp(selected_sheet_, 0, static_cast<int>(link_sheets_.size()) - 1);

  const auto* active_custom = ActiveCustomForm();
  if (active_custom != nullptr &&
      static_cast<size_t>(selected_sheet_) < active_custom->pages.size()) {
    const auto& page =
        active_custom->pages[static_cast<size_t>(selected_sheet_)];
    ImGui::Text("Page %d Preview — %s (%s)", selected_sheet_,
                page.label.c_str(), page.hex.c_str());
  } else {
    ImGui::Text(tr("Sheet %d Preview"), selected_sheet_);
  }

  float canvas_width = std::max(128.0f, ImGui::GetContentRegionAvail().x - 16);
  float canvas_height = canvas_width / 4;  // 4:1 aspect ratio (128x32)

  preview_canvas_.SetCanvasSize(ImVec2(canvas_width, canvas_height));
  const float grid_step = 8.0f * (canvas_width / 128.0f);
  {
    gui::CanvasFrameOptions frame_opts;
    frame_opts.canvas_size = ImVec2(canvas_width, canvas_height);
    frame_opts.draw_context_menu = false;
    frame_opts.draw_grid = true;
    frame_opts.grid_step = grid_step;

    preview_canvas_.GetConfig().role = gui::CanvasRole::kPreviewOnly;
    auto rt = gui::BeginCanvas(preview_canvas_, frame_opts);

    auto& sheet = link_sheets_[static_cast<size_t>(selected_sheet_)];
    if (sheet.is_active() && sheet.texture()) {
      gui::BitmapDrawOpts draw_opts;
      draw_opts.dest_pos = ImVec2(0, 0);
      draw_opts.dest_size = ImVec2(canvas_width, canvas_height);
      draw_opts.ensure_texture = false;
      gui::DrawBitmap(rt, sheet, draw_opts);
    }

    gui::EndCanvas(preview_canvas_, rt, frame_opts);
  }

  ImGui::Spacing();

  const char* edit_btn_label = active_custom != nullptr
                                   ? ICON_MD_EDIT " Open Page in Pixel Editor"
                                   : ICON_MD_EDIT " Open in Pixel Editor";
  if (ImGui::Button(edit_btn_label)) {
    OpenSheetInPixelEditor();
  }
  HOVER_HINT(
      "Open the selected sheet page in the Graphics Scratch Pad for pixel "
      "editing and 1-click Save & Sync to Repo");

  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetSliderWidth());
  ImGui::SliderFloat(tr("Zoom"), &preview_zoom_, 1.0f, 8.0f, "%.1fx");
}

void LinkSpritePanel::DrawPaletteSelector() {
  const auto* active_custom = ActiveCustomForm();
  if (active_custom != nullptr) {
    ImGui::Text("Form Palette: %s", active_custom->palette_label.empty()
                                        ? active_custom->yaze_pal.c_str()
                                        : active_custom->palette_label.c_str());
    return;
  }

  ImGui::Text(tr("Display Palette:"));
  ImGui::SameLine();

  const char* palette_names[] = {"Green Mail", "Blue Mail", "Red Mail",
                                 "Bunny"};
  int current = static_cast<int>(selected_palette_);

  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetComboWidth());
  if (ImGui::Combo("##PaletteSelect", &current, palette_names, 4)) {
    selected_palette_ = static_cast<PaletteType>(current);
    ApplySelectedPalette();
  }
  HOVER_HINT("Change the display palette for ROM Link preview");
}

void LinkSpritePanel::DrawInfoPanel() {
  const auto* active_custom = ActiveCustomForm();
  if (active_custom != nullptr) {
    ImGui::TextUnformatted("Custom Form Info:");
    ImGui::BulletText("Asset ID: %s (%s)", active_custom->id.c_str(),
                      active_custom->category.c_str());
    ImGui::BulletText("Source BIN: %s", active_custom->yaze_4bpp_bin.c_str());
    ImGui::BulletText("%zu pages (%dx%d, %dBPP)", active_custom->pages.size(),
                      active_custom->sheet_width, active_custom->sheet_height,
                      active_custom->bpp);
    if (!active_custom->dma_budget.empty()) {
      ImGui::BulletText("Budget: %s", active_custom->dma_budget.c_str());
    }
    return;
  }

  ImGui::Text(tr("Info:"));
  ImGui::BulletText(tr("896 total tiles (8x8 each)"));
  ImGui::BulletText(tr("14 graphics sheets (4BPP)"));
  if (!mask_asset_indices_.empty()) {
    ImGui::BulletText("Project forms available: %zu (use Form dropdown above)",
                      mask_asset_indices_.size());
  }

  if (loaded_zspr_.has_value()) {
    ImGui::Separator();
    ImGui::Text(tr("Loaded ZSPR:"));
    ImGui::BulletText(tr("Name: %s"),
                      loaded_zspr_->metadata.display_name.c_str());
    ImGui::BulletText(tr("Author: %s"), loaded_zspr_->metadata.author.c_str());
    ImGui::BulletText(tr("Tiles: %zu"), loaded_zspr_->tile_count());
  }
}

void LinkSpritePanel::ImportZspr() {
  auto file_path = util::FileDialogWrapper::ShowOpenFileDialog();
  if (file_path.empty()) {
    return;
  }

  LOG_INFO("LinkSpritePanel", "Importing ZSPR: %s", file_path.c_str());

  auto zspr_result = gfx::ZsprLoader::LoadFromFile(file_path);
  if (!zspr_result.ok()) {
    action_status_ =
        "Failed to load ZSPR: " + std::string(zspr_result.status().message());
    action_status_is_error_ = true;
    return;
  }

  loaded_zspr_ = std::move(zspr_result.value());
  if (!loaded_zspr_->is_link_sprite()) {
    action_status_ = "ZSPR is not a Link sprite";
    action_status_is_error_ = true;
    loaded_zspr_.reset();
    return;
  }

  if (rom_ && rom_->is_loaded()) {
    auto status = gfx::ZsprLoader::ApplyToRom(*rom_, *loaded_zspr_);
    if (!status.ok()) {
      action_status_ =
          "Failed to apply ZSPR to ROM: " + std::string(status.message());
      action_status_is_error_ = true;
      return;
    }

    (void)gfx::ZsprLoader::ApplyPaletteToRom(*rom_, *loaded_zspr_);
    sheets_loaded_ = false;
    has_unsaved_changes_ = true;
    action_status_ = absl::StrFormat("Imported ZSPR '%s' to ROM",
                                     loaded_zspr_->metadata.display_name);
    action_status_is_error_ = false;
  }
}

void LinkSpritePanel::ResetToVanilla() {
  loaded_zspr_.reset();
  sheets_loaded_ = false;
  action_status_ = "Reloaded Link sheets from current ROM.";
  action_status_is_error_ = false;
}

void LinkSpritePanel::OpenSheetInPixelEditor() {
  const auto* active_custom = ActiveCustomForm();
  if (active_custom != nullptr) {
    if (!custom_sheet_opener_ || !custom_manifest_.has_value()) {
      action_status_ = "Custom sheet scratch editor callback is unavailable.";
      action_status_is_error_ = true;
      return;
    }
    const size_t page_idx = static_cast<size_t>(std::clamp(
        selected_sheet_, 0,
        std::max(0, static_cast<int>(active_custom->pages.size()) - 1)));
    const auto status =
        custom_sheet_opener_(*custom_manifest_, *active_custom, page_idx);
    if (status.ok()) {
      action_status_ = absl::StrFormat(
          "Opened %s page %zu in Pixel Editor (4bpp) & Scratch — edit and "
          "click Save & Sync.",
          active_custom->id.c_str(), page_idx);
      action_status_is_error_ = false;
    } else {
      action_status_ = std::string(status.message());
      action_status_is_error_ = true;
    }
    return;
  }

  // If ROM Link is selected and the project has a source-backed human sheet
  // (e.g. mc_link_sheet), guide the user cleanly or open it directly.
  if (custom_manifest_.has_value()) {
    for (size_t i = 0; i < mask_asset_indices_.size(); ++i) {
      const auto& candidate = custom_manifest_->assets[mask_asset_indices_[i]];
      if (candidate.pages.size() == kNumLinkSheets &&
          candidate.category == "player") {
        if (custom_sheet_opener_) {
          const auto st = custom_sheet_opener_(
              *custom_manifest_, candidate,
              static_cast<size_t>(
                  std::clamp(selected_sheet_, 0, kNumLinkSheets - 1)));
          if (st.ok()) {
            action_status_ = absl::StrFormat(
                "Opened source player sheet '%s' page %d in Pixel Editor "
                "(4bpp) & Scratch.",
                candidate.id.c_str(), selected_sheet_);
            action_status_is_error_ = false;
            return;
          }
        }
      }
    }
  }
  action_status_ =
      "Select a custom Mask/Player form in the Form dropdown to edit in "
      "Scratch Pad, or use Import ZSPR for Base ROM Link.";
  action_status_is_error_ = false;
}

absl::Status LinkSpritePanel::LoadLinkSheets() {
  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  auto result = zelda3::LoadLinkGraphics(*rom_);
  if (!result.ok()) {
    return result.status();
  }

  link_sheets_.clear();
  link_sheets_.reserve(kNumLinkSheets);
  for (auto& sheet : result.value()) {
    link_sheets_.push_back(std::move(sheet));
  }
  sheets_loaded_ = true;
  ApplySelectedPalette();
  return absl::OkStatus();
}

absl::Status LinkSpritePanel::LoadCustomFormSheets(size_t form_list_index) {
  if (!custom_manifest_.has_value() ||
      form_list_index >= mask_asset_indices_.size()) {
    return absl::InvalidArgumentError("Invalid custom mask form index");
  }
  const auto& manifest = *custom_manifest_;
  const auto& asset = manifest.assets[mask_asset_indices_[form_list_index]];
  auto bin_path = core::ResolveCustomGfxAssetPath(
      std::filesystem::path(manifest.code_root), asset.yaze_4bpp_bin);
  if (!bin_path.ok()) {
    return bin_path.status();
  }

  std::ifstream input(*bin_path, std::ios::binary);
  if (!input) {
    return absl::NotFoundError("Cannot open custom form BIN: " +
                               bin_path->string());
  }
  std::vector<uint8_t> raw((std::istreambuf_iterator<char>(input)), {});

  const size_t page_bytes = static_cast<size_t>(64 * 8 * asset.bpp);
  link_sheets_.clear();
  link_sheets_.reserve(asset.pages.size());

  for (const auto& page : asset.pages) {
    if (page.offset + page_bytes > raw.size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Page %s offset out of range for %s", page.hex, asset.id));
    }
    std::vector<uint8_t> chunk(
        raw.begin() + static_cast<ptrdiff_t>(page.offset),
        raw.begin() + static_cast<ptrdiff_t>(page.offset + page_bytes));
    auto decoded = zelda3::DecodePlanarSnesGraphics(chunk, asset.bpp, 16);
    if (!decoded.ok()) {
      return decoded.status();
    }
    gfx::Bitmap bmp;
    bmp.Create(decoded->width, decoded->height, 8, decoded->pixels);
    bmp.metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;

    gfx::SnesPalette pal = ReadRomArmorPalette(rom_, 0);
    auto pal_path = core::ResolveCustomGfxPalettePath(manifest, asset, page);
    if (pal_path.ok()) {
      auto words = core::LoadBgr555PaletteFile(*pal_path);
      if (words.ok()) {
        pal = PaletteFromBgr555Words(*words);
      }
    }
    bmp.SetPaletteWithTransparent(pal, 0);
    link_sheets_.push_back(std::move(bmp));
  }

  for (auto& sheet : link_sheets_) {
    if (sheet.is_active() && sheet.surface()) {
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::CREATE, &sheet);
    }
  }

  sheets_loaded_ = true;
  selected_sheet_ =
      std::clamp(selected_sheet_, 0,
                 std::max(0, static_cast<int>(link_sheets_.size()) - 1));
  return absl::OkStatus();
}

void LinkSpritePanel::ApplySelectedPalette() {
  if (selected_form_index_ != 0) {
    return;
  }
  const gfx::SnesPalette palette =
      ReadRomArmorPalette(rom_, static_cast<int>(selected_palette_));
  for (auto& sheet : link_sheets_) {
    if (sheet.is_active() && sheet.surface()) {
      sheet.SetPaletteWithTransparent(palette, 0);
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::UPDATE, &sheet);
    }
  }
}

const char* LinkSpritePanel::GetPaletteName(PaletteType type) {
  switch (type) {
    case PaletteType::kGreenMail:
      return "Green Mail";
    case PaletteType::kBlueMail:
      return "Blue Mail";
    case PaletteType::kRedMail:
      return "Red Mail";
    case PaletteType::kBunny:
      return "Bunny";
    default:
      return "Unknown";
  }
}

}  // namespace editor
}  // namespace yaze
