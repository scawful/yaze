#include "app/editor/graphics/link_sprite_panel.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/themed_widgets.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "core/palette_preset_library.h"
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
constexpr uint32_t kLinkGfxBaseUS = gfx::ZsprLoader::kLinkGfxBaseUS;
constexpr uint32_t kLinkPaletteBase = gfx::ZsprLoader::kLinkPaletteBaseUS;
constexpr uint32_t kLinkGloveBase = gfx::ZsprLoader::kLinkGloveColorsOffsetUS;
constexpr size_t kLinkPaletteTotalBytes =
    gfx::ZsprLoader::kExpectedPaletteDataSize;
constexpr size_t kMaxScannedZsprFiles = 512;

void CopyTextToBuf(const std::string& text, char* buf, size_t buf_size) {
  if (!buf || buf_size == 0) {
    return;
  }
  std::strncpy(buf, text.c_str(), buf_size - 1);
  buf[buf_size - 1] = '\0';
}

std::string ToLowerAscii(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return out;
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

std::array<uint16_t, 16> ExtractMailWordsFromZspr(const gfx::ZsprData& zspr,
                                                  int mail_index) {
  std::array<uint16_t, 16> words{};
  words[0] = 0x0000;
  const int clamped = std::clamp(mail_index, 0, 3);
  const size_t base = static_cast<size_t>(clamped) * kArmorPaletteBytes;
  if (base + kArmorPaletteBytes > zspr.palette_data.size()) {
    return words;
  }
  for (size_t i = 0; i < 15; ++i) {
    const uint16_t lo = zspr.palette_data[base + i * 2];
    const uint16_t hi = zspr.palette_data[base + i * 2 + 1];
    words[i + 1] = static_cast<uint16_t>((lo | (hi << 8)) & 0x7FFFu);
  }
  return words;
}

std::vector<SDL_Color> BuildSdlPaletteFromWords(
    const std::array<uint16_t, 16>& words) {
  std::vector<SDL_Color> colors(16);
  for (size_t i = 0; i < 16; ++i) {
    const uint16_t c = words[i];
    colors[i] = {static_cast<Uint8>((c & 31) * 255 / 31),
                 static_cast<Uint8>(((c >> 5) & 31) * 255 / 31),
                 static_cast<Uint8>(((c >> 10) & 31) * 255 / 31),
                 static_cast<Uint8>(i == 0 ? 0 : 255)};
  }
  return colors;
}

std::vector<SDL_Color> BuildSdlPaletteFromSnes(const gfx::SnesPalette& pal) {
  std::vector<SDL_Color> colors(16, SDL_Color{0, 0, 0, 255});
  colors[0] = {0, 0, 0, 0};
  for (size_t i = 1; i < 16 && i < pal.size(); ++i) {
    const auto rgb = pal[i].rgb();
    colors[i] = {static_cast<Uint8>(rgb.x), static_cast<Uint8>(rgb.y),
                 static_cast<Uint8>(rgb.z), 255};
  }
  return colors;
}

void DrawClippedFormLabel(ImDrawList* draw, ImVec2 pos, float max_width,
                          ImU32 color, const std::string& text) {
  const ImVec2 full = ImGui::CalcTextSize(text.c_str());
  if (full.x <= max_width) {
    draw->AddText(pos, color, text.c_str());
    return;
  }
  const float ell_w = ImGui::CalcTextSize("...").x;
  const float right = pos.x + std::max(0.0f, max_width - ell_w);
  draw->PushClipRect(pos, ImVec2(right, pos.y + full.y + 2.0f), true);
  draw->AddText(pos, color, text.c_str());
  draw->PopClipRect();
  if (max_width >= ell_w) {
    draw->AddText(ImVec2(right, pos.y), color, "...");
  }
}

void AppendWordsToMailBytes(const std::array<uint16_t, 16>& words,
                            std::vector<uint8_t>& out) {
  for (size_t i = 1; i < 16; ++i) {
    out.push_back(static_cast<uint8_t>(words[i] & 0xFFu));
    out.push_back(static_cast<uint8_t>((words[i] >> 8) & 0xFFu));
  }
}

}  // namespace

bool LinkSpritePanel::IsFormAsset(const core::CustomGfxAsset& asset) {
  return asset.category == "masks" || asset.category == "wardrobe" ||
         asset.category == "player" || asset.pages.size() == kNumLinkSheets ||
         asset.max_bytes == gfx::ZsprLoader::kExpectedSpriteDataSize ||
         (asset.sheet_width == 128 && asset.sheet_height == 448);
}

bool LinkSpritePanel::MatchesCategoryFilter(const core::CustomGfxAsset& asset,
                                            FormCategoryFilter filter) {
  switch (filter) {
    case FormCategoryFilter::kAll:
      return true;
    case FormCategoryFilter::kMasks:
      return asset.category == "masks";
    case FormCategoryFilter::kWardrobe:
      return asset.category == "wardrobe";
    case FormCategoryFilter::kPlayer:
      return asset.category == "player";
    default:
      return true;
  }
}

LinkSpritePanel::LinkSpritePanel(GraphicsEditorState* state, Rom* rom)
    : state_(state), rom_(rom) {}

LinkSpritePanel::~LinkSpritePanel() {
  RetireLoadedSheets();
  RetirePreviewZsprSheets();
  if (owned_preview_cache_) {
    owned_preview_cache_->Clear();
  }
}

void LinkSpritePanel::RetireLoadedSheets() {
  for (auto& sheet : link_sheets_) {
    gfx::Arena::Get().RetireBitmap(sheet);
  }
  link_sheets_.clear();
}

void LinkSpritePanel::RetirePreviewZsprSheets() {
  for (auto& sheet : preview_zspr_sheets_) {
    gfx::Arena::Get().RetireBitmap(sheet);
  }
  preview_zspr_sheets_.clear();
  preview_zspr_sheet_pixels_.clear();
}

CustomGfxPreviewCache& LinkSpritePanel::PreviewCache() {
  if (external_preview_cache_ != nullptr) {
    return *external_preview_cache_;
  }
  if (!owned_preview_cache_) {
    owned_preview_cache_ = std::make_unique<CustomGfxPreviewCache>();
  }
  return *owned_preview_cache_;
}

void LinkSpritePanel::Initialize() {
  preview_canvas_.SetCanvasSize(
      ImVec2(128 * preview_zoom_, 32 * preview_zoom_));
}

void LinkSpritePanel::SetRom(Rom* rom, uint64_t reload_generation,
                             bool force_reload) {
  const bool rom_changed = (rom_ != rom);
  const bool generation_changed =
      reload_generation != 0 && reload_generation != rom_reload_generation_;
  if (reload_generation != 0) {
    rom_reload_generation_ = reload_generation;
  }
  rom_ = rom;
  if (rom_changed || generation_changed || force_reload) {
    RetireLoadedSheets();
    sheets_loaded_ = false;
    load_status_ = absl::OkStatus();
    custom_manifest_loaded_ = false;
    custom_manifest_key_.clear();
    loaded_zspr_.reset();
    pre_import_backup_.reset();
    confirm_reset_to_pre_import_ = false;
    is_playing_ = false;
    playback_accum_seconds_ = 0.0f;
    has_unsaved_changes_ = false;
    action_status_.clear();
    action_status_is_error_ = false;
    last_seeded_export_form_ = -1;
    PreviewCache().Clear();
  }
}

void LinkSpritePanel::SetActionStatus(const std::string& message, bool is_error,
                                      bool emit_toast) {
  action_status_ = message;
  action_status_is_error_ = is_error;
  if (emit_toast && toast_manager_ != nullptr && !message.empty()) {
    toast_manager_->Show(message,
                         is_error ? ToastType::kError : ToastType::kSuccess);
  }
}

bool LinkSpritePanel::CanHandlePlaybackShortcuts(bool window_focused,
                                                 bool want_text_input,
                                                 bool any_popup_open,
                                                 bool has_modifier) {
  return window_focused && !want_text_input && !any_popup_open && !has_modifier;
}

void LinkSpritePanel::set_playback_fps(float fps) {
  playback_fps_ = std::clamp(fps, 1.0f, 30.0f);
}

void LinkSpritePanel::TogglePlayback() {
  if (link_sheets_.size() <= 1) {
    is_playing_ = false;
    return;
  }
  is_playing_ = !is_playing_;
  playback_accum_seconds_ = 0.0f;
}

void LinkSpritePanel::StepSheet(int delta) {
  if (link_sheets_.empty()) {
    return;
  }
  is_playing_ = false;
  playback_accum_seconds_ = 0.0f;
  const int count = static_cast<int>(link_sheets_.size());
  selected_sheet_ = ((selected_sheet_ + delta) % count + count) % count;
}

