#include "app/editor/shell/dialogs/rom_load_options_dialog.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <system_error>
#include <unordered_map>

#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "app/editor/system/session/project_manager.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/empty_state.h"
#include "core/features.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "rom/rom.h"

namespace yaze {
namespace editor {

// Preset definitions
const char* RomLoadOptionsDialog::kPresetNames[kNumPresets] = {
    "Vanilla ROM Hack", "ZSCustomOverworld v2", "ZSCustomOverworld v3",
    "Randomizer Compatible"};

const char* RomLoadOptionsDialog::kPresetDescriptions[kNumPresets] = {
    "Standard ROM editing without custom ASM. Limited to vanilla features.",
    "Basic overworld expansion: custom BG colors, main palettes, parent "
    "system.",
    "Full overworld expansion: wide/tall areas, animated GFX, overlays, all "
    "features.",
    "Compatible with ALttP Randomizer. Minimal custom features."};

namespace {

using LoadOptions = RomLoadOptionsDialog::LoadOptions;

constexpr int kRememberedChoiceVersion = 1;

struct RememberedFlag {
  const char* key;
  bool LoadOptions::* member;
};

// The flag-backed fields, in encoded order. Encode and decode both walk this
// table. Decode requires every key, so adding a field here makes older
// remembered choices show the dialog again instead of guessing a value.
constexpr RememberedFlag kRememberedFlags[] = {
    {"custom", &LoadOptions::enable_custom_overworld},
    {"tail", &LoadOptions::enable_tail_expansion},
    {"ow_maps", &LoadOptions::save_overworld_maps},
    {"ow_entrances", &LoadOptions::save_overworld_entrances},
    {"ow_exits", &LoadOptions::save_overworld_exits},
    {"ow_items", &LoadOptions::save_overworld_items},
    {"ow_sprites", &LoadOptions::save_overworld_sprites},
    {"dungeon_maps", &LoadOptions::save_dungeon_maps},
    {"palettes", &LoadOptions::save_all_palettes},
    {"gfx_groups", &LoadOptions::save_gfx_groups},
};

}  // namespace

RomLoadOptionsDialog::RomLoadOptionsDialog() {
  // Initialize with safe defaults
  options_.save_overworld_maps = true;
  options_.save_overworld_entrances = true;
  options_.save_overworld_exits = true;
  options_.save_overworld_items = true;
  options_.save_overworld_sprites = true;
}

void RomLoadOptionsDialog::Open(Rom* rom) {
  if (rom) {
    Open(rom, rom->filename(), false);
  }
}

void RomLoadOptionsDialog::Open(Rom* rom, bool suggest_project_creation) {
  if (rom) {
    Open(rom, rom->filename(), suggest_project_creation);
  }
}

void RomLoadOptionsDialog::Draw(bool* p_open) {
  Show(p_open);
}

void RomLoadOptionsDialog::Open(Rom* rom, const std::string& rom_filename) {
  Open(rom, rom_filename, false);
}

void RomLoadOptionsDialog::Open(Rom* rom, const std::string& rom_filename,
                                bool suggest_project_creation) {
  rom_ = rom;
  rom_filename_ = rom_filename;
  is_open_ = true;
  confirmed_ = false;
  continue_button_center_.reset();
  continue_button_id_ = 0;
  show_advanced_ = false;
  reviewing_ = false;
  // The open ROM's overworld loaded with these flags.
  const auto& loaded = core::FeatureFlags::get().overworld;
  loaded_custom_overworld_ = loaded.kLoadCustomOverworld;
  loaded_tail_expansion_ = loaded.kEnableSpecialWorldExpansion;

  // Reset options for each open so stale state from previous ROM loads does
  // not carry over.
  options_ = LoadOptions{};
  options_.save_overworld_maps = true;
  options_.save_overworld_entrances = true;
  options_.save_overworld_exits = true;
  options_.save_overworld_items = true;
  options_.save_overworld_sprites = true;
  options_.create_project = suggest_project_creation;

  // Detect ROM version
  if (rom_ && rom_->is_loaded()) {
    detected_version_ = zelda3::OverworldVersionHelper::GetVersion(*rom_);
    zso_version_byte_ = zelda3::OverworldVersionHelper::GetAsmVersion(*rom_);
  } else {
    detected_version_ = zelda3::OverworldVersion::kVanilla;
    zso_version_byte_ = -1;
  }

  // Set default project name from ROM filename
  size_t last_slash = rom_filename_.find_last_of("/\\");
  size_t last_dot = rom_filename_.find_last_of('.');
  std::string base_name;
  if (last_slash != std::string::npos) {
    base_name = rom_filename_.substr(last_slash + 1);
  } else {
    base_name = rom_filename_;
  }
  if (last_dot != std::string::npos && last_dot > last_slash) {
    base_name = base_name.substr(0, base_name.find_last_of('.'));
  }

  snprintf(project_name_buffer_, sizeof(project_name_buffer_), "%s_project",
           base_name.c_str());

  // Match the existing ROM. Upgrades are an explicit toolbar action.
  switch (detected_version_) {
    case zelda3::OverworldVersion::kVanilla:
      selected_preset_index_ = 0;
      break;
    case zelda3::OverworldVersion::kZSCustomV1:
    case zelda3::OverworldVersion::kZSCustomV2:
      selected_preset_index_ = 1;  // Keep v2 features
      break;
    case zelda3::OverworldVersion::kZSCustomV3:
      selected_preset_index_ = 2;  // Full v3 features
      break;
  }

  ApplyPreset(kPresetNames[selected_preset_index_]);
  options_.create_project = suggest_project_creation;
  options_.project_name = project_name_buffer_;
  focus_primary_control_ = !suggest_project_creation;
  focus_project_name_ = suggest_project_creation;
}

void RomLoadOptionsDialog::OpenForReview(
    Rom* rom, const core::FeatureFlags::Flags& active,
    const std::string& preset_name, bool remembered) {
  if (!rom) {
    return;
  }
  Open(rom, rom->filename(), false);
  reviewing_ = true;
  for (int i = 0; i < kNumPresets; ++i) {
    if (preset_name == kPresetNames[i] ||
        (i == 2 && preset_name == "ZSCustomOverworld v3 (Recommended)")) {
      selected_preset_index_ = i;
      break;
    }
  }

  // Show the flags Save uses now, not the preset Open() picked for the ROM
  // version. The two can differ after a remembered choice or a menu toggle.
  const LoadOptions current = OptionsFromFeatureFlags(active);
  for (const auto& flag : kRememberedFlags) {
    options_.*flag.member = current.*flag.member;
  }
  loaded_custom_overworld_ = active.overworld.kLoadCustomOverworld;
  loaded_tail_expansion_ = active.overworld.kEnableSpecialWorldExpansion;
  options_.create_project = false;
  options_.remember_for_rom = remembered;
  show_advanced_ = true;
}

bool RomLoadOptionsDialog::Show(bool* p_open) {
  if (!is_open_)
    return false;

  const ImVec2 viewport_work = ImGui::GetMainViewport()->WorkSize;
  const ImVec2 viewport_pos = ImGui::GetMainViewport()->WorkPos;
  const ImVec2 desired_size = gui::ScaledSize(600.0f, 500.0f);
  const ImVec2 clamped_size(
      viewport_work.x > 0.0f ? std::min(desired_size.x, viewport_work.x * 0.9f)
                             : desired_size.x,
      viewport_work.y > 0.0f ? std::min(desired_size.y, viewport_work.y * 0.9f)
                             : desired_size.y);
  ImGui::SetNextWindowSize(clamped_size, ImGuiCond_FirstUseEver);
  const float slack_y = std::max(0.0f, viewport_work.y - clamped_size.y);
  const ImVec2 optical_center(
      viewport_pos.x + viewport_work.x * 0.5f,
      viewport_pos.y + slack_y * gui::kEmptyStateOpticalVerticalBias +
          clamped_size.y * 0.5f);
  ImGui::SetNextWindowPos(optical_center, ImGuiCond_FirstUseEver,
                          ImVec2(0.5f, 0.5f));

  ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse;

  bool result = false;
  if (ImGui::Begin(
          absl::StrFormat("%s ROM Load Options", ICON_MD_SETTINGS).c_str(),
          &is_open_, flags)) {
    const bool window_focused =
        ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    const bool any_popup_open =
        ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    if (window_focused && !any_popup_open &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
      is_open_ = false;
      confirmed_ = false;
    }

    const ImGuiStyle& style = ImGui::GetStyle();
    float remember_note_h = 0.0f;
    if (options_.remember_for_rom) {
      const float wrap_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
      const char* note =
          tr("Next open skips this dialog. Undo with ROM Load Options…");
      remember_note_h = ImGui::CalcTextSize(note, nullptr, false, wrap_w).y +
                        style.ItemSpacing.y;
    }
    const float footer_height =
        style.ItemSpacing.y + 1.0f +          // Footer separator
        ImGui::GetFrameHeightWithSpacing() +  // Remember checkbox
        remember_note_h +                     // Optional remember hint
        style.ItemSpacing.y +                 // Spacing()
        ImGui::GetFrameHeightWithSpacing() +  // Cancel / Continue row
        style.WindowPadding.y * 0.25f;

    bool enter_submitted = false;
    if (ImGui::BeginChild("##RomLoadOptionsBody", ImVec2(0.0f, -footer_height),
                          ImGuiChildFlags_None)) {
      DrawVersionInfo();
      if (reviewing_) {
        ImGui::Spacing();
        gui::StyleColorGuard note_color(ImGuiCol_Text, gui::GetInfoColor());
        ImGui::TextWrapped(
            "%s", tr("These are the options this session uses now. Apply "
                     "changes what the next save writes."));
      }
      ImGui::Separator();

      DrawOverworldOptions();
      ImGui::Separator();

      DrawFeatureFlagPresets();

      if (show_advanced_) {
        ImGui::Separator();
        DrawFeatureFlagDetails();
      }

      // The ROM already has a session; a project comes from Save Project As.
      if (!reviewing_) {
        ImGui::Separator();
        DrawProjectOptions(&enter_submitted);
      }
    }
    ImGui::EndChild();

    if (is_open_ && !enter_submitted && window_focused && !any_popup_open &&
        !ImGui::IsAnyItemActive() &&
        (ImGui::IsKeyPressed(ImGuiKey_Enter, /*repeat=*/false) ||
         ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, /*repeat=*/false))) {
      enter_submitted = true;
    }

    ImGui::Separator();
    DrawActionButtons(enter_submitted);

    result = confirmed_;
  }
  ImGui::End();

