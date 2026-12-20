#include "app/editor/shell/dialogs/new_project_dialog.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <system_error>

#include "absl/strings/str_format.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "util/file_util.h"

namespace yaze {
namespace editor {

namespace {

struct TemplateDescriptor {
  const char* id;
  const char* icon;
  const char* name;
  const char* use_when;
  const char* what_changes;
  int skill_level;  // 1 beginner, 2 intermediate, 3 advanced
};

// Canonical visual catalog for guided project creation. Command-palette
// actions use the same stable template IDs.
constexpr TemplateDescriptor kTemplates[] = {
    {"Vanilla ROM Hack", ICON_MD_COTTAGE, "Vanilla ROM Hack",
     "Edit rooms, sprites, or graphics without custom code.",
     "Creates a project on top of the ROM. The ROM itself is only modified "
     "when you save edits inside the editors.",
     1},
    {"ZSCustomOverworld v3", ICON_MD_TERRAIN, "ZScream (ZSCustomOverworld v3)",
     "ZScream-compatible hack with resized overworld areas and custom map "
     "features.",
     "Configures editor save flags for a ROM that already uses ZSO3. It does "
     "not install the ZSO3 ASM patch.",
     2},
    {"Yaze Expanded", ICON_MD_AUTO_AWESOME, "Yaze Expanded (Experimental)",
     "Fully expanded hack with modular opt-in features: 192 overworld areas, "
     "expanded 4bpp graphics sheets, entrances, transports, and wall-kits.",
     "Enables Yaze Expanded feature flags (standard 296 dungeon rooms kept; "
     "toggle individual capabilities anytime in Project Management). Does not "
     "auto-patch the ROM.",
     3},
    {NewProjectDialog::kPageTile16Template, ICON_MD_AUTO_AWESOME,
     "Yaze Expanded • Revision 5 (Experimental)",
     "Your ROM already uses revision 5 page-based Tile16 terrain.",
     "Enables experimental terrain editing for this project and records the "
     "selected ROM hash. Keeps the existing ROM layout.",
     3},
    {"ZSCustomOverworld v2", ICON_MD_MAP, "ZSCustomOverworld v2",
     "Port an older hack that already uses ZSO v2.",
     "Configures editor save flags for a ROM that already uses legacy ZSO2. "
     "It does not install the patch.",
     2},
    {"Randomizer Compatible", ICON_MD_SHUFFLE, "Randomizer Compatible",
     "Build a ROM that has to work with ALTTPR or similar.",
     "Uses conservative save flags that avoid ASM hooks and overworld "
     "remapping; validate the finished ROM with your target randomizer.",
     3},
};
constexpr int kTemplateCount = sizeof(kTemplates) / sizeof(kTemplates[0]);

int FindTemplateIndex(const std::string& name) {
  if (name.empty())
    return 0;
  for (int i = 0; i < kTemplateCount; ++i) {
    if (name == kTemplates[i].id || name == kTemplates[i].name)
      return i;
  }
  return 0;
}

std::string TrimWhitespace(const std::string& value) {
  size_t start = 0;
  while (start < value.size() &&
         std::isspace(static_cast<unsigned char>(value[start]))) {
    ++start;
  }
  size_t end = value.size();
  while (end > start &&
         std::isspace(static_cast<unsigned char>(value[end - 1]))) {
    --end;
  }
  return value.substr(start, end - start);
}

}  // namespace

NewProjectDialog::ValidationResult NewProjectDialog::ValidateInputs(
    const std::string& rom_path, const std::string& project_name) {
  ValidationResult result;
  const std::string trimmed_rom = TrimWhitespace(rom_path);
  const std::string trimmed_name = TrimWhitespace(project_name);

  if (trimmed_rom.empty()) {
    result.rom_valid = false;
  } else {
    std::error_code ec;
    result.rom_valid = std::filesystem::is_regular_file(trimmed_rom, ec) && !ec;
  }
  result.name_valid = !trimmed_name.empty();
  result.can_create = result.rom_valid && result.name_valid;

  if (!result.rom_valid && trimmed_rom.empty()) {
    result.reason = "Select an existing source ROM to continue";
  } else if (!result.rom_valid) {
    result.reason = "Choose an existing ROM file";
  } else if (!result.name_valid) {
    result.reason = "Enter a project name to continue";
  }
  return result;
}

std::vector<std::string> NewProjectDialog::TemplateNames() {
  std::vector<std::string> names;
  names.reserve(kTemplateCount);
  for (const auto& entry : kTemplates) {
    names.emplace_back(entry.name);
  }
  return names;
}

const char* NewProjectDialog::SelectedTemplateId() const {
  return kTemplates[selected_template_].id;
}

void NewProjectDialog::Open(const std::string& initial_template) {
  selected_template_ = FindTemplateIndex(initial_template);
  // Seed the project name with the template name so users who don't care
  // about naming get something reasonable by default — they can still edit.
  std::snprintf(project_name_buffer_, sizeof(project_name_buffer_), "%s",
                kTemplates[selected_template_].name);
  rom_path_buffer_[0] = '\0';
  status_message_.clear();
  open_requested_ = true;
  just_opened_ = true;
  focus_primary_input_ = true;
}

void NewProjectDialog::Reset() {
  open_requested_ = false;
  just_opened_ = false;
  focus_primary_input_ = false;
  status_message_.clear();
}

void NewProjectDialog::ApplyTemplateSelection(const std::string& name) {
  const bool using_suggestion =
      std::strcmp(project_name_buffer_, kTemplates[selected_template_].name) ==
      0;
  selected_template_ = FindTemplateIndex(name);
  if (using_suggestion) {
    std::snprintf(project_name_buffer_, sizeof(project_name_buffer_), "%s",
                  kTemplates[selected_template_].name);
  }
  status_message_.clear();
}

bool NewProjectDialog::Draw() {
  if (!open_requested_)
    return false;

  constexpr const char* kPopupId = "##new_project_dialog";
  if (just_opened_) {
    ImGui::OpenPopup(kPopupId);
    just_opened_ = false;
  }

  ImGui::SetNextWindowSize(
      ImVec2(std::min(620.0f, ImGui::GetMainViewport()->WorkSize.x * 0.95f), 0),
      ImGuiCond_Always);
  if (!ImGui::BeginPopupModal(kPopupId, nullptr,
                              ImGuiWindowFlags_AlwaysAutoResize |
                                  ImGuiWindowFlags_NoSavedSettings)) {
    // Popup closed externally (escape key inside ImGui's own machinery, etc.).
    Reset();
    return false;
  }

  const bool combo_open =
      ImGui::IsPopupOpen("##template_combo", ImGuiPopupFlags_None);
  const bool cancel_via_esc =
      !combo_open &&
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false);
  if (cancel_via_esc) {
    ImGui::CloseCurrentPopup();
    Reset();
    ImGui::EndPopup();
    return false;
  }

