#include "app/editor/shell/windows/project_management_panel.h"
#include "util/i18n/tr.h"

#include <algorithm>

#include "absl/strings/str_format.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/session/project_build_workflow.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "rom/rom.h"
#include "util/platform_paths.h"
#include "yaze_config.h"

namespace yaze {
namespace editor {

namespace {

template <size_t N>
void CopyToBuffer(std::array<char, N>* buffer, const std::string& value) {
  buffer->fill('\0');
  const size_t length = std::min(value.size(), N - 1);
  std::copy_n(value.data(), length, buffer->data());
}

ImVec4 WorkflowColor(ProjectWorkflowState state) {
  switch (state) {
    case ProjectWorkflowState::kRunning:
      return gui::GetInfoColor();
    case ProjectWorkflowState::kSuccess:
      return gui::GetSuccessColor();
    case ProjectWorkflowState::kFailure:
      return gui::GetErrorColor();
    case ProjectWorkflowState::kIdle:
    default:
      return gui::GetTextSecondaryVec4();
  }
}

const char* WorkflowIcon(ProjectWorkflowState state, const char* fallback) {
  switch (state) {
    case ProjectWorkflowState::kRunning:
      return ICON_MD_SYNC;
    case ProjectWorkflowState::kSuccess:
      return ICON_MD_CHECK_CIRCLE;
    case ProjectWorkflowState::kFailure:
      return ICON_MD_ERROR;
    case ProjectWorkflowState::kIdle:
    default:
      return fallback;
  }
}

void DrawWorkflowCard(const ProjectWorkflowStatus& status,
                      const char* fallback_icon, bool show_output_tail = true) {
  if (!status.visible) {
    return;
  }

  gui::ColoredTextF(
      WorkflowColor(status.state), "%s %s",
      WorkflowIcon(status.state, fallback_icon),
      status.summary.empty() ? status.label.c_str() : status.summary.c_str());
  if (!status.detail.empty()) {
    ImGui::TextWrapped("%s", status.detail.c_str());
  }
  if (show_output_tail && !status.output_tail.empty()) {
    ImGui::TextWrapped("%s", status.output_tail.c_str());
  }
}

}  // namespace

void ProjectManagementPanel::SetProject(project::YazeProject* project,
                                        bool dirty) {
  project_ = project;
  project_dirty_ = dirty;
  history_cache_.clear();
  history_dirty_ = true;
  ReloadProjectBuffers();
}

void ProjectManagementPanel::ReloadProjectBuffers() {
  if (!project_) {
    name_buffer_.fill('\0');
    author_buffer_.fill('\0');
    description_buffer_.fill('\0');
    code_buffer_.fill('\0');
    assets_buffer_.fill('\0');
    build_buffer_.clear();
    script_buffer_.clear();
    run_buffer_.clear();
    custom_run_preset_selected_ = false;
    return;
  }

  CopyToBuffer(&name_buffer_, project_->name);
  CopyToBuffer(&author_buffer_, project_->metadata.author);
  CopyToBuffer(&description_buffer_, project_->metadata.description);
  CopyToBuffer(&code_buffer_, project_->code_folder);
  CopyToBuffer(&assets_buffer_, project_->assets_folder);
  build_buffer_ = project_->build_target;
  script_buffer_ = project_->build_script;
  run_buffer_ = project_->run_script;
  custom_run_preset_selected_ =
      (!run_buffer_.empty() && MatchEmulatorLauncherPreset(run_buffer_) ==
                                   EmulatorLauncherPresetKind::kCustom);
}

absl::Status ProjectManagementPanel::SaveProjectEdits() {
  if (!save_project_callback_) {
    return absl::FailedPreconditionError("Project save callback unavailable");
  }
  auto status = save_project_callback_();
  if (status.ok()) {
    project_dirty_ = false;
  }
  return status;
}

void ProjectManagementPanel::Draw() {
  if (!project_) {
    ImGui::TextDisabled(tr("No project loaded"));
    ImGui::Spacing();
    ImGui::TextWrapped(
        tr("Open a .yaze project file or create a new project to access "
           "project management features."));
    return;
  }

  DrawQuickActions();
  ImGui::Separator();
  DrawProjectOverview();
  ImGui::Separator();
  DrawCapabilityProfile();
  ImGui::Separator();
  DrawStorageLocations();
  ImGui::Separator();
  DrawRomManagement();
  ImGui::Separator();
  DrawVersionControl();
}

void ProjectManagementPanel::DrawProjectOverview() {
  // Section header
  gui::ColoredTextF(gui::GetPrimaryVec4(), "%s Project",
                    ICON_MD_FOLDER_SPECIAL);
  ImGui::Spacing();

  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Project Format:"));
  ImGui::SameLine();
  ImGui::Text("%s", project_->format == project::ProjectFormat::kYazeNative
                        ? ".yaze"
                        : ".zsproj");

  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Project YAZE Version:"));
  ImGui::SameLine();
  const std::string& project_version = project_->metadata.yaze_version;
  if (project_version.empty()) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning), tr("Unknown"));
  } else if (project_version != YAZE_VERSION_STRING) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning), "%s",
                       project_version.c_str());
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Project saved with v%s; running v%s"),
                        project_version.c_str(), YAZE_VERSION_STRING);
    }
  } else {
    ImGui::Text("%s", project_version.c_str());
  }

  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Running YAZE:"));
  ImGui::SameLine();
  ImGui::Text("%s", YAZE_VERSION_STRING);

  // Project file path (read-only, click to copy)
  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Path:"));
  ImGui::SameLine();
  const bool has_project_path = !project_->filepath.empty();
  {
    gui::DisabledScope disabled(!has_project_path);
    const std::string project_path_label =
        has_project_path ? project_->filepath + "##project_path"
                         : std::string("(no project file)##project_path");
    if (ImGui::Selectable(project_path_label.c_str(), false,
                          ImGuiSelectableFlags_None,
                          ImVec2(ImGui::GetContentRegionAvail().x, 0)) &&
        has_project_path) {
      ImGui::SetClipboardText(project_->filepath.c_str());
      if (toast_manager_) {
        toast_manager_->Show("Path copied to clipboard", ToastType::kInfo);
      }
    }
    if (has_project_path && ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Click to copy path"));
    }
  }

  ImGui::Spacing();

  // Editable Project Name
  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Project Name:"));
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  if (ImGui::InputText("##project_name", name_buffer_.data(),
                       name_buffer_.size())) {
    project_->name = name_buffer_.data();
    project_dirty_ = true;
  }

  // Editable Author
  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Author:"));
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  if (ImGui::InputText("##author", author_buffer_.data(),
                       author_buffer_.size())) {
    project_->metadata.author = author_buffer_.data();
    project_dirty_ = true;
  }

  // Editable Description
  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Description:"));
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  if (ImGui::InputTextMultiline("##description", description_buffer_.data(),
                                description_buffer_.size(), ImVec2(0, 60))) {
    project_->metadata.description = description_buffer_.data();
    project_dirty_ = true;
  }

  ImGui::Spacing();
}