void LinkSpritePanel::AdvancePlayback(float delta_seconds) {
  if (!is_playing_ || link_sheets_.size() <= 1 || delta_seconds <= 0.0f) {
    return;
  }
  const float frame_duration = 1.0f / std::clamp(playback_fps_, 1.0f, 30.0f);
  playback_accum_seconds_ += std::min(delta_seconds, 0.25f);
  while (playback_accum_seconds_ >= frame_duration) {
    playback_accum_seconds_ -= frame_duration;
    selected_sheet_ =
        (selected_sheet_ + 1) % static_cast<int>(link_sheets_.size());
  }
}

void LinkSpritePanel::RequestResetConfirmation() {
  if (pre_import_backup_.has_value()) {
    confirm_reset_to_pre_import_ = true;
  }
}

void LinkSpritePanel::CancelResetConfirmation() {
  confirm_reset_to_pre_import_ = false;
}

void LinkSpritePanel::ConfirmResetToPreImport() {
  if (!confirm_reset_to_pre_import_) {
    return;
  }
  confirm_reset_to_pre_import_ = false;
  ResetToVanilla();
}

void LinkSpritePanel::HandlePlaybackShortcuts() {
  const ImGuiIO& io = ImGui::GetIO();
  const bool focused =
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  const bool any_popup = ImGui::IsPopupOpen(
      "", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
  const bool has_modifier = io.KeyCtrl || io.KeyAlt || io.KeySuper;

  if (focused && confirm_reset_to_pre_import_ &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    CancelResetConfirmation();
  }
  if (!CanHandlePlaybackShortcuts(focused, io.WantTextInput, any_popup,
                                  has_modifier)) {
    return;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
    TogglePlayback();
  } else if (ImGui::IsKeyPressed(ImGuiKey_Comma, true)) {
    StepSheet(-1);
  } else if (ImGui::IsKeyPressed(ImGuiKey_Period, true)) {
    StepSheet(1);
  }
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
      load_status_ = absl::OkStatus();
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
      load_status_ = absl::OkStatus();
    }
    return;
  }

  custom_manifest_ = std::move(*loaded);
  for (size_t i = 0; i < custom_manifest_->assets.size(); ++i) {
    if (IsFormAsset(custom_manifest_->assets[i])) {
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
  if (!mask_asset_indices_.empty()) {
    zspr_import_target_form_idx_ =
        std::clamp(zspr_import_target_form_idx_, 0,
                   static_cast<int>(mask_asset_indices_.size()) - 1);
  } else {
    zspr_import_target_form_idx_ = 0;
  }
}

std::vector<int> LinkSpritePanel::VisibleCustomFormIndices() const {
  std::vector<int> result;
  if (!custom_manifest_.has_value()) {
    return result;
  }
  for (size_t i = 0; i < mask_asset_indices_.size(); ++i) {
    const auto& asset = custom_manifest_->assets[mask_asset_indices_[i]];
    if (MatchesCategoryFilter(asset, form_category_filter_)) {
      result.push_back(static_cast<int>(i) + 1);
    }
  }
  return result;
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

void LinkSpritePanel::NotifyCustomSheetSynced(const std::string& asset_id,
                                              size_t page_index) {
  PreviewCache().InvalidatePage(asset_id, page_index);
  const auto* active = ActiveCustomForm();
  if (active != nullptr && active->id == asset_id) {
    sheets_loaded_ = false;
    load_status_ = absl::OkStatus();
  }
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

  if (last_seeded_export_form_ != selected_form_index_) {
    SeedExportMetadataFromActiveForm();
  }

  if (!sheets_loaded_ && load_status_.ok()) {
    if (selected_form_index_ > 0) {
      auto status =
          LoadCustomFormSheets(static_cast<size_t>(selected_form_index_ - 1));
      if (!status.ok()) {
        RetireLoadedSheets();
        load_status_ = status;
      }
    } else if (rom_ && rom_->is_loaded()) {
      auto status = LoadLinkSheets();
      if (!status.ok()) {
        RetireLoadedSheets();
        load_status_ = status;
      }
    }
  }

  HandlePlaybackShortcuts();
  AdvancePlayback(ImGui::GetIO().DeltaTime);

  DrawToolbar();
  if (custom_manifest_.has_value() && !mask_asset_indices_.empty()) {
    DrawVisualFormStrip();
  }
  ImGui::Separator();

  if (!load_status_.ok()) {
    ImGui::TextColored(gui::GetErrorColor(),
                       selected_form_index_ > 0
                           ? "Failed to load custom player/mask sheets: %s"
                           : tr("Failed to load Link sheets: %s"),
                       std::string(load_status_.message()).c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_REFRESH " Retry")) {
      sheets_loaded_ = false;
      load_status_ = absl::OkStatus();
    }
    gui::AutoRegisterLastItem("button", "Retry form load");
    return load_status_;
  }

  // Split layout: left side grid, right side studio tabs
  const float panel_width = ImGui::GetContentRegionAvail().x;
  const float grid_width =
      std::min(ImGui::GetFontSize() * 22.0f, panel_width * 0.42f);

  ImGui::BeginChild("##LinkSheetGrid", ImVec2(grid_width, 0),
                    ImGuiChildFlags_Borders);
  DrawSheetGrid();
  ImGui::EndChild();

  ImGui::SameLine();

  ImGui::BeginChild("##LinkPreviewArea", ImVec2(0, 0), ImGuiChildFlags_Borders);
  if (gui::BeginThemedTabBar("##LinkStudioTabs")) {
    if (ImGui::BeginTabItem(ICON_MD_IMAGE " Sheet Preview")) {
      DrawPreviewCanvas();
      ImGui::Separator();
      DrawPaletteSelector();
      ImGui::Separator();
      DrawInfoPanel();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(ICON_MD_COLLECTIONS " ZSPR Library & Export")) {
      DrawZsprLibraryTab();
      ImGui::EndTabItem();
    }
    gui::EndThemedTabBar();
  }

  if (!action_status_.empty()) {
    ImGui::Separator();
    const char* status_icon =
        action_status_is_error_ ? ICON_MD_ERROR_OUTLINE : ICON_MD_CHECK_CIRCLE;
    const ImVec4 status_col =
        action_status_is_error_ ? gui::GetErrorColor() : gui::GetSuccessColor();
    gui::StyleColorGuard status_guard(ImGuiCol_Text, status_col);
    ImGui::TextWrapped("%s %s", status_icon, action_status_.c_str());
  }
  ImGui::EndChild();

  return absl::OkStatus();
}

LinkSpritePanel::SelectedLinkForm LinkSpritePanel::selected_form() const {
  SelectedLinkForm form;
  form.index = selected_form_index_;
  if (selected_form_index_ <= 0) {
    form.id = "rom_link";
    form.label = "ROM Link";
    form.category = "rom_link";
    return form;
  }
  const size_t slot = static_cast<size_t>(selected_form_index_ - 1);
  if (!custom_manifest_.has_value() || slot >= mask_asset_indices_.size()) {
    return form;
  }
  const size_t asset_index = mask_asset_indices_[slot];
  if (asset_index >= custom_manifest_->assets.size()) {
    return form;
  }
  const auto& asset = custom_manifest_->assets[asset_index];
  form.id = asset.id;
  form.label = asset.label.empty() ? asset.id : asset.label;
  form.category = asset.category;
  return form;
}

absl::Status LinkSpritePanel::SelectForm(int index) {
  const int total_forms = 1 + static_cast<int>(mask_asset_indices_.size());
  if (index < 0 || index >= total_forms) {
    return absl::OutOfRangeError(
        "Form index is outside the loaded mask and wardrobe list");
  }
  if (selected_form_index_ == index) {
    return absl::OkStatus();
  }
  selected_form_index_ = index;
  selected_sheet_ = 0;
  is_playing_ = false;
  playback_accum_seconds_ = 0.0f;
  confirm_reset_to_pre_import_ = false;
  sheets_loaded_ = false;
  load_status_ = absl::OkStatus();
  action_status_.clear();
  if (index > 0) {
    zspr_import_target_form_idx_ = index - 1;
  }
  SeedExportMetadataFromActiveForm();
  return absl::OkStatus();
}

void LinkSpritePanel::DrawToolbar() {
  const auto* active_custom = ActiveCustomForm();
  const int total_forms = 1 + static_cast<int>(mask_asset_indices_.size());

  if (total_forms > 1) {
    const float nav_size = ImGui::GetFrameHeight();
    {
      const bool prev_disabled = selected_form_index_ <= 0;
      gui::DisabledScope prev_dis(prev_disabled);
      if (gui::CenteredIconButton(ICON_MD_CHEVRON_LEFT "##PrevForm",
                                  nav_size) &&
          !prev_disabled) {
        (void)SelectForm(selected_form_index_ - 1);
      }
      gui::AutoRegisterLastItem("button", "Previous form");
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", prev_disabled
                                    ? tr("Already on the first form (ROM Link)")
                                    : tr("Previous player/mask/wardrobe form"));
      }
    }
    ImGui::SameLine();
    {
      const bool next_disabled = selected_form_index_ + 1 >= total_forms;
      gui::DisabledScope next_dis(next_disabled);
      if (gui::CenteredIconButton(ICON_MD_CHEVRON_RIGHT "##NextForm",
                                  nav_size) &&
          !next_disabled) {
        (void)SelectForm(selected_form_index_ + 1);
      }
      gui::AutoRegisterLastItem("button", "Next form");
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", next_disabled
                                    ? tr("Already on the last form")
                                    : tr("Next player/mask/wardrobe form"));
      }
    }
    ImGui::SameLine();
  }

  {
    gui::ScopedTabularFont tabular;
    if (active_custom != nullptr) {
      ImGui::TextColored(gui::GetInfoColor(), "%s (%zu pg)",
                         active_custom->label.c_str(),
                         active_custom->pages.size());
    } else {
      ImGui::TextUnformatted("ROM Link (Base ROM — 14 sheets)");
    }
  }

  ImGui::SameLine();
  const char* reload_label = selected_form_index_ == 0
                                 ? ICON_MD_REFRESH " Reload from ROM"
                                 : ICON_MD_REFRESH " Reload";
  if (ImGui::SmallButton(reload_label)) {
    PreviewCache().Clear();
    RefreshCustomForms();
    sheets_loaded_ = false;
    load_status_ = absl::OkStatus();
    SetActionStatus(selected_form_index_ == 0
                        ? "Reloaded Link sheets from current ROM."
                        : "Reloaded forms from manifest.",
                    /*is_error=*/false, /*emit_toast=*/true);
  }

  if (selected_form_index_ == 0) {
    ImGui::SameLine();
    {
      const bool no_rom = (rom_ == nullptr || !rom_->is_loaded());
      gui::DisabledScope import_dis(no_rom);
      if (ImGui::Button(ICON_MD_FILE_UPLOAD " Import ZSPR") && !no_rom) {
        ImportZspr();
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s", no_rom ? tr("Load a ROM before importing a .zspr Link sprite")
                         : tr("Import a .zspr Link sprite file into ROM"));
      }
    }

    ImGui::SameLine();
    if (confirm_reset_to_pre_import_ && pre_import_backup_.has_value()) {
      {
        gui::StyleColorGuard warn_btn(ImGuiCol_Button, gui::GetErrorColor());
        if (ImGui::Button(ICON_MD_WARNING " Confirm Reset")) {
          ConfirmResetToPreImport();
        }
      }
      HOVER_HINT(
          "Confirm restoring ROM Link graphics, mail palettes, and gloves to "
          "pre-import state");
      ImGui::SameLine();
      if (ImGui::Button(tr("Cancel##CancelResetPreImport"))) {
        CancelResetConfirmation();
      }
      HOVER_HINT("Keep imported ZSPR changes (Esc)");
    } else {
      const bool no_backup = !pre_import_backup_.has_value();
      gui::DisabledScope reset_dis(no_backup);
      if (ImGui::Button(ICON_MD_RESTORE " Reset to Pre-Import") && !no_backup) {
        RequestResetConfirmation();
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s",
            no_backup
                ? tr("Import a .zspr first to capture a pre-import backup")
                : tr("Restore ROM Link graphics, mail palettes, and gloves to "
                     "pre-import (asks for confirmation)"));
      }
    }
  } else {
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_EDIT " Edit Page in Pixel Editor")) {
      OpenSheetInPixelEditor();
    }
    HOVER_HINT(
        "Opens the selected sheet page in the Pixel Editor with its palette, "
        "guardrails, and 1-click Save & Sync to Repo");
  }

  ImGui::SameLine();
  {
    const bool cannot_export =
        active_custom == nullptr && (rom_ == nullptr || !rom_->is_loaded());
    gui::DisabledScope export_dis(cannot_export);
    if (ImGui::SmallButton(ICON_MD_FILE_DOWNLOAD " Export .zspr") &&
        !cannot_export) {
      const std::string default_name =
          active_custom != nullptr ? active_custom->id : "link_sprite";
      const std::string save_path =
          util::FileDialogWrapper::ShowSaveFileDialog(default_name, "zspr");
      if (!save_path.empty()) {
        gfx::ZsprMetadata meta;
        meta.display_name = export_display_name_.data();
        meta.author = export_author_.data();
        meta.author_rom_name = export_rom_name_.data();
        meta.version = gfx::ZsprLoader::kCurrentVersion;
        meta.sprite_type = gfx::ZsprLoader::kLinkSpriteType;
        const auto status = ExportActiveFormToZsprFile(save_path, meta);
        SetActionStatus(
            status.ok() ? ("Exported ZSPR: " + save_path)
                        : ("Export failed: " + std::string(status.message())),
            !status.ok(), /*emit_toast=*/true);
      }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "%s", cannot_export
                    ? tr("Load a ROM before exporting ROM Link as .zspr")
                    : tr("Export the active Link, Mask, or Wardrobe form as "
                         ".zspr"));
    }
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

  ImGui::SameLine();
  if (gui::ToggleButton("Hover Details##LinkSpriteHoverDetails",
                        show_hover_details_)) {
    show_hover_details_ = !show_hover_details_;
  }
  HOVER_HINT(
      "Show magnified page preview & metadata tooltips on hover (or hold Alt "
      "to peek)");
}