  // Cancel and the title-bar close button both end here, once: a closed
  // dialog returns before drawing on later frames.
  if (!is_open_ && !confirmed_ && cancel_callback_) {
    cancel_callback_();
  }

  if (p_open) {
    *p_open = is_open_;
  }

  return result;
}

void RomLoadOptionsDialog::DrawVersionInfo() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  ImGui::Text(tr("%s ROM Information"), ICON_MD_INFO);
  ImGui::Spacing();

  // ROM filename
  ImGui::TextColored(gui::ConvertColorToImVec4(theme.text_secondary),
                     tr("File: %s"), rom_filename_.c_str());

  // Detected version with color coding
  const char* version_name =
      zelda3::OverworldVersionHelper::GetVersionName(detected_version_);

  ImVec4 version_color;
  switch (detected_version_) {
    case zelda3::OverworldVersion::kVanilla:
      version_color = gui::GetSuccessColor();
      break;
    case zelda3::OverworldVersion::kZSCustomV1:
    case zelda3::OverworldVersion::kZSCustomV2:
      version_color = gui::GetInfoColor();  // Partial feature support.
      break;
    case zelda3::OverworldVersion::kZSCustomV3:
      version_color = gui::GetSuccessColor();  // Full feature support.
      break;
    default:
      version_color = gui::GetTextSecondaryVec4();
  }