void ProjectManagementPanel::DrawCapabilityProfile() {
  if (!project_) {
    return;
  }

  gui::ColoredTextF(gui::GetPrimaryVec4(), "%s Capability Profile",
                    ICON_MD_TUNE);
  ImGui::Spacing();

  const auto current_tier =
      project::InferCapabilityTier(project_->feature_flags);
  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Active Tier:"));
  ImGui::SameLine();
  ImGui::Text("%s", project::CapabilityTierName(current_tier));

  const float btn_w =
      std::max(84.0f, (ImGui::GetContentRegionAvail().x - 16.0f) / 3.0f);
  if (ImGui::Button("Vanilla##tier_vanilla", ImVec2(btn_w, 0))) {
    project::ApplyCapabilityTier(project::ProjectCapabilityTier::kVanilla,
                                 &project_->feature_flags);
    project_dirty_ = true;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Standard vanilla ALTTP editing (no custom ASM flags)");
  }
  ImGui::SameLine();
  if (ImGui::Button("ZScream##tier_zscream", ImVec2(btn_w, 0))) {
    project::ApplyCapabilityTier(
        project::ProjectCapabilityTier::kZScreamCompatible,
        &project_->feature_flags);
    project_dirty_ = true;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "ZSCustomOverworld v3 compatible overworld and save flags");
  }
  ImGui::SameLine();
  if (ImGui::Button("Yaze Expanded##tier_expanded", ImVec2(btn_w, 0))) {
    project::ApplyCapabilityTier(project::ProjectCapabilityTier::kYazeExpanded,
                                 &project_->feature_flags);
    project_dirty_ = true;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Enable all modular Yaze Expanded features (standard 296 rooms kept)");
  }

  ImGui::Spacing();
  ImGui::TextDisabled("Modular Expansion Opt-Ins:");

  auto& flags = project_->feature_flags;
  auto flag_checkbox = [&](const char* label, bool* value,
                           const char* tooltip) {
    if (ImGui::Checkbox(label, value)) {
      project_dirty_ = true;
    }
    if (tooltip && ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tooltip);
    }
  };

  flag_checkbox(
      "ZScream / ZSCustomOverworld (v3)", &flags.overworld.kLoadCustomOverworld,
      "Enable resized areas, custom palettes, and ZSCustomOverworld headers.");
  flag_checkbox(
      "Expanded Overworld (192 areas $00-$BF)",
      &flags.overworld.kEnableSpecialWorldExpansion,
      "Enable the expanded special-world area range ($A0-$BF) alongside "
      "standard areas.");
  flag_checkbox("Expanded Graphics Sheets (4bpp / >$DE)",
                &flags.kEnableExpandedGraphicsSheets,
                "Opt into expanded graphics sheet tables beyond legacy 223 "
                "sheets and project 4bpp asset catalogs.");
  flag_checkbox("Expanded Entrances", &flags.kEnableExpandedEntrances,
                "Opt into expanded overworld/dungeon entrance tables.");
  flag_checkbox("Expanded Transports / Flight Locations",
                &flags.kEnableExpandedTransports,
                "Opt into expanded bird/flute transport & whirlpool tables.");
  flag_checkbox("Compiled Wall-Kit Profiles", &flags.kEnableCompiledWallKits,
                "Opt into compiled dungeon wall-kit profiles (WKPM/WSR1) and "
                "style manifests.");
  flag_checkbox("Custom Dungeon Objects", &flags.kEnableCustomObjects,
                "Enable custom dungeon object authoring and object-tile "
                "panels.");
  flag_checkbox("Custom Dungeon Collision", &flags.dungeon.kSaveCollision,
                "Save custom per-room dungeon collision overlays.");
  flag_checkbox("Dungeon Water Fill Zones", &flags.dungeon.kSaveWaterFillZones,
                "Save per-room dungeon water fill zone tables.");

  ImGui::TextDisabled(
      "Dungeon rooms remain the standard 296-room table ($000-$127).");
  ImGui::Spacing();
}