void LinkSpritePanel::DrawVisualFormStrip() {
  if (!custom_manifest_.has_value() || mask_asset_indices_.empty()) {
    return;
  }

  // Category filter counts + responsive buttons
  int count_masks = 0;
  int count_wardrobe = 0;
  int count_player = 0;
  for (size_t idx : mask_asset_indices_) {
    const auto& cat = custom_manifest_->assets[idx].category;
    if (cat == "masks") {
      ++count_masks;
    } else if (cat == "wardrobe") {
      ++count_wardrobe;
    } else if (cat == "player") {
      ++count_player;
    }
  }

  auto draw_filter_btn = [&](const char* label, FormCategoryFilter filter) {
    const bool selected = (form_category_filter_ == filter);
    std::optional<gui::StyleColorGuard> guard;
    if (selected) {
      guard.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    if (ImGui::SmallButton(label)) {
      form_category_filter_ = filter;
    }
    gui::AutoRegisterLastItem("button", label);
  };

  {
    gui::ScopedTabularFont tabular;
    draw_filter_btn(
        absl::StrFormat("All (%zu)##FormFilterAll", mask_asset_indices_.size())
            .c_str(),
        FormCategoryFilter::kAll);
    ImGui::SameLine();
    draw_filter_btn(
        absl::StrFormat("Masks (%d)##FormFilterMasks", count_masks).c_str(),
        FormCategoryFilter::kMasks);
    ImGui::SameLine();
    draw_filter_btn(
        absl::StrFormat("Wardrobe (%d)##FormFilterWardrobe", count_wardrobe)
            .c_str(),
        FormCategoryFilter::kWardrobe);
    ImGui::SameLine();
    draw_filter_btn(
        absl::StrFormat("Player (%d)##FormFilterPlayer", count_player).c_str(),
        FormCategoryFilter::kPlayer);
  }

  auto& cache = PreviewCache();
  cache.BeginFrame(8);

  const float em = ImGui::GetFontSize();
  const float line_h = ImGui::GetTextLineHeight();
  const float card_w = em * 9.5f;
  const float thumb_w = card_w - em * 0.75f;
  const float thumb_h = thumb_w * 0.25f;
  const float card_h = line_h + thumb_h + em;
  const float strip_h = card_h + ImGui::GetStyle().ScrollbarSize + em * 0.75f;

  ImGui::BeginChild("##VisualFormStrip", ImVec2(0, strip_h),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_HorizontalScrollbar);

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 card_bg =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.surface));
  const ImU32 hover_bg = ImGui::GetColorU32(ImGuiCol_FrameBgHovered);
  const ImU32 normal_border =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.border));
  const ImU32 primary_col =
      ImGui::ColorConvertFloat4ToU32(gui::GetPrimaryVec4());
  const ImU32 text_col = ImGui::GetColorU32(ImGuiCol_Text);
  const ImU32 muted_col = ImGui::GetColorU32(ImGuiCol_TextDisabled);
  auto* draw = ImGui::GetWindowDrawList();
  bool any_drawn = false;

  auto draw_form_card = [&](int form_idx, const std::string& id_slug,
                            const std::string& title,
                            const CustomGfxPagePreview* preview,
                            const gfx::Bitmap* rom_bitmap) {
    if (any_drawn) {
      ImGui::SameLine(0.0f, em * 0.4f);
    }
    any_drawn = true;
    gui::IdScope card_scope(form_idx);
    const ImVec2 min_pt = ImGui::GetCursorScreenPos();
    const ImVec2 max_pt(min_pt.x + card_w, min_pt.y + card_h);
    const bool clicked =
        ImGui::InvisibleButton("##FormCard", ImVec2(card_w, card_h));
    gui::AutoRegisterLastItem("button", "Form card " + id_slug);
    const bool hovered = ImGui::IsItemHovered();
    const bool double_clicked =
        hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    const bool active = (selected_form_index_ == form_idx);

    draw->AddRectFilled(min_pt, max_pt, hovered ? hover_bg : card_bg, 4.0f);
    draw->AddRect(
        min_pt, max_pt,
        active ? primary_col : (hovered ? primary_col : normal_border), 4.0f,
        active ? 2.0f : 1.0f);

    DrawClippedFormLabel(draw, ImVec2(min_pt.x + 5.0f, min_pt.y + 4.0f),
                         card_w - 10.0f, active ? primary_col : text_col,
                         title);

    const ImVec2 tmin(min_pt.x + 5.0f, min_pt.y + line_h + 7.0f);
    const ImVec2 tmax(tmin.x + thumb_w, tmin.y + thumb_h);
    if (rom_bitmap != nullptr && rom_bitmap->is_active() &&
        rom_bitmap->texture() != nullptr) {
      DrawCheckerboardBackdrop(draw, tmin, tmax, 4.0f);
      draw->AddImage((ImTextureID)(intptr_t)rom_bitmap->texture(), tmin, tmax);
    } else if (rom_bitmap != nullptr) {
      DrawCheckerboardBackdrop(draw, tmin, tmax, 4.0f);
      const char* lbl = "Base ROM";
      const ImVec2 sz = ImGui::CalcTextSize(lbl);
      draw->AddText(ImVec2(tmin.x + (thumb_w - sz.x) * 0.5f,
                           tmin.y + (thumb_h - sz.y) * 0.5f),
                    muted_col, lbl);
    } else {
      DrawCustomPageThumbnail(draw, preview, tmin, tmax);
    }
    draw->AddRect(tmin, tmax, normal_border, 0.0f, 1.0f);

    const bool show_hover = ShouldShowHoverDetails();
    if (hovered && show_hover) {
      ImGui::BeginTooltip();
      ImGui::TextUnformatted(title.c_str());
      if (preview != nullptr && preview->loaded) {
        const ImVec2 tip_pos = ImGui::GetCursorScreenPos();
        const ImVec2 tip_sz(em * 18.0f, em * 4.5f);
        ImGui::Dummy(tip_sz);
        auto* tip_draw = ImGui::GetWindowDrawList();
        DrawCustomPageThumbnail(
            tip_draw, preview, tip_pos,
            ImVec2(tip_pos.x + tip_sz.x, tip_pos.y + tip_sz.y));
        tip_draw->AddRect(tip_pos,
                          ImVec2(tip_pos.x + tip_sz.x, tip_pos.y + tip_sz.y),
                          normal_border, 0.0f, 1.0f);
      }
      ImGui::EndTooltip();
    }

    if (clicked) {
      (void)SelectForm(form_idx);
    }
    if (double_clicked && form_idx > 0) {
      (void)SelectForm(form_idx);
      OpenSheetInPixelEditor();
    }
  };

  if (form_category_filter_ == FormCategoryFilter::kAll ||
      form_category_filter_ == FormCategoryFilter::kPlayer) {
    const gfx::Bitmap* rom_thumb =
        (selected_form_index_ == 0 && !link_sheets_.empty()) ? &link_sheets_[0]
                                                             : nullptr;
    gfx::Bitmap dummy_rom_marker;
    draw_form_card(0, "rom_link", "ROM Link", nullptr,
                   rom_thumb != nullptr ? rom_thumb : &dummy_rom_marker);
  }

  for (int form_idx : VisibleCustomFormIndices()) {
    const size_t i = static_cast<size_t>(form_idx - 1);
    const auto& asset = custom_manifest_->assets[mask_asset_indices_[i]];
    const CustomGfxPagePreview* preview = nullptr;
    if (!asset.pages.empty()) {
      preview = cache.GetOrLoad(*custom_manifest_, asset, 0);
    }
    draw_form_card(form_idx, asset.id, asset.label, preview, nullptr);
  }

  if (!any_drawn) {
    ImGui::TextDisabled("No forms in this category.");
  }

  ImGui::EndChild();
}