  const ImVec4 text_secondary = gui::GetTextSecondaryVec4();

  ImGui::TextUnformatted(ICON_MD_ROCKET_LAUNCH " Start a new project");
  {
    gui::StyleColorGuard text_guard(ImGuiCol_Text, text_secondary);
    ImGui::TextWrapped(
        tr("Pick a template, point at the ROM it should build on, and give the "
           "project a name. The project file will be saved beside the source "
           "ROM."));
  }
  ImGui::Separator();
  ImGui::Spacing();

  // --- Template picker ------------------------------------------------------
  ImGui::TextUnformatted(tr("Template"));
  const char* combo_preview = kTemplates[selected_template_].name;
  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo("##template_combo", combo_preview)) {
    for (int i = 0; i < kTemplateCount; ++i) {
      const bool selected = (i == selected_template_);
      const std::string label =
          absl::StrFormat("%s  %s", kTemplates[i].icon, kTemplates[i].name);
      if (ImGui::Selectable(label.c_str(), selected)) {
        ApplyTemplateSelection(kTemplates[i].id);
      }
      if (selected)
        ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }

  // Template description block — gives the user an at-a-glance sense of what
  // the checkbox actually does, same copy as the welcome screen details.
  const TemplateDescriptor& tmpl = kTemplates[selected_template_];
  {
    gui::StyleColorGuard text_guard(ImGuiCol_Text, text_secondary);
    ImGui::TextWrapped(tr("%s Use when: %s"), ICON_MD_LIGHTBULB, tmpl.use_when);
    ImGui::TextWrapped(tr("%s Effect: %s"), ICON_MD_EDIT, tmpl.what_changes);
    const char* skill_tag = tmpl.skill_level == 1   ? "Beginner"
                            : tmpl.skill_level == 2 ? "Intermediate"
                                                    : "Advanced";
    ImGui::TextWrapped(tr("%s Skill: %s"), ICON_MD_INFO, skill_tag);
  }

  ImGui::Spacing();

  // --- ROM picker -----------------------------------------------------------
  bool submit_requested = false;
  const bool focus_rom = focus_primary_input_ && rom_path_buffer_[0] == '\0';
  const bool focus_name = focus_primary_input_ && !focus_rom;
  if (focus_primary_input_) {
    focus_primary_input_ = false;
  }

  ImGui::TextUnformatted(tr("Source ROM"));
  const float browse_width = ImGui::CalcTextSize(" Browse…").x +
                             ImGui::CalcTextSize(ICON_MD_FOLDER_OPEN).x +
                             ImGui::GetStyle().FramePadding.x * 2.0f + 8.0f;
  ImGui::SetNextItemWidth(-browse_width - ImGui::GetStyle().ItemSpacing.x);
  if (focus_rom) {
    ImGui::SetKeyboardFocusHere();
  }
  if (ImGui::InputText("##rom_path", rom_path_buffer_, sizeof(rom_path_buffer_),
                       ImGuiInputTextFlags_EnterReturnsTrue)) {
    submit_requested = true;
  }
  if (ImGui::IsItemEdited())
    status_message_.clear();
  ImGui::SameLine();
  if (ImGui::Button(
          absl::StrFormat("%s Browse…", ICON_MD_FOLDER_OPEN).c_str())) {
    auto picked = util::FileDialogWrapper::ShowOpenFileDialog();
    if (!picked.empty()) {
      std::snprintf(rom_path_buffer_, sizeof(rom_path_buffer_), "%s",
                    picked.c_str());
      status_message_.clear();
    }
  }

  ImGui::Dummy(ImVec2(0.0f, 8.0f));

  // --- Project name ---------------------------------------------------------
  ImGui::TextUnformatted(tr("Project name"));
  ImGui::SetNextItemWidth(-1);
  if (focus_name) {
    ImGui::SetKeyboardFocusHere();
  }
  if (ImGui::InputText("##project_name", project_name_buffer_,
                       sizeof(project_name_buffer_),
                       ImGuiInputTextFlags_EnterReturnsTrue)) {
    submit_requested = true;
  }
  if (ImGui::IsItemEdited())
    status_message_.clear();
  {
    gui::StyleColorGuard text_guard(ImGuiCol_Text, text_secondary);
    ImGui::TextWrapped(tr(
        "Used as the project display name and to derive the project filename. "
        "Spaces are replaced with underscores."));
  }

  ImGui::Dummy(ImVec2(0.0f, 8.0f));
  ImGui::Separator();
  ImGui::Dummy(ImVec2(0.0f, 8.0f));

  // --- Actions --------------------------------------------------------------
  const std::string rom_path = TrimWhitespace(std::string(rom_path_buffer_));
  const std::string project_name =
      TrimWhitespace(std::string(project_name_buffer_));
  const ValidationResult validation = ValidateInputs(rom_path, project_name);
  const bool can_create = validation.can_create;

  if (!combo_open && can_create &&
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
      (ImGui::IsKeyPressed(ImGuiKey_Enter, /*repeat=*/false) ||
       ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, /*repeat=*/false))) {
    submit_requested = true;
  }