void ProjectManagementPanel::DrawStorageLocations() {
  gui::ColoredTextF(gui::GetPrimaryVec4(), "%s Storage", ICON_MD_STORAGE);
  ImGui::Spacing();

  ImGui::TextWrapped(tr(
      "Primary data lives under the .yaze root. Click any path to copy it."));
  ImGui::Spacing();

  auto app_root = util::PlatformPaths::GetAppDataDirectory();
  if (!app_root.ok()) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    ImGui::TextColored(gui::ConvertColorToImVec4(theme.error),
                       tr("Storage unavailable: %s"),
                       std::string(app_root.status().message()).c_str());
    return;
  }

  std::vector<std::pair<const char*, std::filesystem::path>> locations = {
      {"Root", *app_root},
      {"Projects", *app_root / "projects"},
      {"Layouts", *app_root / "layouts"},
      {"Workspaces", *app_root / "workspaces"},
      {"Logs", *app_root / "logs"},
      {"Agent", *app_root / "agent"}};

  auto temp_root = util::PlatformPaths::GetTempDirectory();
  if (temp_root.ok()) {
    locations.emplace_back("Temp", *temp_root);
  }

  if (ImGui::BeginTable("##storage_locations", 2,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                            ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Location", ImGuiTableColumnFlags_WidthFixed,
                            110.0f);
    ImGui::TableSetupColumn("Path", ImGuiTableColumnFlags_WidthStretch);
    for (const auto& entry : locations) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextColored(gui::GetTextSecondaryVec4(), "%s", entry.first);
      ImGui::TableNextColumn();
      const std::string display_path =
          util::PlatformPaths::NormalizePathForDisplay(entry.second);
      gui::IdScope entry_scope(entry.first);
      if (ImGui::Selectable(display_path.c_str(), false,
                            ImGuiSelectableFlags_SpanAllColumns)) {
        ImGui::SetClipboardText(display_path.c_str());
        if (toast_manager_) {
          toast_manager_->Show("Path copied to clipboard", ToastType::kInfo);
        }
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(tr("Click to copy"));
      }
    }
    ImGui::EndTable();
  }

  ImGui::Spacing();
}