void LinkSpritePanel::DrawSheetGrid() {
  const auto* active_custom = ActiveCustomForm();
  {
    gui::ScopedTabularFont tabular;
    if (active_custom != nullptr) {
      ImGui::Text("%s (%zu pg)", active_custom->id.c_str(),
                  link_sheets_.size());
    } else {
      ImGui::Text(tr("Link Sheets (%zu)"), link_sheets_.size());
    }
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
  const bool is_selected = (selected_sheet_ == sheet_index);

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
                 cursor_pos.y + kThumbnailSize / 4));  // 128x32 aspect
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
  {
    gui::ScopedTabularFont tabular;
    ImGui::Text("%02d", sheet_index);
  }

  ImGui::EndChild();
  sel_bg_guard.reset();

  const bool show_hover = ShouldShowHoverDetails();
  if (ImGui::IsItemHovered() && show_hover) {
    ImGui::BeginTooltip();
    gui::ScopedTabularFont tabular;
    const auto* active_custom = ActiveCustomForm();
    if (active_custom != nullptr &&
        static_cast<size_t>(sheet_index) < active_custom->pages.size()) {
      const auto& page = active_custom->pages[static_cast<size_t>(sheet_index)];
      ImGui::Text("%s (%s)", page.label.c_str(), page.hex.c_str());
      ImGui::TextUnformatted("Double-click to edit in Scratch Pad");
    } else {
      ImGui::Text(tr("Link Sheet %02d"), sheet_index);
      ImGui::TextUnformatted(
          "Select a custom form in the visual form strip to edit & sync to "
          "repo");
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
  {
    gui::ScopedTabularFont tabular;
    if (active_custom != nullptr &&
        static_cast<size_t>(selected_sheet_) < active_custom->pages.size()) {
      const auto& page =
          active_custom->pages[static_cast<size_t>(selected_sheet_)];
      ImGui::Text("Page %02d/%02zu Preview — %s (%s)", selected_sheet_ + 1,
                  link_sheets_.size(), page.label.c_str(), page.hex.c_str());
    } else {
      ImGui::Text(tr("Sheet %02d/%02zu Preview"), selected_sheet_ + 1,
                  link_sheets_.size());
    }
  }

  const float canvas_width =
      std::max(128.0f, ImGui::GetContentRegionAvail().x - 16.0f);
  const float canvas_height = canvas_width / 4.0f;  // 4:1 aspect ratio (128x32)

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
  {
    gui::ScopedTabularFont tabular;
    ImGui::SetNextItemWidth(gui::LayoutHelpers::GetSliderWidth());
    ImGui::SliderFloat(tr("Zoom"), &preview_zoom_, 1.0f, 8.0f, "%.1fx");
  }

  // Sheet/pose animation preview controls (Space=Play/Pause, ,/.=Step)
  const bool multi_sheet = link_sheets_.size() > 1;
  const float ctrl_h = ImGui::GetFrameHeight();
  {
    gui::DisabledScope step_dis(!multi_sheet);
    if (gui::CenteredIconButton(ICON_MD_SKIP_PREVIOUS "##LinkStepPrev",
                                ctrl_h) &&
        multi_sheet) {
      StepSheet(-1);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", multi_sheet
                                  ? tr("Previous sheet (,)")
                                  : tr("Need at least 2 sheets to step"));
    }
    ImGui::SameLine();
    const char* play_icon = is_playing_ ? ICON_MD_PAUSE "##LinkPlayPause"
                                        : ICON_MD_PLAY_ARROW "##LinkPlayPause";
    if (gui::CenteredIconButton(play_icon, ctrl_h) && multi_sheet) {
      TogglePlayback();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", !multi_sheet
                                  ? tr("Need at least 2 sheets to animate")
                              : is_playing_ ? tr("Pause sheet cycle (Space)")
                                            : tr("Play sheet cycle (Space)"));
    }
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_SKIP_NEXT "##LinkStepNext", ctrl_h) &&
        multi_sheet) {
      StepSheet(1);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", multi_sheet
                                  ? tr("Next sheet (.)")
                                  : tr("Need at least 2 sheets to step"));
    }
    ImGui::SameLine();
    {
      gui::ScopedTabularFont tabular;
      ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.5f);
      if (ImGui::DragFloat("##LinkPlaybackFps", &playback_fps_, 0.25f, 1.0f,
                           30.0f, "%.1f fps")) {
        set_playback_fps(playback_fps_);
      }
      ImGui::SameLine();
      ImGui::TextDisabled("Sheet %02d / %02zu", selected_sheet_ + 1,
                          link_sheets_.size());
    }
  }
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
  gui::ScopedTabularFont tabular;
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
    ImGui::BulletText(
        "Project forms available: %zu (select from the visual form strip "
        "above)",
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

void LinkSpritePanel::DrawZsprLibraryTab() {
  const float em = ImGui::GetFontSize();
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const float btn_reserve = em * 16.0f;

  ImGui::TextUnformatted("ZSPR Library Folder:");
  ImGui::SetNextItemWidth(std::max(em * 8.0f, avail_w - btn_reserve));
  if (ImGui::InputTextWithHint(
          "##ZsprDirInput", "Enter or browse folder with *.zspr files...",
          zspr_library_dir_buf_.data(), zspr_library_dir_buf_.size(),
          ImGuiInputTextFlags_EnterReturnsTrue)) {
    ScanZsprLibrary(zspr_library_dir_buf_.data());
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_FOLDER_OPEN " Browse")) {
    const std::string chosen = util::FileDialogWrapper::ShowOpenFolderDialog();
    if (!chosen.empty()) {
      CopyTextToBuf(chosen, zspr_library_dir_buf_.data(),
                    zspr_library_dir_buf_.size());
      ScanZsprLibrary(chosen);
    }
  }
  ImGui::SameLine();
  {
    const bool dir_empty = zspr_library_dir_buf_[0] == '\0';
    gui::DisabledScope scan_dis(dir_empty);
    if (ImGui::Button(ICON_MD_REFRESH " Scan") && !dir_empty) {
      ScanZsprLibrary(zspr_library_dir_buf_.data());
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "%s", dir_empty ? tr("Enter or browse a ZSPR library folder first")
                          : tr("Scan folder recursively for *.zspr files"));
    }
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_FILE_OPEN " Open...")) {
    const std::string file = util::FileDialogWrapper::ShowOpenFileDialog();
    if (!file.empty()) {
      const auto st = SelectZsprPreviewFile(file);
      if (!st.ok()) {
        SetActionStatus("Failed to open ZSPR: " + std::string(st.message()),
                        /*is_error=*/true, /*emit_toast=*/true);
      } else {
        const std::string label =
            preview_zspr_.has_value() &&
                    !preview_zspr_->metadata.display_name.empty()
                ? preview_zspr_->metadata.display_name
                : std::filesystem::path(file).filename().string();
        SetActionStatus("Loaded ZSPR preview: " + label,
                        /*is_error=*/false, /*emit_toast=*/true);
      }
    }
  }

  // Export Active Form as .zspr section
  if (ImGui::CollapsingHeader(ICON_MD_FILE_DOWNLOAD
                              " Export Active Form as .zspr")) {
    const auto* active_custom = ActiveCustomForm();
    {
      gui::ScopedTabularFont tabular;
      ImGui::TextDisabled("Source: %s",
                          active_custom != nullptr
                              ? active_custom->label.c_str()
                              : "ROM Link ($80000 + $0DD308 + $0DEDF5)");
    }
    ImGui::SetNextItemWidth(
        std::min(ImGui::GetContentRegionAvail().x, em * 18.0f));
    ImGui::InputText("Display Name##ZsprExpName", export_display_name_.data(),
                     export_display_name_.size());
    ImGui::SetNextItemWidth(
        std::min(ImGui::GetContentRegionAvail().x, em * 18.0f));
    ImGui::InputText("Author##ZsprExpAuthor", export_author_.data(),
                     export_author_.size());
    ImGui::SetNextItemWidth(
        std::min(ImGui::GetContentRegionAvail().x, em * 12.0f));
    ImGui::InputText("ROM Author##ZsprExpRom", export_rom_name_.data(),
                     export_rom_name_.size());
    const bool cannot_export =
        active_custom == nullptr && (rom_ == nullptr || !rom_->is_loaded());
    {
      gui::DisabledScope exp_dis(cannot_export);
      if (ImGui::Button(ICON_MD_SAVE " Export Active Form (.zspr)...") &&
          !cannot_export) {
        const std::string default_name =
            active_custom != nullptr ? active_custom->id : "link_sprite";
        const std::string save_path =
            util::FileDialogWrapper::ShowSaveFileDialog(default_name, "zspr");
        if (!save_path.empty()) {
          gfx::ZsprMetadata meta;
          meta.display_name = export_display_name_.data();
          meta.author = export_author_.data();
          meta.author_rom_name = export_rom_name_.data();
          meta.version = gfx::ZsprLoader::kCurrentVersion;
          meta.sprite_type = gfx::ZsprLoader::kLinkSpriteType;
          const auto status = ExportActiveFormToZsprFile(save_path, meta);
          SetActionStatus(
              status.ok() ? ("Exported ZSPR: " + save_path)
                          : ("Export failed: " + std::string(status.message())),
              !status.ok(), /*emit_toast=*/true);
        }
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s",
            cannot_export
                ? tr("Load a ROM before exporting ROM Link as .zspr")
                : tr("Save active Link, Mask, or Wardrobe form as .zspr"));
      }
    }
  }

  ImGui::Separator();

  // Library list + Preview split
  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, em * 18.0f));
  zspr_search_filter_.Draw("##ZsprLibSearch");
  ImGui::SameLine();
  {
    gui::ScopedTabularFont tabular;
    ImGui::TextDisabled("%zu files", zspr_entries_.size());
  }

  const float list_h = std::clamp(ImGui::GetContentRegionAvail().y * 0.30f,
                                  em * 6.0f, em * 12.0f);
  if (ImGui::BeginChild("##ZsprLibraryList", ImVec2(0, list_h),
                        ImGuiChildFlags_Borders)) {
    if (zspr_entries_.empty()) {
      ImGui::TextDisabled(
          "No .zspr files scanned yet. Browse a folder or click Open... "
          "above.");
    }
    for (int i = 0; i < static_cast<int>(zspr_entries_.size()); ++i) {
      const auto& entry = zspr_entries_[static_cast<size_t>(i)];
      const std::string row_label =
          entry.valid
              ? absl::StrFormat("%s — %s (%s)", entry.display_name,
                                entry.author.empty() ? "Unknown" : entry.author,
                                entry.filename)
              : absl::StrFormat("%s [invalid]", entry.filename);
      if (!zspr_search_filter_.PassFilter(row_label.c_str())) {
        continue;
      }
      gui::IdScope entry_scope(i);
      const bool selected = (selected_zspr_entry_ == i);
      if (ImGui::Selectable(row_label.c_str(), selected)) {
        selected_zspr_entry_ = i;
        const auto st = SelectZsprPreviewFile(entry.path);
        if (!st.ok()) {
          action_status_ = std::string(st.message());
          action_status_is_error_ = true;
        }
      }
    }
  }
  ImGui::EndChild();

  if (!preview_zspr_.has_value()) {
    ImGui::TextDisabled("Select a .zspr entry above for live 4-mail preview.");
    return;
  }

  const auto& zspr = *preview_zspr_;
  ImGui::Text("%s", zspr.metadata.display_name.empty()
                        ? preview_zspr_path_.c_str()
                        : zspr.metadata.display_name.c_str());
  ImGui::SameLine();
  {
    gui::ScopedTabularFont tabular;
    ImGui::TextDisabled(
        "by %s | %zu tiles | type=%u",
        zspr.metadata.author.empty() ? "Unknown" : zspr.metadata.author.c_str(),
        zspr.tile_count(), zspr.metadata.sprite_type);
  }

  const char* mail_labels[] = {"Green Mail", "Blue Mail", "Red Mail", "Bunny"};
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetComboWidth());
  if (ImGui::Combo("Preview Mail##ZsprPreviewMail", &preview_zspr_mail_index_,
                   mail_labels, 4)) {
    UpdatePreviewZsprPalette();
  }

  DrawZsprMailAndGloveSwatches(zspr);
  DrawZsprPreviewSheetGrid();

  // Action buttons
  ImGui::Separator();
  {
    const bool rom_loaded = (rom_ != nullptr && rom_->is_loaded());
    const bool can_rom = rom_loaded && zspr.is_link_sprite();
    gui::DisabledScope rom_dis(!can_rom);
    if (ImGui::Button(ICON_MD_FILE_UPLOAD " Apply to ROM Link") && can_rom) {
      ApplyZsprToRomWithBackup(zspr);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      const char* tip =
          !rom_loaded ? tr("Load a ROM before applying a .zspr to ROM Link")
          : !zspr.is_link_sprite()
              ? tr("Selected .zspr is not a Link sprite (sprite_type != 1)")
              : tr("Apply this .zspr sprite + all 4 mail palettes + gloves to "
                   "ROM");
      ImGui::SetTooltip("%s", tip);
    }
  }

  if (custom_manifest_.has_value() && !mask_asset_indices_.empty()) {
    ImGui::SameLine();
    const core::CustomGfxAsset* target_form = ActiveCustomForm();
    if (target_form == nullptr && zspr_import_target_form_idx_ >= 0 &&
        zspr_import_target_form_idx_ <
            static_cast<int>(mask_asset_indices_.size())) {
      target_form =
          &custom_manifest_
               ->assets[mask_asset_indices_[zspr_import_target_form_idx_]];
    }
    if (ActiveCustomForm() == nullptr) {
      std::vector<const char*> form_names;
      form_names.reserve(mask_asset_indices_.size());
      for (size_t idx : mask_asset_indices_) {
        form_names.push_back(custom_manifest_->assets[idx].label.c_str());
      }
      ImGui::SetNextItemWidth(gui::LayoutHelpers::GetComboWidth());
      ImGui::Combo("##TargetCustomForm", &zspr_import_target_form_idx_,
                   form_names.data(), static_cast<int>(form_names.size()));
      ImGui::SameLine();
    }
    {
      const bool valid_size =
          zspr.sprite_data.size() == gfx::ZsprLoader::kExpectedSpriteDataSize;
      const bool form_disabled = target_form == nullptr || !valid_size;
      gui::DisabledScope form_dis(form_disabled);
      if (ImGui::Button(ICON_MD_INPUT " Import into Form") && !form_disabled) {
        const auto st = ImportZsprIntoCustomForm(zspr, *target_form,
                                                 preview_zspr_mail_index_,
                                                 zspr_import_update_palette_);
        SetActionStatus(
            st.ok() ? absl::StrFormat("Imported '%s' into custom form '%s'.",
                                      zspr.metadata.display_name,
                                      target_form->label)
                    : ("Import into form failed: " + std::string(st.message())),
            !st.ok(), /*emit_toast=*/true);
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        const char* tip =
            target_form == nullptr ? tr("Select a target custom form first")
            : !valid_size
                ? tr("ZSPR sprite data must be 28,672 bytes (14 sheets, 4BPP)")
                : tr("Write this .zspr graphics into the selected custom form");
        ImGui::SetTooltip("%s", tip);
      }
    }
    ImGui::Checkbox("Also update form .pal from selected mail row",
                    &zspr_import_update_palette_);
  }
}