  ImGui::TextColored(version_color, tr("%s Detected: %s"), ICON_MD_VERIFIED,
                     version_name);
  if (zso_version_byte_ >= 0) {
    ImGui::SameLine();
    gui::ScopedTabularFont tabular;
    ImGui::TextColored(gui::GetTextSecondaryVec4(), "(0x%02X)",
                       zso_version_byte_);
  }

  // The upgrade lives in the Overworld toolbar; this dialog only sets flags.
  if (detected_version_ == zelda3::OverworldVersion::kVanilla) {
    gui::StyleColorGuard hint_color(ImGuiCol_Text, gui::GetTextSecondaryVec4());
    ImGui::TextWrapped(
        tr("%s Vanilla editing needs no patch. Upgrade in the "
           "Overworld toolbar is optional. This dialog never changes the "
           "ROM."),
        ICON_MD_UPGRADE);
  }
}

void RomLoadOptionsDialog::DrawOverworldOptions() {
  ImGui::Text(tr("%s Overworld Loading"), ICON_MD_AUTO_FIX_HIGH);
  ImGui::Spacing();

  ImGui::Checkbox(tr("Enable custom overworld features in editor"),
                  &options_.enable_custom_overworld);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s", tr("On a vanilla ROM, gives each area the ZSCustomOverworld "
                 "fields (main palette, mosaic, animated GFX, overlay),\n"
                 "filled with the values the vanilla game uses.\n"
                 "A ZSCustomOverworld ROM always loads its own values, so "
                 "this has no effect there."));
  }

  ImGui::Checkbox(tr("Enable special world tail (0xA0-0xBF)"),
                  &options_.enable_tail_expansion);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s", tr("Builds special world maps 0xA0-0xBF when the ROM has the "
                 "TailMapExpansion patch.\n"
                 "Without the patch, those maps stay blank."));
  }

  // The open ROM's overworld already loaded, so a change waits for a reopen.
  if (OverworldLoadOptionsChanged()) {
    gui::StyleColorGuard note_color(ImGuiCol_Text, gui::GetWarningColor());
    ImGui::TextWrapped(tr("%s The open overworld loaded with different "
                          "choices. Reopen the ROM to apply these."),
                       ICON_MD_WARNING);
  } else {
    gui::StyleColorGuard note_color(ImGuiCol_Text, gui::GetTextSecondaryVec4());
    ImGui::TextWrapped(tr("%s Both are read when the overworld loads. Reopen "
                          "the ROM to apply a change."),
                       ICON_MD_INFO);
  }
}