void ProjectManagementPanel::DrawRomManagement() {
  gui::ColoredTextF(gui::GetPrimaryVec4(), "%s ROM File", ICON_MD_MEMORY);
  ImGui::Spacing();

  // Current ROM
  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Current ROM:"));
  if (project_->rom_filename.empty()) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning),
                       tr("Not configured"));
  } else {
    // Show just the filename, full path on hover
    std::string filename = project_->rom_filename;
    size_t pos = filename.find_last_of("/\\");
    if (pos != std::string::npos) {
      filename = filename.substr(pos + 1);
    }
    ImGui::Text("%s", filename.c_str());
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", project_->rom_filename.c_str());
    }
  }

  // ROM status
  if (rom_ && rom_->is_loaded()) {
    ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Title:"));
    ImGui::SameLine();
    ImGui::Text("%s", rom_->title().c_str());

    ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Size:"));
    ImGui::SameLine();
    ImGui::Text(tr("%.2f MB"),
                static_cast<float>(rom_->size()) / (1024 * 1024));

    if (rom_->dirty()) {
      const auto& theme2 = gui::ThemeManager::Get().GetCurrentTheme();
      ImGui::TextColored(gui::ConvertColorToImVec4(theme2.warning),
                         tr("%s Unsaved changes"), ICON_MD_WARNING);
    }
  }

  ImGui::Spacing();

  // Action buttons
  float button_width = (ImGui::GetContentRegionAvail().x - 8) / 2;

  if (ImGui::Button(ICON_MD_SWAP_HORIZ " Swap ROM", ImVec2(button_width, 0))) {
    if (swap_rom_callback_) {
      swap_rom_callback_();
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Replace the ROM file for this project"));
  }

  ImGui::SameLine();

  if (ImGui::Button(ICON_MD_REFRESH " Reload", ImVec2(button_width, 0))) {
    if (reload_rom_callback_) {
      reload_rom_callback_();
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Reload ROM from disk"));
  }

  ImGui::Spacing();
}

void ProjectManagementPanel::DrawVersionControl() {
  gui::ColoredTextF(gui::GetPrimaryVec4(), "%s Version Control",
                    ICON_MD_HISTORY);
  ImGui::Spacing();

  if (!version_manager_) {
    ImGui::TextDisabled(tr("Version manager not available"));
    return;
  }

  bool git_initialized = version_manager_->IsGitInitialized();

  if (!git_initialized) {
    ImGui::TextWrapped(
        tr("Git is not initialized for this project. Initialize Git to enable "
           "version control and snapshots."));
    ImGui::Spacing();

    if (ImGui::Button(ICON_MD_ADD " Initialize Git",
                      ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
      auto status = version_manager_->InitializeGit();
      if (status.ok()) {
        if (toast_manager_) {
          toast_manager_->Show("Git repository initialized",
                               ToastType::kSuccess);
        }
      } else {
        if (toast_manager_) {
          toast_manager_->Show(
              absl::StrFormat("Failed to initialize Git: %s", status.message()),
              ToastType::kError);
        }
      }
    }
    return;
  }

  // Show current commit
  std::string current_hash = version_manager_->GetCurrentHash();
  if (!current_hash.empty()) {
    ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Current:"));
    ImGui::SameLine();
    ImGui::Text("%s", current_hash.substr(0, 7).c_str());
  }

  ImGui::Spacing();

  // Create snapshot section
  ImGui::Text(tr("Create Snapshot:"));
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  ImGui::InputTextWithHint("##snapshot_msg", "Snapshot message...",
                           snapshot_message_, sizeof(snapshot_message_));

  if (ImGui::Button(ICON_MD_CAMERA_ALT " Create Snapshot",
                    ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
    std::string msg =
        snapshot_message_[0] ? snapshot_message_ : "Manual snapshot";
    auto result = version_manager_->CreateSnapshot(msg);
    if (result.ok()) {
      if (toast_manager_) {
        toast_manager_->Show(
            absl::StrFormat("Snapshot created: %s", result->commit_hash),
            ToastType::kSuccess);
      }
      snapshot_message_[0] = '\0';
      history_dirty_ = true;
    } else {
      if (toast_manager_) {
        toast_manager_->Show(
            absl::StrFormat("Snapshot failed: %s", result.status().message()),
            ToastType::kError);
      }
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        tr("Create a snapshot of your project (Git commit + ROM backup)"));
  }

  // Show recent history
  DrawSnapshotHistory();
}

void ProjectManagementPanel::DrawSnapshotHistory() {
  if (!version_manager_ || !version_manager_->IsGitInitialized()) {
    return;
  }

  ImGui::Spacing();
  if (ImGui::CollapsingHeader(ICON_MD_LIST " Recent Snapshots",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    // Refresh history if needed
    if (history_dirty_) {
      history_cache_ = version_manager_->GetHistory(5);
      history_dirty_ = false;
    }

    if (history_cache_.empty()) {
      ImGui::TextDisabled(tr("No snapshots yet"));
    } else {
      for (const auto& entry : history_cache_) {
        // Format: "hash message"
        size_t space_pos = entry.find(' ');
        std::string hash =
            space_pos != std::string::npos ? entry.substr(0, 7) : entry;
        std::string message =
            space_pos != std::string::npos ? entry.substr(space_pos + 1) : "";

        gui::ColoredText(hash.c_str(), gui::GetTextSecondaryVec4());
        ImGui::SameLine();
        ImGui::TextWrapped("%s", message.c_str());
      }
    }
  }
}

void ProjectManagementPanel::DrawQuickActions() {
  gui::ColoredTextF(gui::GetPrimaryVec4(), "%s Quick Actions", ICON_MD_BOLT);
  ImGui::Spacing();

  float button_width = ImGui::GetContentRegionAvail().x;

  // Show unsaved indicator
  if (project_dirty_) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning),
                       tr("%s Project has unsaved changes"), ICON_MD_EDIT);
    ImGui::Spacing();
  }

  if (ImGui::Button(ICON_MD_SAVE " Save Project", ImVec2(button_width, 0))) {
    (void)SaveProjectEdits();
  }
  gui::AutoRegisterLastItem("button", "Save Project");

  if (ImGui::Button(ICON_MD_BUILD " Build Project", ImVec2(button_width, 0))) {
    if (build_project_callback_) {
      build_project_callback_();
    }
  }
  gui::AutoRegisterLastItem("button", "Build Project");

  if (build_status_.state == ProjectWorkflowState::kRunning &&
      cancel_build_callback_) {
    if (ImGui::Button(ICON_MD_CANCEL " Cancel Build",
                      ImVec2(button_width, 0))) {
      cancel_build_callback_();
    }
  }

  if (ImGui::Button(ICON_MD_PLAY_ARROW " Run Project Output",
                    ImVec2(button_width, 0))) {
    if (run_project_callback_) {
      run_project_callback_();
    }
  }
  gui::AutoRegisterLastItem("button", "Run Project Output");

  if (build_status_.visible || run_status_.visible) {
    ImGui::Spacing();
    gui::ColoredTextF(gui::GetPrimaryVec4(), "%s Build & Run", ICON_MD_ROUTE);
    if (build_status_.visible) {
      DrawWorkflowCard(build_status_, ICON_MD_BUILD,
                       /*show_output_tail=*/build_log_view_.empty());
    }
    if (!build_log_view_.empty()) {
      ImGui::Spacing();
      ImGui::TextColored(gui::GetTextSecondaryVec4(), "%s %s", ICON_MD_TERMINAL,
                         tr("Build Output"));
      build_log_view_.Draw("project_build_output", 220.0f,
                           /*follow_tail=*/build_status_.state ==
                               ProjectWorkflowState::kRunning);
    }
    if (run_status_.visible) {
      DrawWorkflowCard(run_status_, ICON_MD_PLAY_ARROW);
    }
    ImGui::Spacing();
  }

  ImGui::Spacing();

  // Editable Code folder
  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Code Folder:"));
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 32);
  if (ImGui::InputText("##code_folder", code_buffer_.data(),
                       code_buffer_.size())) {
    project_->code_folder = code_buffer_.data();
    project_dirty_ = true;
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_FOLDER_OPEN "##browse_code")) {
    if (browse_folder_callback_) {
      browse_folder_callback_("code");
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Browse for code folder"));
  }

  // Editable Assets folder
  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Assets Folder:"));
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 32);
  if (ImGui::InputText("##assets_folder", assets_buffer_.data(),
                       assets_buffer_.size())) {
    project_->assets_folder = assets_buffer_.data();
    project_dirty_ = true;
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_FOLDER_OPEN "##browse_assets")) {
    if (browse_folder_callback_) {
      browse_folder_callback_("assets");
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Browse for assets folder"));
  }

  // Editable Build target
  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Build Target:"));
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  if (ImGui::InputText("##build_target", &build_buffer_)) {
    project_->build_target = build_buffer_;
    project_dirty_ = true;
  }

  // Build script
  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Build Script:"));
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  if (ImGui::InputText("##build_script", &script_buffer_)) {
    project_->build_script = script_buffer_;
    project_dirty_ = true;
  }

  const float em = std::max(ImGui::GetFontSize(), 1.0f);
  const auto& launcher_presets = GetEmulatorLauncherPresets();
  EmulatorLauncherPresetKind active_preset_kind =
      MatchEmulatorLauncherPreset(run_buffer_);
  if (custom_run_preset_selected_ && run_buffer_.empty()) {
    active_preset_kind = EmulatorLauncherPresetKind::kCustom;
  }
  const EmulatorLauncherPreset* active_preset = &launcher_presets.front();
  for (const auto& preset : launcher_presets) {
    if (preset.kind == active_preset_kind) {
      active_preset = &preset;
      break;
    }
  }

  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Emulator Preset:"));
  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, em * 22.0f));
  if (ImGui::BeginCombo("##emulator_preset", active_preset->label.c_str())) {
    for (const auto& preset : launcher_presets) {
      const bool selected = (preset.kind == active_preset_kind);
      if (ImGui::Selectable(preset.label.c_str(), selected)) {
        if (preset.kind == EmulatorLauncherPresetKind::kCustom) {
          custom_run_preset_selected_ = true;
        } else {
          custom_run_preset_selected_ = false;
          run_buffer_ = ApplyEmulatorLauncherPreset(preset.kind, run_buffer_);
          if (project_->run_script != run_buffer_) {
            project_->run_script = run_buffer_;
            project_dirty_ = true;
          }
        }
      }
      if (ImGui::IsItemHovered() && !preset.description.empty()) {
        ImGui::SetTooltip("%s", preset.description.c_str());
      }
      if (selected) {
        ImGui::SetItemDefaultFocus();
      }
    }
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        tr("Select a portable launcher preset or choose Custom Command. "
           "Available variables: $YAZE_PROJECT_OUTPUT, $YAZE_PROJECT_ROM, "
           "$YAZE_PROJECT_DIR, $YAZE_PROJECT_CODE_FOLDER, $YAZE_Z3ED_BIN."));
  }

  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Run Command:"));
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  if (ImGui::InputText("##run_script", &run_buffer_)) {
    project_->run_script = run_buffer_;
    project_dirty_ = true;
    custom_run_preset_selected_ = (MatchEmulatorLauncherPreset(run_buffer_) ==
                                   EmulatorLauncherPresetKind::kCustom);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        tr("Optional launcher command run from the project root after a "
           "successful build. Leave empty to reload the built-in emulator.\n"
           "Env vars: $YAZE_PROJECT_OUTPUT, $YAZE_PROJECT_ROM, "
           "$YAZE_PROJECT_DIR, $YAZE_PROJECT_CODE_FOLDER, $YAZE_Z3ED_BIN."));
  }
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextDisabled(
      "%s",
      tr("Env: $YAZE_PROJECT_OUTPUT, $YAZE_PROJECT_ROM, $YAZE_PROJECT_DIR, "
         "$YAZE_PROJECT_CODE_FOLDER, $YAZE_Z3ED_BIN"));
  ImGui::PopTextWrapPos();
}

}  // namespace editor
}  // namespace yaze