void LinkSpritePanel::DrawZsprMailAndGloveSwatches(const gfx::ZsprData& zspr) {
  auto* draw = ImGui::GetWindowDrawList();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 border_col =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.border));
  const ImU32 active_border =
      ImGui::ColorConvertFloat4ToU32(gui::GetPrimaryVec4());
  const float em = ImGui::GetFontSize();
  const float swatch_sz = std::max(10.0f, em * 0.85f);
  const float row_h = swatch_sz + 4.0f;

  static constexpr const char* kMailNames[4] = {"Green", "Blue", "Red",
                                                "Bunny"};
  for (int m = 0; m < 4; ++m) {
    const auto words = ExtractMailWordsFromZspr(zspr, m);
    ImGui::Text("%-5s", kMailNames[m]);
    ImGui::SameLine();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float total_w = 15.0f * swatch_sz;
    ImGui::InvisibleButton(absl::StrFormat("##MailRow%d", m).c_str(),
                           ImVec2(total_w, row_h));
    if (ImGui::IsItemClicked()) {
      preview_zspr_mail_index_ = m;
      UpdatePreviewZsprPalette();
    }
    for (int c = 1; c < 16; ++c) {
      const ImVec2 a(p0.x + static_cast<float>(c - 1) * swatch_sz, p0.y + 2.0f);
      const ImVec2 b(a.x + swatch_sz - 1.0f, a.y + swatch_sz - 1.0f);
      draw->AddRectFilled(a, b, Bgr555ToImU32(words[static_cast<size_t>(c)]));
    }
    draw->AddRect(p0, ImVec2(p0.x + total_w, p0.y + row_h),
                  (preview_zspr_mail_index_ == m) ? active_border : border_col,
                  0.0f, (preview_zspr_mail_index_ == m) ? 1.5f : 1.0f);
    if (m % 2 == 0) {
      ImGui::SameLine();
    }
  }

  ImGui::TextUnformatted("Gloves:");
  ImGui::SameLine();
  const ImVec2 gp0 = ImGui::GetCursorScreenPos();
  ImGui::Dummy(ImVec2(swatch_sz * 3.0f, row_h));
  const ImVec2 g0a(gp0.x, gp0.y + 2.0f);
  const ImVec2 g0b(g0a.x + swatch_sz, g0a.y + swatch_sz);
  draw->AddRectFilled(g0a, g0b, Bgr555ToImU32(zspr.glove_colors[0]));
  draw->AddRect(g0a, g0b, border_col);
  const ImVec2 g1a(g0b.x + 4.0f, gp0.y + 2.0f);
  const ImVec2 g1b(g1a.x + swatch_sz, g1a.y + swatch_sz);
  draw->AddRectFilled(g1a, g1b, Bgr555ToImU32(zspr.glove_colors[1]));
  draw->AddRect(g1a, g1b, border_col);
  ImGui::SameLine();
  {
    gui::ScopedTabularFont tabular;
    ImGui::TextDisabled("Power $%04X / Titan $%04X", zspr.glove_colors[0],
                        zspr.glove_colors[1]);
  }
}