void RomLoadOptionsDialog::DrawFeatureFlagPresets() {
  ImGui::Text(tr("%s Feature Presets"), ICON_MD_TUNE);
  ImGui::Spacing();

  // Preset selection combo
  if (focus_primary_control_) {
    ImGui::SetKeyboardFocusHere();
    focus_primary_control_ = false;
  }
  if (ImGui::BeginCombo("##PresetCombo",
                        kPresetNames[selected_preset_index_])) {
    for (int i = 0; i < kNumPresets; i++) {
      bool is_selected = (selected_preset_index_ == i);
      if (ImGui::Selectable(kPresetNames[i], is_selected)) {
        selected_preset_index_ = i;
        ApplyPreset(kPresetNames[i]);
      }

      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", kPresetDescriptions[i]);
      }

      if (is_selected) {
        ImGui::SetItemDefaultFocus();
      }
    }
    ImGui::EndCombo();
  }

  // Show preset description
  ImGui::TextColored(gui::GetTextSecondaryVec4(), "%s",
                     kPresetDescriptions[selected_preset_index_]);

  // Advanced toggle
  ImGui::Spacing();
  if (ImGui::Button(show_advanced_ ? tr("Hide Advanced Options")
                                   : tr("Show Advanced Options"))) {
    show_advanced_ = !show_advanced_;
  }
}