  bool created = false;
  bool create_clicked = false;
  {
    gui::DisabledScope disabled(!can_create);
    if (ImGui::Button(ICON_MD_ROCKET_LAUNCH " Create project",
                      ImVec2(180, 0))) {
      create_clicked = true;
    }
    if (!can_create &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s %s", ICON_MD_WARNING, validation.reason.c_str());
    }
  }
  if (create_clicked || (submit_requested && can_create)) {
    const auto status =
        create_callback_
            ? create_callback_(SelectedTemplateId(), rom_path, project_name)
            : absl::FailedPreconditionError(
                  "Project creation callback is not configured");
    if (!status.ok()) {
      status_message_ = absl::StrFormat("Create failed: %s", status.message());
    } else {
      created = true;
    }
  }
  if (created) {
    ImGui::CloseCurrentPopup();
    Reset();
    ImGui::EndPopup();
    return false;
  }

  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_CLOSE " Cancel", ImVec2(100, 0))) {
    ImGui::CloseCurrentPopup();
    Reset();
    ImGui::EndPopup();
    return false;
  }

  // Keep longer errors inside the form, including after a template retry.
  if (!can_create || !status_message_.empty()) {
    const auto color =
        !can_create ? gui::ConvertColorToImVec4(
                          gui::ThemeManager::Get().GetCurrentTheme().warning)
                    : gui::GetErrorColor();
    gui::StyleColorGuard guard(ImGuiCol_Text, color);
    ImGui::TextWrapped(
        "%s %s", !can_create ? ICON_MD_WARNING : ICON_MD_ERROR_OUTLINE,
        !can_create ? validation.reason.c_str() : status_message_.c_str());
  }

  ImGui::EndPopup();
  return true;
}

}  // namespace editor
}  // namespace yaze