void LinkSpritePanel::DrawZsprPreviewSheetGrid() {
  if (preview_zspr_sheets_.empty()) {
    return;
  }
  const float em = ImGui::GetFontSize();
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const int cols = avail_w >= em * 36.0f ? 4 : 2;
  const float thumb_w =
      std::max(em * 6.0f, (avail_w - em * 2.0f) / static_cast<float>(cols));
  const float thumb_h = thumb_w * 0.25f;
  auto* draw = ImGui::GetWindowDrawList();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 border_col =
      ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.border));
  const std::array<uint16_t, 16> words =
      preview_zspr_.has_value()
          ? ExtractMailWordsFromZspr(*preview_zspr_, preview_zspr_mail_index_)
          : std::array<uint16_t, 16>{};

  for (size_t i = 0; i < preview_zspr_sheets_.size(); ++i) {
    if (i % static_cast<size_t>(cols) != 0) {
      ImGui::SameLine();
    }
    auto& bmp = preview_zspr_sheets_[i];
    if (bmp.is_active() && !bmp.texture() && bmp.surface()) {
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::CREATE, &bmp);
    }
    const ImVec2 tmin = ImGui::GetCursorScreenPos();
    const ImVec2 tmax(tmin.x + thumb_w, tmin.y + thumb_h);
    ImGui::Dummy(ImVec2(thumb_w, thumb_h));
    DrawCheckerboardBackdrop(draw, tmin, tmax, 4.0f);
    if (bmp.is_active() && bmp.texture() != nullptr) {
      draw->AddImage((ImTextureID)(intptr_t)bmp.texture(), tmin, tmax);
    } else if (i < preview_zspr_sheet_pixels_.size() &&
               preview_zspr_sheet_pixels_[i].size() >= 128u * 32u) {
      const auto& px = preview_zspr_sheet_pixels_[i];
      const float sx = thumb_w / 128.0f;
      const float sy = thumb_h / 32.0f;
      for (int y = 0; y < 32; y += 2) {
        for (int x = 0; x < 128; x += 2) {
          const uint8_t idx = px[static_cast<size_t>(y) * 128 + x];
          if ((idx & 0x0Fu) == 0) {
            continue;
          }
          draw->AddRectFilled(
              ImVec2(tmin.x + x * sx, tmin.y + y * sy),
              ImVec2(tmin.x + (x + 2) * sx, tmin.y + (y + 2) * sy),
              Bgr555ToImU32(words[idx & 0x0Fu]));
        }
      }
    }
    draw->AddRect(tmin, tmax, border_col);
  }
}

void LinkSpritePanel::ScanZsprLibrary(const std::string& folder_path) {
  if (folder_path.empty()) {
    return;
  }
  zspr_entries_.clear();
  selected_zspr_entry_ = -1;

  std::error_code ec;
  const std::filesystem::path root(folder_path);
  if (!std::filesystem::exists(root, ec) ||
      !std::filesystem::is_directory(root, ec)) {
    SetActionStatus("ZSPR folder not found: " + folder_path, /*is_error=*/true,
                    /*emit_toast=*/true);
    return;
  }

  std::vector<std::filesystem::path> found;
  for (const auto& entry :
       std::filesystem::recursive_directory_iterator(root, ec)) {
    if (ec) {
      break;
    }
    if (!entry.is_regular_file(ec)) {
      continue;
    }
    if (ToLowerAscii(entry.path().extension().string()) == ".zspr") {
      found.push_back(entry.path());
      if (found.size() >= kMaxScannedZsprFiles) {
        break;
      }
    }
  }
  std::sort(found.begin(), found.end());

  for (const auto& path : found) {
    ZsprLibraryEntry item;
    item.path = path.string();
    item.filename = path.filename().string();
    auto loaded = gfx::ZsprLoader::LoadFromFile(item.path);
    if (loaded.ok()) {
      item.valid = true;
      item.display_name = loaded->metadata.display_name.empty()
                              ? path.stem().string()
                              : loaded->metadata.display_name;
      item.author = loaded->metadata.author;
      item.is_link_sprite = loaded->is_link_sprite();
    } else {
      item.valid = false;
      item.display_name = item.filename;
      item.error = std::string(loaded.status().message());
    }
    zspr_entries_.push_back(std::move(item));
  }

  SetActionStatus(absl::StrFormat("Found %zu .zspr file(s) in %s",
                                  zspr_entries_.size(), folder_path),
                  /*is_error=*/false, /*emit_toast=*/true);
}