void RomLoadOptionsDialog::DrawFeatureFlagDetails() {
  ImGui::Text(tr("%s Feature Flags"), ICON_MD_FLAG);
  ImGui::Spacing();

  // Overworld flags
  if (ImGui::TreeNodeEx("Overworld", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Checkbox(tr("Save overworld maps"), &options_.save_overworld_maps);
    ImGui::Checkbox(tr("Save entrances"), &options_.save_overworld_entrances);
    ImGui::Checkbox(tr("Save exits"), &options_.save_overworld_exits);
    ImGui::Checkbox(tr("Save items"), &options_.save_overworld_items);
    ImGui::Checkbox(tr("Save sprites"), &options_.save_overworld_sprites);
    ImGui::TreePop();
  }

  // Dungeon flags
  if (ImGui::TreeNodeEx("Dungeon")) {
    ImGui::Checkbox(tr("Save dungeon maps"), &options_.save_dungeon_maps);
    ImGui::TreePop();
  }

  // Graphics flags
  if (ImGui::TreeNodeEx("Graphics")) {
    ImGui::Checkbox(tr("Save all palettes"), &options_.save_all_palettes);
    ImGui::Checkbox(tr("Save GFX groups"), &options_.save_gfx_groups);
    ImGui::TreePop();
  }
}

void RomLoadOptionsDialog::DrawProjectOptions(bool* enter_submitted) {
  ImGui::Text(tr("%s Project Options"), ICON_MD_FOLDER);
  ImGui::Spacing();

  const bool was_creating = options_.create_project;
  if (ImGui::Checkbox(tr("Create associated project file"),
                      &options_.create_project)) {
    if (!was_creating && options_.create_project) {
      focus_project_name_ = true;
    }
  }

  if (options_.create_project) {
    ImGui::Indent();

    ImGui::Text(tr("Project Name:"));
    ImGui::SetNextItemWidth(-1);
    if (focus_project_name_) {
      ImGui::SetKeyboardFocusHere();
      focus_project_name_ = false;
    }
    if (ImGui::InputText("##ProjectName", project_name_buffer_,
                         sizeof(project_name_buffer_),
                         ImGuiInputTextFlags_EnterReturnsTrue)) {
      if (enter_submitted) {
        *enter_submitted = true;
      }
    }
    options_.project_name = project_name_buffer_;

    const std::string validation_error = ValidateOptions(options_);
    if (!validation_error.empty()) {
      gui::StyleColorGuard warn_color(ImGuiCol_Text, gui::GetWarningColor());
      ImGui::TextWrapped("%s %s", ICON_MD_WARNING, validation_error.c_str());
    }

    ImGui::TextColored(
        gui::GetTextSecondaryVec4(),
        tr("Project file stores settings, labels, and preferences."));
    // Same resolution FinalizeNewProject uses for this ROM, so the path shown
    // is the file Continue writes.
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextColored(
          gui::GetTextSecondaryVec4(), tr("Writes %s"),
          ProjectManager::ProjectCreationPathFor(
              options_.project_name, options_.project_path, rom_filename_)
              .c_str());
    }

    ImGui::Unindent();
  }
}

std::string RomLoadOptionsDialog::ValidateOptions(const LoadOptions& options) {
  if (!options.create_project) {
    return {};
  }
  const bool has_non_space =
      std::any_of(options.project_name.begin(), options.project_name.end(),
                  [](unsigned char c) { return !std::isspace(c); });
  if (!has_non_space) {
    return "Enter a project name to create a project file";
  }
  return {};
}

void RomLoadOptionsDialog::TryConfirmOptions() {
  if (!ValidateOptions(options_).empty()) {
    return;
  }
  if (apply_guard_ && !apply_guard_()) {
    Close();
    return;
  }
  // Apply options
  ApplyOptionsToFeatureFlags();
  options_.selected_preset = kPresetNames[selected_preset_index_];

  confirmed_ = true;
  is_open_ = false;

  // Call confirm callback
  if (confirm_callback_) {
    confirm_callback_(options_);
  }
}

void RomLoadOptionsDialog::DrawActionButtons(bool enter_submitted) {
  ImGui::Checkbox(tr("Remember for this ROM file"), &options_.remember_for_rom);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s",
        tr("Skip this dialog the next time this file opens.\n"
           "Change it later with ROM Load Options… in the command palette.\n"
           "Forgotten when the ROM's ZSCustomOverworld version changes."));
  }
  if (options_.remember_for_rom) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(
        gui::GetTextSecondaryVec4(), "%s",
        tr("Next open skips this dialog. Undo with ROM Load Options…"));
  }
  ImGui::Spacing();

  const ImGuiStyle& style = ImGui::GetStyle();
  const std::string confirm_label =
      reviewing_ ? absl::StrFormat("%s Apply", ICON_MD_CHECK)
                 : absl::StrFormat("%s Continue", ICON_MD_CHECK);
  const float min_label_w =
      std::max(ImGui::CalcTextSize(tr("Cancel")).x,
               ImGui::CalcTextSize(confirm_label.c_str()).x) +
      style.FramePadding.x * 4.0f;
  const float button_width = std::max(gui::ScaledPx(120.0f), min_label_w);
  const float spacing = std::max(gui::ScaledPx(10.0f), style.ItemSpacing.x);
  float total_width = button_width * 2 + spacing;

  // Center buttons
  float avail = ImGui::GetContentRegionAvail().x;
  ImGui::SetCursorPosX(std::max(0.0f, (avail - total_width) * 0.5f) +
                       ImGui::GetCursorPosX());

  // Cancel button
  if (ImGui::Button(tr("Cancel"), ImVec2(button_width, 0))) {
    is_open_ = false;
    confirmed_ = false;
  }

  ImGui::SameLine(0, spacing);

  // Confirm button with accent color
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const gui::Color& accent = theme.accent;
  const std::string validation_error = ValidateOptions(options_);
  const bool can_confirm = validation_error.empty();

  {
    gui::StyleColorGuard btn_guard(
        {{ImGuiCol_Button, accent},
         {ImGuiCol_ButtonHovered, accent.Lighter(0.06f)},
         {ImGuiCol_ButtonActive, accent.Darker(0.06f)}});

    bool confirm_clicked = false;
    {
      gui::DisabledScope disabled(!can_confirm);
      // StrFormat needs a literal format, so pick the whole string.
      if (ImGui::Button(confirm_label.c_str(), ImVec2(button_width, 0))) {
        confirm_clicked = true;
      }
      if (!can_confirm &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s %s", ICON_MD_WARNING, validation_error.c_str());
      }
      const ImVec2 rect_min = ImGui::GetItemRectMin();
      const ImVec2 rect_max = ImGui::GetItemRectMax();
      continue_button_id_ = ImGui::GetItemID();
      continue_button_center_ = ImVec2((rect_min.x + rect_max.x) * 0.5f,
                                       (rect_min.y + rect_max.y) * 0.5f);
    }

    if (is_open_ && can_confirm && (confirm_clicked || enter_submitted)) {
      TryConfirmOptions();
    }
  }
}

void RomLoadOptionsDialog::ApplyPreset(const std::string& preset_name) {
  if (preset_name == "Vanilla ROM Hack") {
    options_.enable_custom_overworld = false;
    options_.save_overworld_maps = true;
    options_.save_overworld_entrances = true;
    options_.save_overworld_exits = true;
    options_.save_overworld_items = true;
    options_.save_overworld_sprites = true;
    options_.save_dungeon_maps = false;
    options_.save_all_palettes = false;
    options_.save_gfx_groups = false;
  } else if (preset_name == "ZSCustomOverworld v2") {
    options_.enable_custom_overworld = true;
    options_.save_overworld_maps = true;
    options_.save_overworld_entrances = true;
    options_.save_overworld_exits = true;
    options_.save_overworld_items = true;
    options_.save_overworld_sprites = true;
    options_.save_dungeon_maps = true;
    options_.save_all_palettes = true;
    options_.save_gfx_groups = true;
  } else if (preset_name == kPresetNames[2] ||
             preset_name == "ZSCustomOverworld v3 (Recommended)") {
    options_.enable_custom_overworld = true;
    options_.save_overworld_maps = true;
    options_.save_overworld_entrances = true;
    options_.save_overworld_exits = true;
    options_.save_overworld_items = true;
    options_.save_overworld_sprites = true;
    options_.save_dungeon_maps = true;
    options_.save_all_palettes = true;
    options_.save_gfx_groups = true;
  } else if (preset_name == "Randomizer Compatible") {
    options_.enable_custom_overworld = false;
    options_.save_overworld_maps = false;
    options_.save_overworld_entrances = false;
    options_.save_overworld_exits = false;
    options_.save_overworld_items = false;
    options_.save_overworld_sprites = false;
    options_.save_dungeon_maps = false;
    options_.save_all_palettes = false;
    options_.save_gfx_groups = false;
  }
}

void RomLoadOptionsDialog::ApplyOptionsToFeatureFlags() {
  ApplyToFeatureFlags(options_, core::FeatureFlags::get());
}

void RomLoadOptionsDialog::ApplyToFeatureFlags(
    const LoadOptions& options, core::FeatureFlags::Flags& flags) {
  flags.overworld.kSaveOverworldMaps = options.save_overworld_maps;
  flags.overworld.kSaveOverworldEntrances = options.save_overworld_entrances;
  flags.overworld.kSaveOverworldExits = options.save_overworld_exits;
  flags.overworld.kSaveOverworldItems = options.save_overworld_items;
  flags.overworld.kSaveOverworldSprites = options.save_overworld_sprites;
  flags.overworld.kLoadCustomOverworld = options.enable_custom_overworld;
  if (!options.enable_custom_overworld) {
    flags.overworld.kApplyZSCustomOverworldASM = false;
  }
  flags.overworld.kEnableSpecialWorldExpansion = options.enable_tail_expansion;
  flags.kSaveDungeonMaps = options.save_dungeon_maps;
  flags.kSaveAllPalettes = options.save_all_palettes;
  flags.kSaveGfxGroups = options.save_gfx_groups;
}