absl::Status LinkSpritePanel::SelectZsprPreviewFile(
    const std::string& file_path) {
  if (file_path.empty()) {
    return absl::CancelledError("No ZSPR file selected");
  }
  auto loaded = gfx::ZsprLoader::LoadFromFile(file_path);
  if (!loaded.ok()) {
    return loaded.status();
  }
  preview_zspr_ = std::move(*loaded);
  preview_zspr_path_ = file_path;
  RebuildPreviewZsprSheets();
  return absl::OkStatus();
}

void LinkSpritePanel::RebuildPreviewZsprSheets() {
  RetirePreviewZsprSheets();
  if (!preview_zspr_.has_value()) {
    return;
  }
  constexpr size_t kPageBytes = 2048;  // 64 tiles x 32 bytes (4bpp)
  const size_t sheet_count = preview_zspr_->sprite_data.size() / kPageBytes;
  preview_zspr_sheets_.reserve(sheet_count);
  preview_zspr_sheet_pixels_.reserve(sheet_count);
  const auto words =
      ExtractMailWordsFromZspr(*preview_zspr_, preview_zspr_mail_index_);
  const auto sdl_pal = BuildSdlPaletteFromWords(words);

  for (size_t s = 0; s < sheet_count; ++s) {
    std::vector<uint8_t> chunk(
        preview_zspr_->sprite_data.begin() +
            static_cast<ptrdiff_t>(s * kPageBytes),
        preview_zspr_->sprite_data.begin() +
            static_cast<ptrdiff_t>((s + 1) * kPageBytes));
    auto decoded = zelda3::DecodePlanarSnesGraphics(chunk, 4, 16);
    if (!decoded.ok()) {
      break;
    }
    gfx::Bitmap bmp;
    bmp.Create(decoded->width, decoded->height, 8, decoded->pixels);
    bmp.metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;
    bmp.SetPalette(sdl_pal);
    if (bmp.is_active() && bmp.surface() != nullptr) {
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::CREATE, &bmp);
    }
    preview_zspr_sheet_pixels_.push_back(std::move(decoded->pixels));
    preview_zspr_sheets_.push_back(std::move(bmp));
  }
}

void LinkSpritePanel::UpdatePreviewZsprPalette() {
  if (!preview_zspr_.has_value()) {
    return;
  }
  const auto sdl_pal = BuildSdlPaletteFromWords(
      ExtractMailWordsFromZspr(*preview_zspr_, preview_zspr_mail_index_));
  for (auto& bmp : preview_zspr_sheets_) {
    if (bmp.is_active() && bmp.surface() != nullptr) {
      bmp.SetPalette(sdl_pal);
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::UPDATE, &bmp);
    }
  }
}

absl::Status LinkSpritePanel::ImportZsprIntoCustomForm(
    const gfx::ZsprData& zspr, const core::CustomGfxAsset& asset, int mail_row,
    bool update_palette) {
  if (!custom_manifest_.has_value()) {
    return absl::FailedPreconditionError("No custom graphics manifest loaded");
  }
  if (asset.bpp != 4) {
    return absl::InvalidArgumentError(
        "Custom form must be 4BPP to import ZSPR graphics");
  }
  if (zspr.sprite_data.size() != gfx::ZsprLoader::kExpectedSpriteDataSize) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "ZSPR sprite data must be %zu bytes (got %zu)",
        gfx::ZsprLoader::kExpectedSpriteDataSize, zspr.sprite_data.size()));
  }

  auto bin_path = core::ResolveCustomGfxAssetPath(
      std::filesystem::path(custom_manifest_->code_root), asset.yaze_4bpp_bin);
  if (!bin_path.ok()) {
    return bin_path.status();
  }
  // Keep the previous sheet as <bin>.bak and never leave a truncated BIN.
  const absl::Status bin_status = util::ReplaceFileWithBackup(
      *bin_path,
      std::string_view(reinterpret_cast<const char*>(zspr.sprite_data.data()),
                       zspr.sprite_data.size()));
  if (!bin_status.ok()) {
    return bin_status;
  }

  if (update_palette && !asset.yaze_pal.empty() &&
      zspr.palette_data.size() >= gfx::ZsprLoader::kExpectedPaletteDataSize) {
    auto pal_path = core::ResolveCustomGfxAssetPath(
        std::filesystem::path(custom_manifest_->code_root), asset.yaze_pal);
    if (!pal_path.ok()) {
      return pal_path.status();
    }
    const auto words = ExtractMailWordsFromZspr(zspr, mail_row);
    std::vector<uint16_t> pal_vec(words.begin(), words.end());
    auto pal_status = core::WriteBgr555PalFile(*pal_path, pal_vec);
    if (!pal_status.ok()) {
      return pal_status;
    }
  }

  PreviewCache().InvalidateAsset(asset.id);
  const auto* active = ActiveCustomForm();
  if (active != nullptr && active->id == asset.id) {
    sheets_loaded_ = false;
    load_status_ = absl::OkStatus();
  }
  return absl::OkStatus();
}

absl::StatusOr<gfx::ZsprData> LinkSpritePanel::BuildZsprFromActiveForm(
    const gfx::ZsprMetadata& meta) const {
  const auto* active_custom = ActiveCustomForm();
  if (active_custom == nullptr) {
    if (rom_ == nullptr || !rom_->is_loaded()) {
      return absl::FailedPreconditionError(
          "Load a ROM before exporting ROM Link as .zspr");
    }
    return gfx::ZsprLoader::ExtractFromRom(*rom_, meta);
  }

  if (!custom_manifest_.has_value()) {
    return absl::FailedPreconditionError("Custom graphics manifest not loaded");
  }
  if (active_custom->bpp != 4) {
    return absl::InvalidArgumentError(
        "Custom form must be 4BPP to export as .zspr");
  }

  auto bin_path = core::ResolveCustomGfxAssetPath(
      std::filesystem::path(custom_manifest_->code_root),
      active_custom->yaze_4bpp_bin);
  if (!bin_path.ok()) {
    return bin_path.status();
  }
  std::ifstream input(*bin_path, std::ios::binary);
  if (!input.is_open()) {
    return absl::NotFoundError("Cannot open custom form BIN: " +
                               bin_path->string());
  }
  std::vector<uint8_t> sprite_bytes((std::istreambuf_iterator<char>(input)),
                                    {});
  if (sprite_bytes.size() != gfx::ZsprLoader::kExpectedSpriteDataSize) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Form '%s' requires %zu bytes for ZSPR export (got %zu bytes)",
        active_custom->id, gfx::ZsprLoader::kExpectedSpriteDataSize,
        sprite_bytes.size()));
  }

  std::array<uint16_t, 16> primary_words{};
  bool has_primary = false;
  if (!active_custom->yaze_pal.empty()) {
    auto pal_path = core::ResolveCustomGfxAssetPath(
        std::filesystem::path(custom_manifest_->code_root),
        active_custom->yaze_pal);
    if (pal_path.ok()) {
      auto words = core::LoadBgr555PaletteFile(*pal_path);
      if (words.ok()) {
        primary_words = *words;
        has_primary = true;
      }
    }
  }
  if (!has_primary) {
    const auto rom_pal = ReadRomArmorPalette(rom_, 0);
    for (size_t i = 0; i < 16 && i < rom_pal.size(); ++i) {
      primary_words[i] = rom_pal[i].snes();
    }
  }

  auto load_companion_or_primary = [&](const char* key) {
    auto it = active_custom->companion_pals.find(key);
    if (it != active_custom->companion_pals.end() && !it->second.empty()) {
      auto p = core::ResolveCustomGfxAssetPath(
          std::filesystem::path(custom_manifest_->code_root), it->second);
      if (p.ok()) {
        auto w = core::LoadBgr555PaletteFile(*p);
        if (w.ok()) {
          return *w;
        }
      }
    }
    return primary_words;
  };

  gfx::ZsprData out;
  out.metadata = meta;
  if (out.metadata.display_name.empty()) {
    out.metadata.display_name =
        active_custom->label.empty() ? active_custom->id : active_custom->label;
  }
  out.metadata.version = gfx::ZsprLoader::kCurrentVersion;
  out.metadata.sprite_type = gfx::ZsprLoader::kLinkSpriteType;
  out.sprite_data = std::move(sprite_bytes);
  out.palette_data.reserve(gfx::ZsprLoader::kExpectedPaletteDataSize);
  AppendWordsToMailBytes(primary_words, out.palette_data);
  AppendWordsToMailBytes(load_companion_or_primary("blue"), out.palette_data);
  AppendWordsToMailBytes(load_companion_or_primary("red"), out.palette_data);
  AppendWordsToMailBytes(load_companion_or_primary("bunny"), out.palette_data);

  // Pull vanilla glove colors from ROM if loaded, else standard vanilla words.
  out.glove_colors = {0x52F6, 0x0376};
  if (rom_ != nullptr && rom_->is_loaded() &&
      rom_->size() >= kLinkGloveBase + gfx::ZsprLoader::kGloveDataSize) {
    auto g0 = rom_->ReadWord(kLinkGloveBase);
    auto g1 = rom_->ReadWord(kLinkGloveBase + 2);
    if (g0.ok() && g1.ok()) {
      out.glove_colors = {*g0, *g1};
    }
  }

  return out;
}