RomLoadOptionsDialog::LoadOptions RomLoadOptionsDialog::OptionsFromFeatureFlags(
    const core::FeatureFlags::Flags& flags) {
  LoadOptions options;
  options.save_overworld_maps = flags.overworld.kSaveOverworldMaps;
  options.save_overworld_entrances = flags.overworld.kSaveOverworldEntrances;
  options.save_overworld_exits = flags.overworld.kSaveOverworldExits;
  options.save_overworld_items = flags.overworld.kSaveOverworldItems;
  options.save_overworld_sprites = flags.overworld.kSaveOverworldSprites;
  options.enable_custom_overworld = flags.overworld.kLoadCustomOverworld;
  options.enable_tail_expansion = flags.overworld.kEnableSpecialWorldExpansion;
  options.save_dungeon_maps = flags.kSaveDungeonMaps;
  options.save_all_palettes = flags.kSaveAllPalettes;
  options.save_gfx_groups = flags.kSaveGfxGroups;
  return options;
}

std::string RomLoadOptionsDialog::EncodeRememberedChoice(
    const LoadOptions& options, int zso_version_byte) {
  std::string encoded =
      absl::StrCat("v=", kRememberedChoiceVersion, ";zso=", zso_version_byte);
  for (const auto& flag : kRememberedFlags) {
    absl::StrAppend(&encoded, ";", flag.key, "=",
                    options.*flag.member ? "1" : "0");
  }

  // ';' separates fields, and a tab or newline would split the legacy INI
  // line, so neither may reach the stored preset name.
  std::string preset = options.selected_preset;
  preset.erase(std::remove_if(preset.begin(), preset.end(),
                              [](char c) {
                                return c == ';' || c == '\t' || c == '\r' ||
                                       c == '\n';
                              }),
               preset.end());
  if (!preset.empty()) {
    absl::StrAppend(&encoded, ";preset=", preset);
  }
  return encoded;
}

std::optional<RomLoadOptionsDialog::RememberedChoice>
RomLoadOptionsDialog::DecodeRememberedChoice(std::string_view encoded) {
  const auto as_absl_view = [](std::string_view view) {
    return absl::string_view(view.data(), view.size());
  };
  std::unordered_map<std::string_view, std::string_view> fields;
  for (absl::string_view absl_part :
       absl::StrSplit(as_absl_view(encoded), ';', absl::SkipEmpty())) {
    const std::string_view part(absl_part.data(), absl_part.size());
    const size_t eq = part.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }
    fields[part.substr(0, eq)] = part.substr(eq + 1);
  }

  int version = 0;
  auto it = fields.find("v");
  if (it == fields.end() ||
      !absl::SimpleAtoi(as_absl_view(it->second), &version) ||
      version != kRememberedChoiceVersion) {
    return std::nullopt;
  }

  RememberedChoice choice;
  it = fields.find("zso");
  if (it == fields.end() ||
      !absl::SimpleAtoi(as_absl_view(it->second), &choice.zso_version_byte) ||
      choice.zso_version_byte < 0 || choice.zso_version_byte > 0xFF) {
    return std::nullopt;
  }

  for (const auto& flag : kRememberedFlags) {
    it = fields.find(flag.key);
    if (it == fields.end() || (it->second != "0" && it->second != "1")) {
      return std::nullopt;
    }
    choice.options.*flag.member = it->second == "1";
  }

  it = fields.find("preset");
  if (it != fields.end()) {
    choice.options.selected_preset = std::string(it->second);
  }
  return choice;
}

std::string RomLoadOptionsDialog::RomChoiceKey(const std::string& rom_path) {
  if (rom_path.empty()) {
    return {};
  }
  std::filesystem::path path(rom_path);
  if (path.is_relative()) {
    std::error_code ec;
    auto absolute = std::filesystem::absolute(path, ec);
    if (!ec) {
      path = std::move(absolute);
    }
  }
  return path.lexically_normal().string();
}

bool RomLoadOptionsDialog::OverworldLoadOptionsChanged() const {
  return options_.enable_custom_overworld != loaded_custom_overworld_ ||
         options_.enable_tail_expansion != loaded_tail_expansion_;
}

}  // namespace editor
}  // namespace yaze