absl::Status LinkSpritePanel::ExportActiveFormToZsprFile(
    const std::string& path, const gfx::ZsprMetadata& meta) const {
  if (path.empty()) {
    return absl::CancelledError("Export path is empty");
  }
  auto built = BuildZsprFromActiveForm(meta);
  if (!built.ok()) {
    return built.status();
  }
  return gfx::ZsprLoader::SaveToFile(path, *built);
}

void LinkSpritePanel::SeedExportMetadataFromActiveForm() {
  last_seeded_export_form_ = selected_form_index_;
  const auto* active_custom = ActiveCustomForm();
  if (active_custom != nullptr) {
    CopyTextToBuf(
        active_custom->label.empty() ? active_custom->id : active_custom->label,
        export_display_name_.data(), export_display_name_.size());
  } else if (loaded_zspr_.has_value() &&
             !loaded_zspr_->metadata.display_name.empty()) {
    CopyTextToBuf(loaded_zspr_->metadata.display_name,
                  export_display_name_.data(), export_display_name_.size());
    CopyTextToBuf(loaded_zspr_->metadata.author, export_author_.data(),
                  export_author_.size());
    CopyTextToBuf(loaded_zspr_->metadata.author_rom_name,
                  export_rom_name_.data(), export_rom_name_.size());
  } else {
    CopyTextToBuf("Link", export_display_name_.data(),
                  export_display_name_.size());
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
    SetActionStatus(
        "Failed to load ZSPR: " + std::string(zspr_result.status().message()),
        /*is_error=*/true, /*emit_toast=*/true);
    return;
  }

  loaded_zspr_ = std::move(zspr_result.value());
  if (!loaded_zspr_->is_link_sprite()) {
    SetActionStatus("ZSPR is not a Link sprite", /*is_error=*/true,
                    /*emit_toast=*/true);
    loaded_zspr_.reset();
    return;
  }

  ApplyLoadedZspr();
}

void LinkSpritePanel::ApplyLoadedZspr() {
  if (!loaded_zspr_.has_value()) {
    action_status_ = "No ZSPR data loaded.";
    action_status_is_error_ = true;
    return;
  }
  ApplyZsprToRomWithBackup(*loaded_zspr_);
}

void LinkSpritePanel::ApplyZsprToRomWithBackup(const gfx::ZsprData& zspr) {
  if (!zspr.is_link_sprite()) {
    action_status_ = "ZSPR is not a Link sprite";
    action_status_is_error_ = true;
    return;
  }
  if (!rom_ || !rom_->is_loaded()) {
    action_status_ = "Load a ROM before importing a ZSPR file.";
    action_status_is_error_ = true;
    return;
  }

  std::optional<PreImportBackup> captured_backup;
  if (!pre_import_backup_.has_value()) {
    PreImportBackup backup;
    if (kLinkGfxBaseUS < rom_->size()) {
      const uint32_t gfx_len = static_cast<uint32_t>(
          std::min<size_t>(gfx::ZsprLoader::kExpectedSpriteDataSize,
                           rom_->size() - kLinkGfxBaseUS));
      auto gfx_bytes = rom_->ReadByteVector(kLinkGfxBaseUS, gfx_len);
      if (gfx_bytes.ok()) {
        backup.gfx_offset = kLinkGfxBaseUS;
        backup.gfx_bytes = std::move(*gfx_bytes);
      }
    }
    if (kLinkPaletteBase < rom_->size()) {
      const uint32_t pal_len = static_cast<uint32_t>(std::min<size_t>(
          kLinkPaletteTotalBytes, rom_->size() - kLinkPaletteBase));
      auto pal_bytes = rom_->ReadByteVector(kLinkPaletteBase, pal_len);
      if (pal_bytes.ok()) {
        backup.palette_offset = kLinkPaletteBase;
        backup.palette_bytes = std::move(*pal_bytes);
      }
    }
    if (kLinkGloveBase + gfx::ZsprLoader::kGloveDataSize <= rom_->size()) {
      auto glove_bytes =
          rom_->ReadByteVector(kLinkGloveBase, gfx::ZsprLoader::kGloveDataSize);
      if (glove_bytes.ok()) {
        backup.glove_offset = kLinkGloveBase;
        backup.glove_bytes = std::move(*glove_bytes);
      }
    }
    captured_backup = std::move(backup);
  }

  auto status = gfx::ZsprLoader::ApplyToRom(*rom_, zspr);
  if (!status.ok()) {
    SetActionStatus(
        "Failed to apply ZSPR to ROM: " + std::string(status.message()),
        /*is_error=*/true, /*emit_toast=*/true);
    return;
  }

  if (captured_backup.has_value()) {
    pre_import_backup_ = std::move(captured_backup);
  }
  confirm_reset_to_pre_import_ = false;

  loaded_zspr_ = zspr;
  const auto pal_status = gfx::ZsprLoader::ApplyPaletteToRom(*rom_, zspr);
  if (selected_form_index_ == 0) {
    sheets_loaded_ = false;
  }
  has_unsaved_changes_ = true;
  if (!pal_status.ok()) {
    SetActionStatus(
        absl::StrFormat(
            "Imported ZSPR '%s' graphics to ROM (palette skipped: %s)",
            zspr.metadata.display_name, pal_status.message()),
        /*is_error=*/false, /*emit_toast=*/true);
  } else {
    SetActionStatus(absl::StrFormat("Imported ZSPR '%s' to ROM",
                                    zspr.metadata.display_name),
                    /*is_error=*/false, /*emit_toast=*/true);
  }
}

void LinkSpritePanel::ResetToVanilla() {
  confirm_reset_to_pre_import_ = false;
  if (pre_import_backup_.has_value() && rom_ && rom_->is_loaded()) {
    if (!pre_import_backup_->gfx_bytes.empty()) {
      auto gfx_status =
          rom_->WriteVector(static_cast<int>(pre_import_backup_->gfx_offset),
                            pre_import_backup_->gfx_bytes);
      if (!gfx_status.ok()) {
        SetActionStatus("Failed to restore Link graphics: " +
                            std::string(gfx_status.message()),
                        /*is_error=*/true, /*emit_toast=*/true);
        return;
      }
    }
    if (!pre_import_backup_->palette_bytes.empty()) {
      auto pal_status = rom_->WriteVector(
          static_cast<int>(pre_import_backup_->palette_offset),
          pre_import_backup_->palette_bytes);
      if (!pal_status.ok()) {
        SetActionStatus("Failed to restore Link palettes: " +
                            std::string(pal_status.message()),
                        /*is_error=*/true, /*emit_toast=*/true);
        return;
      }
    }
    if (!pre_import_backup_->glove_bytes.empty()) {
      auto glove_status =
          rom_->WriteVector(static_cast<int>(pre_import_backup_->glove_offset),
                            pre_import_backup_->glove_bytes);
      if (!glove_status.ok()) {
        SetActionStatus("Failed to restore Link gloves: " +
                            std::string(glove_status.message()),
                        /*is_error=*/true, /*emit_toast=*/true);
        return;
      }
    }
    pre_import_backup_.reset();
    loaded_zspr_.reset();
    has_unsaved_changes_ = false;
    sheets_loaded_ = false;
    load_status_ = absl::OkStatus();
    SetActionStatus("Restored Link sheets to pre-import ROM state.",
                    /*is_error=*/false, /*emit_toast=*/true);
    return;
  }
  loaded_zspr_.reset();
  sheets_loaded_ = false;
  load_status_ = absl::OkStatus();
  SetActionStatus("Reloaded Link sheets from current ROM.",
                  /*is_error=*/false, /*emit_toast=*/true);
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
      "Select a custom Mask/Wardrobe/Player form in the visual form strip to "
      "edit in the Pixel Editor, or use Import ZSPR for Base ROM Link.";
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

  RetireLoadedSheets();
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
  RetireLoadedSheets();
  link_sheets_.reserve(asset.pages.size());

  const std::vector<SDL_Color> fallback_sdl_pal =
      BuildSdlPaletteFromSnes(ReadRomArmorPalette(rom_, 0));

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

    std::vector<SDL_Color> sdl_pal = fallback_sdl_pal;
    auto pal_path = core::ResolveCustomGfxPalettePath(manifest, asset, page);
    if (pal_path.ok()) {
      auto words = core::LoadBgr555PaletteFile(*pal_path);
      if (words.ok()) {
        sdl_pal = BuildSdlPaletteFromWords(*words);
      }
    }
    bmp.SetPalette(sdl_pal);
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

bool LinkSpritePanel::ShouldShowHoverDetails() const {
  return gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_details_,
                                                         ImGui::GetIO().KeyAlt);
}

}  // namespace editor
}  // namespace yaze
