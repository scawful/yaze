#include "app/editor/shell/windows/project_management_panel.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <filesystem>
#include <sstream>
#include <thread>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/session/project_build_workflow.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/platform/sdl_compat.h"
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

std::string BuildCapabilitySignature(const project::YazeProject* project,
                                     const Rom* rom) {
  if (project == nullptr) {
    return {};
  }
  const auto& f = project->feature_flags;
  std::string sig = absl::StrFormat(
      "%s|%s|%s|%s|%s|%s|%s|%s|%s|%s|%s|%d|%zu|%zu|%d%d%d%d%d%d%d%d%d%d",
      project->filepath, project->rom_filename, project->build_target,
      project->output_folder, project->hack_manifest_file, project->code_folder,
      project->graphics_sheets.source_spec, project->custom_objects_folder,
      project->dungeon_tile_patterns, project->custom_collision_json,
      project->overworld_flight_paths, project->hack_manifest.loaded() ? 1 : 0,
      project->custom_object_files.size(),
      rom != nullptr ? rom->size() : static_cast<size_t>(0),
      f.overworld.kLoadCustomOverworld ? 1 : 0,
      f.overworld.kEnableSpecialWorldExpansion ? 1 : 0,
      f.kEnableExpandedGraphicsSheets ? 1 : 0,
      f.kEnableExpandedEntrances ? 1 : 0, f.kEnableExpandedTransports ? 1 : 0,
      f.kEnableCompiledWallKits ? 1 : 0, f.kEnableCustomObjects ? 1 : 0,
      f.kEnableObject32PrisonSlots ? 1 : 0, f.dungeon.kSaveCollision ? 1 : 0,
      f.dungeon.kSaveWaterFillZones ? 1 : 0);
  if (rom != nullptr) {
    sig += "|";
    sig += rom->filename();
  }
  return sig;
}

std::string FormatStagedBuildBadge(const core::LocalUpdateStatus& status) {
  std::string badge;
  if (!status.version.empty()) {
    badge = "v" + status.version;
  }
  if (status.build_number > 0) {
    if (!badge.empty()) {
      badge += " ";
    }
    absl::StrAppendFormat(&badge, "(build #%d)", status.build_number);
  }
  if (!status.staged_label.empty()) {
    const std::string short_label =
        status.staged_label.size() > 12 &&
                status.staged_label.find('-') == std::string::npos
            ? status.staged_label.substr(0, 9)
            : status.staged_label;
    if (!badge.empty()) {
      badge += " · ";
    }
    badge += short_label;
  }
  if (badge.empty()) {
    badge = status.channel.empty() ? "staged build" : status.channel;
  }
  return badge;
}

void SameLineIfFits(const char* next_text) {
  const float needed = ImGui::CalcTextSize(next_text).x;
  ImGui::SameLine();
  if (ImGui::GetContentRegionAvail().x < needed) {
    ImGui::NewLine();
  }
}

}  // namespace

void ProjectManagementPanel::SetProject(project::YazeProject* project,
                                        bool dirty) {
  project_ = project;
  project_dirty_ = dirty;
  history_cache_.clear();
  history_dirty_ = true;
  InvalidateCapabilityReport();
  ReloadProjectBuffers();
}

void ProjectManagementPanel::SetRom(Rom* rom) {
  if (rom_ != rom) {
    rom_ = rom;
    InvalidateCapabilityReport();
  }
}

void ProjectManagementPanel::NotifyFeatureFlagsChanged() {
  if (feature_flags_changed_callback_) {
    feature_flags_changed_callback_();
  }
}

const project::ProjectCapabilityReport&
ProjectManagementPanel::EnsureCapabilityReport() {
  const std::string signature = BuildCapabilitySignature(project_, rom_);
  if (capability_report_dirty_ || !capability_report_.has_value() ||
      capability_report_project_ != project_ ||
      capability_report_rom_ != rom_ ||
      capability_report_signature_ != signature) {
    capability_report_ =
        project_ != nullptr
            ? project::InspectProjectCapabilities(*project_, rom_)
            : project::ProjectCapabilityReport{};
    capability_report_project_ = project_;
    capability_report_rom_ = rom_;
    capability_report_signature_ = signature;
    capability_report_dirty_ = false;
  }
  return *capability_report_;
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
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextDisabled(tr("No project loaded"));
      ImGui::Spacing();
      ImGui::TextWrapped(
          tr("Open a .yaze project file or create a new project to access "
             "project management features."));
    }
    ImGui::Separator();
    DrawSoftwareUpdateSection();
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
  ImGui::Separator();
  DrawSoftwareUpdateSection();
}

void ProjectManagementPanel::DrawProjectOverview() {
  // Section header
  gui::ColoredTextF(gui::GetPrimaryVec4(), "%s Project",
                    ICON_MD_FOLDER_SPECIAL);
  ImGui::Spacing();

  const float em = std::max(ImGui::GetFontSize(), 1.0f);
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Project Format:"));
    const char* fmt_str =
        project_->format == project::ProjectFormat::kYazeNative ? ".yaze"
                                                                : ".zsproj";
    SameLineIfFits(fmt_str);
    ImGui::Text("%s", fmt_str);

    ImGui::TextColored(gui::GetTextSecondaryVec4(),
                       tr("Project YAZE Version:"));
    const std::string& project_version = project_->metadata.yaze_version;
    if (project_version.empty()) {
      const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
      SameLineIfFits(tr("Unknown"));
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning),
                         tr("Unknown"));
    } else if (project_version != YAZE_VERSION_STRING) {
      const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
      SameLineIfFits(project_version.c_str());
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning), "%s",
                         project_version.c_str());
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(tr("Project saved with v%s; running v%s"),
                          project_version.c_str(), YAZE_VERSION_STRING);
      }
    } else {
      SameLineIfFits(project_version.c_str());
      ImGui::Text("%s", project_version.c_str());
    }

    ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Running YAZE:"));
    SameLineIfFits(YAZE_VERSION_STRING);
    ImGui::Text("%s", YAZE_VERSION_STRING);
  }

  // Project file path (read-only, click to copy)
  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Path:"));
  ImGui::SameLine();
  if (ImGui::GetContentRegionAvail().x < em * 6.0f) {
    ImGui::NewLine();
  }
  const bool has_project_path = !project_->filepath.empty();
  {
    gui::DisabledScope disabled(!has_project_path);
    const std::string project_path_label =
        has_project_path ? project_->filepath + "##project_path"
                         : std::string("(no project file)##project_path");
    if (ImGui::Selectable(
            project_path_label.c_str(), false, ImGuiSelectableFlags_None,
            ImVec2(std::max(1.0f, ImGui::GetContentRegionAvail().x), 0)) &&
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
  const float desc_height =
      std::max(ImGui::GetTextLineHeightWithSpacing() * 3.0f,
               ImGui::GetFontSize() * 3.8f);
  if (ImGui::InputTextMultiline("##description", description_buffer_.data(),
                                description_buffer_.size(),
                                ImVec2(0, desc_height))) {
    project_->metadata.description = description_buffer_.data();
    project_dirty_ = true;
  }

  ImGui::Spacing();
}

void ProjectManagementPanel::DrawCapabilityProfile() {
  if (!project_) {
    return;
  }

  const float em = std::max(ImGui::GetFontSize(), 1.0f);
  const auto& style = ImGui::GetStyle();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const float avail_x = ImGui::GetContentRegionAvail().x;
  const project::ProjectCapabilityReport report = EnsureCapabilityReport();

  gui::ColoredTextF(gui::GetPrimaryVec4(), "%s Capability Profile",
                    ICON_MD_TUNE);
  ImGui::Spacing();

  const auto current_tier =
      project::InferCapabilityTier(project_->feature_flags);
  const char* current_tier_name = project::CapabilityTierName(current_tier);
  const char* effective_tier_name =
      project::CapabilityTierName(report.effective_tier);
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Opted-In Tier:"));
    SameLineIfFits(current_tier_name);
    ImGui::Text("%s", current_tier_name);

    if (report.effective_tier != current_tier) {
      ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Detected Profile:"));
      SameLineIfFits(effective_tier_name);
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning), "%s",
                         effective_tier_name);
    } else {
      ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Detected Profile:"));
      SameLineIfFits(effective_tier_name);
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.success), "%s",
                         effective_tier_name);
    }
    if (!report.output_rom_path.empty()) {
      const std::string output_name =
          std::filesystem::path(report.output_rom_path).filename().string();
      ImGui::TextColored(gui::GetTextSecondaryVec4(),
                         tr("Output ROM Probed: %s"), output_name.c_str());
    }
  }

  const float pad_x = style.FramePadding.x * 2.0f;
  const float min_tier_btn_w =
      std::max({ImGui::CalcTextSize("Vanilla").x,
                ImGui::CalcTextSize("ZScream").x,
                ImGui::CalcTextSize("Yaze Expanded (Experimental)").x}) +
      pad_x + em * 0.5f;
  const bool three_col_tiers =
      avail_x >= (3.0f * min_tier_btn_w + 2.0f * style.ItemSpacing.x);
  const float btn_w =
      three_col_tiers ? std::max(min_tier_btn_w,
                                 (avail_x - 2.0f * style.ItemSpacing.x) / 3.0f)
                      : avail_x;

  if (ImGui::Button("Vanilla##tier_vanilla", ImVec2(btn_w, 0))) {
    project::ApplyCapabilityTier(project::ProjectCapabilityTier::kVanilla,
                                 &project_->feature_flags);
    project_dirty_ = true;
    InvalidateCapabilityReport();
    NotifyFeatureFlagsChanged();
  }
  gui::AutoRegisterLastItem("button", "Vanilla");
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Standard vanilla ALTTP editing (no custom ASM flags)");
  }
  if (three_col_tiers) {
    ImGui::SameLine();
  }
  if (ImGui::Button("ZScream##tier_zscream", ImVec2(btn_w, 0))) {
    project::ApplyCapabilityTier(
        project::ProjectCapabilityTier::kZScreamCompatible,
        &project_->feature_flags);
    project_dirty_ = true;
    InvalidateCapabilityReport();
    NotifyFeatureFlagsChanged();
  }
  gui::AutoRegisterLastItem("button", "ZScream");
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "ZSCustomOverworld v3 compatible overworld and save flags");
  }
  if (three_col_tiers) {
    ImGui::SameLine();
  }
  if (ImGui::Button("Yaze Expanded (Experimental)##tier_expanded",
                    ImVec2(btn_w, 0))) {
    project::ApplyCapabilityTier(project::ProjectCapabilityTier::kYazeExpanded,
                                 &project_->feature_flags);
    project_dirty_ = true;
    InvalidateCapabilityReport();
    NotifyFeatureFlagsChanged();
  }
  gui::AutoRegisterLastItem("button", "Yaze Expanded");
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Enable all modular Yaze Expanded features (standard 296 rooms kept)");
  }

  if (report.HasUnoptedDetectedExpansions()) {
    ImGui::Spacing();
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextColored(
          gui::ConvertColorToImVec4(theme.warning), "%s",
          tr("Detected project/output ROM expansions are turned off in project "
             "flags."));
    }
    if (ImGui::Button(ICON_MD_SYNC " Sync Detected Flags##sync_detected_caps",
                      ImVec2(avail_x, 0))) {
      const int updated = project::SyncFeatureFlagsToDetectedCapabilities(
          report, &project_->feature_flags);
      if (updated > 0) {
        project_dirty_ = true;
        InvalidateCapabilityReport();
        NotifyFeatureFlagsChanged();
        if (toast_manager_) {
          toast_manager_->Show(
              absl::StrFormat("Enabled %d detected capability flag(s)",
                              updated),
              ToastType::kSuccess);
        }
      }
    }
    gui::AutoRegisterLastItem("button", "Sync Detected Flags");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Turn on every modular flag whose expansion was detected in the "
          "project files, active ROM, or configured output ROM.");
    }
  }

  ImGui::Spacing();
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("Modular Expansion Opt-Ins:");
  }

  auto& flags = project_->feature_flags;
  auto flag_checkbox = [&](const char* label, bool* value, const char* tooltip,
                           const project::DetectedCapabilityStatus& status) {
    const std::string checkbox_id = absl::StrFormat("##cap_%s", label);
    bool toggled = ImGui::Checkbox(checkbox_id.c_str(), value);
    bool hovered = ImGui::IsItemHovered();
    ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
    ImGui::TextWrapped("%s", label);
    if (ImGui::IsItemClicked()) {
      *value = !*value;
      toggled = true;
    }
    hovered = hovered || ImGui::IsItemHovered();
    if (toggled) {
      project_dirty_ = true;
      InvalidateCapabilityReport();
      NotifyFeatureFlagsChanged();
    }
    if (tooltip && hovered) {
      ImGui::SetTooltip("%s", tooltip);
    }

    ImGui::Indent(em * 1.4f);
    {
      gui::TextWrapScope wrap_scope(0.0f);
      switch (status.state()) {
        case project::CapabilityState::kActive:
          ImGui::TextColored(gui::ConvertColorToImVec4(theme.success), "%s %s",
                             tr("[Active]"),
                             status.evidence.empty() ? tr("Detected")
                                                     : status.evidence.c_str());
          break;
        case project::CapabilityState::kDetectedInProjectOrOutputRom:
          ImGui::TextColored(
              gui::ConvertColorToImVec4(theme.warning), "%s %s",
              tr("[Detected in project/output ROM - flag off]"),
              status.evidence.empty() ? "" : status.evidence.c_str());
          break;
        case project::CapabilityState::kOptedInOnly:
          ImGui::TextColored(gui::ConvertColorToImVec4(theme.info), "%s",
                             tr("[Opted in (no artifact detected)]"));
          break;
        case project::CapabilityState::kNotDetected:
        default:
          ImGui::TextDisabled("%s", tr("[Not detected]"));
          break;
      }
    }
    ImGui::Unindent(em * 1.4f);
  };

  flag_checkbox(
      "ZScream / ZSCustomOverworld (v3)", &flags.overworld.kLoadCustomOverworld,
      "Enable resized areas, custom palettes, and ZSCustomOverworld headers.",
      report.custom_overworld);
  flag_checkbox(
      "Expanded Overworld (192 areas $00-$BF)",
      &flags.overworld.kEnableSpecialWorldExpansion,
      "Enable the expanded special-world area range ($A0-$BF) alongside "
      "standard areas.",
      report.special_world_expansion);
  if (ImGui::Checkbox("Page Tile16 (Experimental)",
                      &project_->experimental_page_tile16)) {
    project_dirty_ = true;
  }
  gui::AutoRegisterLastItem("checkbox", "Page Tile16 (Experimental)");
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s", tr("For revision 5 ROMs only. Save the project and reopen it. "
                 "The ROM must match the project path and expected hash."));
  }
  flag_checkbox("Expanded Graphics Sheets (4bpp / >$DE)",
                &flags.kEnableExpandedGraphicsSheets,
                "Opt into expanded graphics sheet tables beyond legacy 223 "
                "sheets and project 4bpp asset catalogs.",
                report.expanded_graphics_sheets);
  flag_checkbox("Expanded Entrances", &flags.kEnableExpandedEntrances,
                "Opt into expanded overworld/dungeon entrance tables.",
                report.expanded_entrances);
  flag_checkbox("Expanded Transports / Flight Locations",
                &flags.kEnableExpandedTransports,
                "Opt into expanded bird/flute transport & whirlpool tables.",
                report.expanded_transports);
  flag_checkbox("Compiled Wall-Kit Profiles", &flags.kEnableCompiledWallKits,
                "Opt into compiled dungeon wall-kit profiles (WKPM/WSR1) and "
                "style manifests.",
                report.compiled_wall_kits);
  flag_checkbox("Custom Dungeon Objects", &flags.kEnableCustomObjects,
                "Enable custom dungeon object authoring and object-tile "
                "panels.",
                report.custom_objects);
  flag_checkbox("Custom Dungeon Collision", &flags.dungeon.kSaveCollision,
                "Save custom per-room dungeon collision overlays.",
                report.dungeon_collision);
  flag_checkbox("Dungeon Water Fill Zones", &flags.dungeon.kSaveWaterFillZones,
                "Save per-room dungeon water fill zone tables.",
                report.water_fill_zones);

  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled(
        "Dungeon rooms remain the standard 296-room table ($000-$127).");
  }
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
                            ImGuiTableFlags_SizingStretchProp |
                            ImGuiTableFlags_NoHostExtendX)) {
    const float em = std::max(ImGui::GetFontSize(), 1.0f);
    const auto& style = ImGui::GetStyle();
    float max_label_w = ImGui::CalcTextSize("Location").x;
    for (const auto& entry : locations) {
      max_label_w = std::max(max_label_w, ImGui::CalcTextSize(entry.first).x);
    }
    const float location_col_w = std::max(
        em * 5.5f, max_label_w + style.CellPadding.x * 2.0f + em * 0.5f);
    ImGui::TableSetupColumn("Location", ImGuiTableColumnFlags_WidthFixed,
                            location_col_w);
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
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Title:"));
    SameLineIfFits(rom_->title().c_str());
    ImGui::Text("%s", rom_->title().c_str());

    const std::string size_str = absl::StrFormat(
        "%.2f %s", static_cast<float>(rom_->size()) / (1024 * 1024), tr("MB"));
    ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Size:"));
    SameLineIfFits(size_str.c_str());
    ImGui::Text("%s", size_str.c_str());

    if (rom_->dirty()) {
      const auto& theme2 = gui::ThemeManager::Get().GetCurrentTheme();
      ImGui::TextColored(gui::ConvertColorToImVec4(theme2.warning),
                         tr("%s Unsaved changes"), ICON_MD_WARNING);
    }
  }

  ImGui::Spacing();

  // Action buttons
  const auto& style = ImGui::GetStyle();
  const float avail_x = ImGui::GetContentRegionAvail().x;
  const float min_half_w =
      std::max(ImGui::CalcTextSize(ICON_MD_SWAP_HORIZ " Swap ROM").x,
               ImGui::CalcTextSize(ICON_MD_REFRESH " Reload").x) +
      style.FramePadding.x * 2.0f;
  const bool side_by_side =
      (avail_x - style.ItemSpacing.x) * 0.5f >= min_half_w;
  const float button_width =
      side_by_side ? (avail_x - style.ItemSpacing.x) * 0.5f : avail_x;

  if (ImGui::Button(ICON_MD_SWAP_HORIZ " Swap ROM", ImVec2(button_width, 0))) {
    if (swap_rom_callback_) {
      swap_rom_callback_();
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Replace the ROM file for this project"));
  }

  if (side_by_side) {
    ImGui::SameLine();
  }

  if (ImGui::Button(ICON_MD_REFRESH " Reload", ImVec2(button_width, 0))) {
    if (reload_rom_callback_) {
      reload_rom_callback_();
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Reload ROM from disk"));
  }

  if (auto_reload_getter_ && auto_reload_setter_) {
    ImGui::Spacing();
    bool auto_reload = auto_reload_getter_();
    if (ImGui::Checkbox(tr("Auto-reload when clean"), &auto_reload)) {
      auto_reload_setter_(auto_reload);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          tr("Automatically reload the ROM from disk when updated externally "
             "and no unsaved edits exist. Unsaved edits always trigger a "
             "conflict banner instead."));
    }
  }

  ImGui::Spacing();
}

void ProjectManagementPanel::DrawVersionControl() {
  gui::ColoredTextF(gui::GetPrimaryVec4(), "%s Version Control",
                    ICON_MD_HISTORY);
  ImGui::Spacing();

  if (!version_manager_) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("%s", tr("Version manager not available"));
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
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning),
                         tr("%s Project has unsaved changes"), ICON_MD_EDIT);
    }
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
      const float log_em = std::max(ImGui::GetFontSize(), 1.0f);
      ImGui::Spacing();
      ImGui::TextColored(gui::GetTextSecondaryVec4(), "%s %s", ICON_MD_TERMINAL,
                         tr("Build Output"));
      build_log_view_.Draw("project_build_output",
                           std::max(140.0f, log_em * 13.75f),
                           /*follow_tail=*/build_status_.state ==
                               ProjectWorkflowState::kRunning);
    }
    if (run_status_.visible) {
      DrawWorkflowCard(run_status_, ICON_MD_PLAY_ARROW);
    }
    ImGui::Spacing();
  }

  ImGui::Spacing();

  const float em = std::max(ImGui::GetFontSize(), 1.0f);
  const auto& style = ImGui::GetStyle();
  const float browse_reserved = ImGui::CalcTextSize(ICON_MD_FOLDER_OPEN).x +
                                style.FramePadding.x * 2.0f +
                                style.ItemSpacing.x;
  const float folder_input_w =
      std::max(em * 4.0f, ImGui::GetContentRegionAvail().x - browse_reserved);

  // Editable Code folder
  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Code Folder:"));
  ImGui::SetNextItemWidth(folder_input_w);
  if (ImGui::InputText("##code_folder", code_buffer_.data(),
                       code_buffer_.size())) {
    project_->code_folder = code_buffer_.data();
    project_dirty_ = true;
    InvalidateCapabilityReport();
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
  ImGui::SetNextItemWidth(folder_input_w);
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
    InvalidateCapabilityReport();
  }

  // Build script
  ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Build Script:"));
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  if (ImGui::InputText("##build_script", &script_buffer_)) {
    project_->build_script = script_buffer_;
    project_dirty_ = true;
  }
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
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled(
        "%s",
        tr("Env: $YAZE_PROJECT_OUTPUT, $YAZE_PROJECT_ROM, $YAZE_PROJECT_DIR, "
           "$YAZE_PROJECT_CODE_FOLDER, $YAZE_Z3ED_BIN"));
  }
}

bool ProjectManagementPanel::HasUnsavedEdits() const {
  if (project_dirty_) {
    return true;
  }
  if (rom_ != nullptr && rom_->dirty()) {
    return true;
  }
  if (has_unsaved_edits_callback_ && has_unsaved_edits_callback_()) {
    return true;
  }
  return false;
}

bool ProjectManagementPanel::CanSaveBeforeUpdate() const {
  return static_cast<bool>(update_save_before_relaunch_callback_) ||
         static_cast<bool>(save_project_callback_);
}

void ProjectManagementPanel::RefreshUpdateStatus(bool show_toast) {
  const std::filesystem::path target_dir =
      update_channel_dir_override_.empty()
          ? core::ResolveActiveLocalUpdateChannelDir()
          : update_channel_dir_override_;
  update_status_ =
      core::CheckLocalUpdateChannel(target_dir, running_sha256_override_);
  update_status_checked_ = true;

  if (!show_toast) {
    return;
  }

  if (!update_status_->ok()) {
    update_action_is_error_ = true;
    update_action_message_ = std::string(update_status_->status().message());
    if (toast_manager_) {
      toast_manager_->Show(
          absl::StrFormat("Update check: %s", update_action_message_),
          ToastType::kWarning);
    }
    return;
  }

  const auto& status = **update_status_;
  update_action_is_error_ = false;
  if (status.update_available) {
    update_action_message_ =
        absl::StrFormat("Update available: %s", FormatStagedBuildBadge(status));
    if (toast_manager_) {
      toast_manager_->Show(update_action_message_, ToastType::kInfo);
    }
  } else {
    update_action_message_ = absl::StrFormat("Yaze is up to date (%s)",
                                             FormatStagedBuildBadge(status));
    if (toast_manager_) {
      toast_manager_->Show(update_action_message_, ToastType::kSuccess);
    }
  }
}

void ProjectManagementPanel::RequestInstallAndRelaunch() {
  RefreshUpdateStatus(/*show_toast=*/false);
  if (!update_status_.has_value() || !update_status_->ok()) {
    update_action_is_error_ = true;
    update_action_message_ =
        update_status_.has_value()
            ? std::string(update_status_->status().message())
            : std::string("Update status unavailable");
    if (toast_manager_) {
      toast_manager_->Show(update_action_message_, ToastType::kWarning);
    }
    return;
  }
  if (!(*update_status_)->update_available) {
    update_action_is_error_ = false;
    update_action_message_ = "Yaze is already on the latest staged build.";
    if (toast_manager_) {
      toast_manager_->Show(update_action_message_, ToastType::kInfo);
    }
    return;
  }
  if (HasUnsavedEdits()) {
    pending_update_action_ = PendingUpdateAction::kInstallAndRelaunch;
    update_action_is_error_ = true;
    update_action_message_ =
        "Unsaved edits exist. Save or discard changes before updating Yaze.";
    if (toast_manager_) {
      toast_manager_->Show(update_action_message_, ToastType::kWarning);
    }
    return;
  }
  ExecuteInstallAndRelaunch();
}

void ProjectManagementPanel::RequestRollbackToPrevious() {
  RefreshUpdateStatus(/*show_toast=*/false);
  if (!update_status_.has_value() || !update_status_->ok() ||
      !(*update_status_)->has_previous_release) {
    pending_update_action_ = PendingUpdateAction::kNone;
    update_action_is_error_ = true;
    update_action_message_ = "No previous release available to roll back to.";
    if (toast_manager_) {
      toast_manager_->Show(update_action_message_, ToastType::kWarning);
    }
    return;
  }
  pending_update_action_ = PendingUpdateAction::kRollbackToPrevious;
  if (HasUnsavedEdits()) {
    update_action_is_error_ = true;
    update_action_message_ =
        "Unsaved edits exist. Save or discard changes before rolling back "
        "Yaze.";
    if (toast_manager_) {
      toast_manager_->Show(update_action_message_, ToastType::kWarning);
    }
  } else {
    update_action_is_error_ = false;
    update_action_message_.clear();
  }
}

void ProjectManagementPanel::ConfirmPendingUpdateAction(bool save_first) {
  if (pending_update_action_ == PendingUpdateAction::kNone) {
    return;
  }
  if (save_first) {
    absl::Status save_status;
    if (update_save_before_relaunch_callback_) {
      save_status = update_save_before_relaunch_callback_();
    } else if (save_project_callback_) {
      save_status = SaveProjectEdits();
    } else {
      save_status = absl::FailedPreconditionError(
          "Save callback unavailable; save changes manually before "
          "proceeding.");
    }
    if (!save_status.ok()) {
      update_action_is_error_ = true;
      update_action_message_ = std::string(save_status.message());
      if (toast_manager_) {
        toast_manager_->Show(update_action_message_, ToastType::kError);
      }
      return;
    }
  }
  if (HasUnsavedEdits()) {
    update_action_is_error_ = true;
    update_action_message_ =
        "Unsaved edits still remain. Save or discard all changes before "
        "proceeding.";
    if (toast_manager_) {
      toast_manager_->Show(update_action_message_, ToastType::kWarning);
    }
    return;
  }

  const PendingUpdateAction action = pending_update_action_;
  pending_update_action_ = PendingUpdateAction::kNone;
  if (action == PendingUpdateAction::kInstallAndRelaunch) {
    ExecuteInstallAndRelaunch();
  } else if (action == PendingUpdateAction::kRollbackToPrevious) {
    ExecuteRollbackToPrevious();
  }
}

void ProjectManagementPanel::ExecuteInstallAndRelaunch() {
  pending_update_action_ = PendingUpdateAction::kNone;
  if (HasUnsavedEdits()) {
    update_action_is_error_ = true;
    update_action_message_ =
        "Unsaved edits exist. Save or discard changes before updating Yaze.";
    if (toast_manager_) {
      toast_manager_->Show(update_action_message_, ToastType::kWarning);
    }
    return;
  }
  if (!update_status_.has_value() || !update_status_->ok()) {
    update_action_is_error_ = true;
    update_action_message_ = "Staged update unavailable.";
    return;
  }

  const core::LocalUpdateStatus& status = **update_status_;
  absl::Status relaunch_status;
  if (update_relaunch_callback_) {
    relaunch_status = update_relaunch_callback_(status, /*is_rollback=*/false);
  } else {
    relaunch_status = core::RelaunchLocalUpdateChannelApp(
        status.app_path, project_ ? project_->filepath : std::string{});
  }
  if (!relaunch_status.ok()) {
    update_action_is_error_ = true;
    update_action_message_ = std::string(relaunch_status.message());
    if (toast_manager_) {
      toast_manager_->Show(update_action_message_, ToastType::kWarning);
    }
  } else {
    update_action_is_error_ = false;
    update_action_message_ = "Update relaunch initiated.";
    if (toast_manager_) {
      toast_manager_->Show(update_action_message_, ToastType::kSuccess);
    }
  }
}

void ProjectManagementPanel::ExecuteRollbackToPrevious() {
  pending_update_action_ = PendingUpdateAction::kNone;
  if (HasUnsavedEdits()) {
    update_action_is_error_ = true;
    update_action_message_ =
        "Unsaved edits exist. Save or discard changes before rolling back "
        "Yaze.";
    if (toast_manager_) {
      toast_manager_->Show(update_action_message_, ToastType::kWarning);
    }
    return;
  }

  const std::filesystem::path target_dir =
      update_channel_dir_override_.empty()
          ? core::ResolveActiveLocalUpdateChannelDir()
          : update_channel_dir_override_;
  auto rolled_or =
      core::RollbackLocalUpdateChannel(target_dir, running_sha256_override_);
  if (!rolled_or.ok()) {
    update_action_is_error_ = true;
    update_action_message_ = std::string(rolled_or.status().message());
    if (toast_manager_) {
      toast_manager_->Show(update_action_message_, ToastType::kError);
    }
    return;
  }

  update_status_ = *rolled_or;
  update_status_checked_ = true;
  if (update_relaunch_callback_) {
    const absl::Status relaunch_status =
        update_relaunch_callback_(*rolled_or, /*is_rollback=*/true);
    if (!relaunch_status.ok()) {
      update_action_is_error_ = true;
      update_action_message_ =
          absl::StrFormat("Rolled back channel, but relaunch failed: %s",
                          relaunch_status.message());
      if (toast_manager_) {
        toast_manager_->Show(update_action_message_, ToastType::kWarning);
      }
      return;
    }
  }

  update_action_is_error_ = false;
  update_action_message_ =
      absl::StrFormat("Rolled back to %s.", FormatStagedBuildBadge(*rolled_or));
  if (toast_manager_) {
    toast_manager_->Show(update_action_message_, ToastType::kSuccess);
  }
}

void ProjectManagementPanel::DrawSoftwareUpdateSection() {
  if (scroll_to_update_section_) {
    ImGui::SetScrollHereY(0.0f);
    scroll_to_update_section_ = false;
  }

  if (!update_status_checked_) {
    RefreshUpdateStatus(/*show_toast=*/false);
  }

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const auto& style = ImGui::GetStyle();
  const float em = std::max(ImGui::GetFontSize(), 1.0f);
  const float avail_x = std::max(1.0f, ImGui::GetContentRegionAvail().x);

  gui::ColoredTextF(gui::GetPrimaryVec4(), "%s Software Update & Channel",
                    ICON_MD_SYSTEM_UPDATE);
  ImGui::Spacing();

  const util::BuildIdentity running =
      running_build_identity_override_.has_value()
          ? *running_build_identity_override_
          : util::ResolveBuildIdentity();
  std::string current_ver = running.version.empty()
                                ? std::string(YAZE_VERSION_STRING)
                                : running.version;
  if (!running.build_number.empty()) {
    absl::StrAppendFormat(&current_ver, " (build #%s)", running.build_number);
  }
  if (!running.git_sha.empty() && running.git_sha != "unknown") {
    absl::StrAppendFormat(&current_ver, " · g%s", running.git_sha);
  }
  const std::string current_channel =
      running.channel.empty() ? std::string("dev") : running.channel;

  const bool status_ok = update_status_.has_value() && update_status_->ok();
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Current Version:"));
    SameLineIfFits(current_ver.c_str());
    ImGui::Text("%s", current_ver.c_str());

    ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Channel:"));
    SameLineIfFits(current_channel.c_str());
    ImGui::Text("%s", current_channel.c_str());

    if (!status_ok) {
      const std::string err =
          update_status_.has_value()
              ? std::string(update_status_->status().message())
              : std::string("Not checked");
      ImGui::TextColored(gui::GetTextSecondaryVec4(), tr("Staged Status:"));
      SameLineIfFits(err.c_str());
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning), "%s",
                         err.c_str());
    } else {
      const core::LocalUpdateStatus& st = **update_status_;
      const std::string badge = FormatStagedBuildBadge(st);
      if (st.update_available) {
        ImGui::TextColored(gui::ConvertColorToImVec4(theme.info), "%s %s: %s",
                           ICON_MD_NEW_RELEASES, tr("Update available"),
                           badge.c_str());
      } else {
        ImGui::TextColored(gui::ConvertColorToImVec4(theme.success),
                           "%s %s (%s)", ICON_MD_CHECK_CIRCLE, tr("Up to date"),
                           badge.c_str());
      }
      if (st.has_previous_release) {
        std::string prev_desc = st.previous_label;
        if (st.previous_build_number > 0) {
          prev_desc = absl::StrFormat(
              "build #%d (%s)", st.previous_build_number, st.previous_label);
        }
        ImGui::TextColored(gui::GetTextSecondaryVec4(),
                           tr("Previous Release:"));
        SameLineIfFits(prev_desc.c_str());
        ImGui::Text("%s", prev_desc.c_str());
      }
    }
  }

  if (status_ok && !(*update_status_)->changes_summary.empty()) {
    ImGui::Spacing();
    const ImGuiTreeNodeFlags notes_flags = (*update_status_)->update_available
                                               ? ImGuiTreeNodeFlags_DefaultOpen
                                               : 0;
    if (ImGui::CollapsingHeader(ICON_MD_NOTES " Release Notes##update_notes",
                                notes_flags)) {
      const float notes_h = std::clamp(
          ImGui::GetTextLineHeightWithSpacing() * 7.0f, 96.0f, 180.0f);
      if (ImGui::BeginChild("##update_release_notes", ImVec2(avail_x, notes_h),
                            ImGuiChildFlags_Borders)) {
        gui::TextWrapScope wrap_scope(0.0f);
        std::istringstream iss((*update_status_)->changes_summary);
        std::string line;
        while (std::getline(iss, line)) {
          if (line.empty()) {
            continue;
          }
          if (absl::StartsWith(line, "## ")) {
            gui::ColoredText(line.substr(3).c_str(), gui::GetPrimaryVec4());
          } else if (absl::StartsWith(line, "#")) {
            ImGui::TextDisabled("%s", line.c_str());
          } else {
            ImGui::TextWrapped("%s", line.c_str());
          }
        }
      }
      ImGui::EndChild();
    }
  }

  ImGui::Spacing();

  const float pad_x = style.FramePadding.x * 2.0f;
  const float min_pair_w =
      std::max(
          ImGui::CalcTextSize(ICON_MD_REFRESH " Check Now").x,
          ImGui::CalcTextSize(ICON_MD_SYSTEM_UPDATE_ALT " Install & Relaunch")
              .x) +
      pad_x + em * 0.25f;
  const bool pair_side_by_side =
      (avail_x - style.ItemSpacing.x) * 0.5f >= min_pair_w;
  const float pair_btn_w =
      pair_side_by_side ? (avail_x - style.ItemSpacing.x) * 0.5f : avail_x;

  if (ImGui::Button(ICON_MD_REFRESH " Check Now##update_check_now",
                    ImVec2(pair_btn_w, 0))) {
    RefreshUpdateStatus(/*show_toast=*/true);
  }
  gui::AutoRegisterLastItem("button", "Check Now");
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Check the active update channel for a newer build"));
  }

  if (pair_side_by_side) {
    ImGui::SameLine();
  }

  const bool can_install = status_ok && (*update_status_)->update_available;
  {
    gui::DisabledScope disabled(!can_install);
    if (ImGui::Button(ICON_MD_SYSTEM_UPDATE_ALT
                      " Install & Relaunch##update_install",
                      ImVec2(pair_btn_w, 0))) {
      RequestInstallAndRelaunch();
    }
    gui::AutoRegisterLastItem("button", "Install & Relaunch");
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        "%s", can_install ? tr("Install the staged build and relaunch Yaze")
                          : tr("No newer staged build is available"));
  }

  const bool can_rollback =
      status_ok && (*update_status_)->has_previous_release;
  {
    gui::DisabledScope disabled(!can_rollback);
    if (ImGui::Button(ICON_MD_RESTORE " Rollback to Previous##update_rollback",
                      ImVec2(avail_x, 0))) {
      RequestRollbackToPrevious();
    }
    gui::AutoRegisterLastItem("button", "Rollback to Previous");
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", can_rollback
                                ? tr("Swap current channel symlink back to the "
                                     "previous release and relaunch")
                                : tr("No previous release is available in this "
                                     "channel"));
  }

  if (pending_update_action_ != PendingUpdateAction::kNone) {
    ImGui::Spacing();
    const bool has_unsaved = HasUnsavedEdits();
    {
      gui::TextWrapScope wrap_scope(0.0f);
      if (has_unsaved) {
        ImGui::TextColored(
            gui::ConvertColorToImVec4(theme.warning), "%s %s", ICON_MD_WARNING,
            tr("Unsaved edits exist. Save or discard changes before "
               "continuing."));
      } else if (pending_update_action_ ==
                 PendingUpdateAction::kRollbackToPrevious) {
        ImGui::TextColored(
            gui::ConvertColorToImVec4(theme.warning), "%s %s", ICON_MD_RESTORE,
            tr("Roll back channel to the previous release and relaunch?"));
      } else {
        ImGui::TextColored(gui::ConvertColorToImVec4(theme.info), "%s %s",
                           ICON_MD_SYSTEM_UPDATE_ALT,
                           tr("Install the staged update and relaunch Yaze?"));
      }
    }

    const char* primary_label =
        has_unsaved ? ICON_MD_SAVE " Save & Continue##update_save_continue"
                    : (pending_update_action_ ==
                               PendingUpdateAction::kRollbackToPrevious
                           ? ICON_MD_RESTORE
                           " Confirm Rollback##update_confirm_rollback"
                           : ICON_MD_SYSTEM_UPDATE_ALT
                           " Confirm Update##update_confirm_install");
    const char* primary_reg_label =
        has_unsaved ? "Save & Continue"
                    : (pending_update_action_ ==
                               PendingUpdateAction::kRollbackToPrevious
                           ? "Confirm Rollback"
                           : "Confirm Update");
    const bool show_primary = !has_unsaved || CanSaveBeforeUpdate();

    const float confirm_min_w = std::max(ImGui::CalcTextSize(primary_label).x,
                                         ImGui::CalcTextSize("Cancel").x) +
                                pad_x + em * 0.25f;
    const bool confirm_side_by_side =
        show_primary && (avail_x - style.ItemSpacing.x) * 0.5f >= confirm_min_w;
    const float confirm_btn_w =
        confirm_side_by_side ? (avail_x - style.ItemSpacing.x) * 0.5f : avail_x;

    if (show_primary) {
      if (ImGui::Button(primary_label, ImVec2(confirm_btn_w, 0))) {
        ConfirmPendingUpdateAction(/*save_first=*/has_unsaved);
      }
      gui::AutoRegisterLastItem("button", primary_reg_label);
      if (confirm_side_by_side) {
        ImGui::SameLine();
      }
    }
    if (ImGui::Button("Cancel##update_confirm_cancel",
                      ImVec2(confirm_btn_w, 0))) {
      pending_update_action_ = PendingUpdateAction::kNone;
      update_action_message_.clear();
      update_action_is_error_ = false;
    }
    gui::AutoRegisterLastItem("button", "Cancel Update Action");
  }

  if (!update_action_message_.empty()) {
    ImGui::Spacing();
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(update_action_is_error_
                           ? gui::ConvertColorToImVec4(theme.warning)
                           : gui::GetTextSecondaryVec4(),
                       "%s", update_action_message_.c_str());
  }

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  const std::string base_version = running.version.empty()
                                       ? std::string(YAZE_VERSION_STRING)
                                       : running.version;
  DrawRemoteReleaseUpdateSection(base_version, current_channel);
}

void ProjectManagementPanel::StartRemoteReleaseCheck(
    const std::string& current_version) {
  if (!remote_update_state_) {
    remote_update_state_ = std::make_shared<RemoteUpdateCheckState>();
  }
  {
    std::lock_guard<std::mutex> lock(remote_update_state_->mutex);
    if (remote_update_state_->in_flight) {
      return;
    }
    remote_update_state_->in_flight = true;
  }
  auto state = remote_update_state_;
  const bool include_prereleases = remote_include_prereleases_;
  std::thread([state, current_version, include_prereleases]() {
    auto res = net::CheckRemoteRelease(current_version, include_prereleases);
    std::lock_guard<std::mutex> lock(state->mutex);
    state->result = std::move(res);
    state->in_flight = false;
  }).detach();
}

void ProjectManagementPanel::DrawRemoteReleaseUpdateSection(
    const std::string& current_version, const std::string& current_channel) {
  if (!remote_prerelease_default_initialized_) {
    remote_include_prereleases_ = (current_channel != "release");
    remote_prerelease_default_initialized_ = true;
  }

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const float avail_x = std::max(1.0f, ImGui::GetContentRegionAvail().x);

  gui::ColoredTextF(gui::GetPrimaryVec4(), "%s %s", ICON_MD_CLOUD_DOWNLOAD,
                    tr("Public Releases (GitHub)"));
  ImGui::Spacing();

  ImGui::Checkbox(tr("Include beta / prerelease builds"),
                  &remote_include_prereleases_);

  bool in_flight = false;
  std::optional<absl::StatusOr<net::RemoteReleaseInfo>> snapshot;
  if (remote_update_state_) {
    std::lock_guard<std::mutex> lock(remote_update_state_->mutex);
    in_flight = remote_update_state_->in_flight;
    snapshot = remote_update_state_->result;
  }

  {
    gui::DisabledScope disabled(in_flight);
    const char* btn_label =
        in_flight ? ICON_MD_HOURGLASS_TOP " Checking GitHub...##remote_check"
                  : ICON_MD_CLOUD_SYNC " Check GitHub Releases##remote_check";
    if (ImGui::Button(btn_label, ImVec2(avail_x, 0))) {
      StartRemoteReleaseCheck(current_version);
    }
    gui::AutoRegisterLastItem("button", "Check GitHub Releases");
  }

  if (!snapshot.has_value()) {
    return;
  }

  ImGui::Spacing();
  if (!snapshot->ok()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning), "%s %s",
                       ICON_MD_WARNING,
                       std::string(snapshot->status().message()).c_str());
    return;
  }

  const net::RemoteReleaseInfo& rel = **snapshot;
  {
    gui::TextWrapScope wrap_scope(0.0f);
    const char* kind = rel.is_prerelease ? " (prerelease)" : "";
    if (rel.update_available) {
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.info), "%s %s: %s%s",
                         ICON_MD_NEW_RELEASES, tr("Update available"),
                         rel.tag_name.c_str(), kind);
    } else {
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.success),
                         "%s %s (%s%s)", ICON_MD_CHECK_CIRCLE, tr("Up to date"),
                         rel.tag_name.c_str(), kind);
    }
  }

  const std::string download_url =
      !rel.platform_asset_url.empty() ? rel.platform_asset_url : rel.html_url;
  if (!download_url.empty()) {
    const std::string dl_label =
        !rel.platform_asset_name.empty()
            ? absl::StrFormat("%s Download %s##remote_dl", ICON_MD_DOWNLOAD,
                              rel.platform_asset_name)
            : std::string(ICON_MD_OPEN_IN_NEW " Open Release Page##remote_dl");
    if (ImGui::Button(dl_label.c_str(), ImVec2(avail_x, 0))) {
      (void)SDL_OpenURL(download_url.c_str());
    }
    gui::AutoRegisterLastItem("button", "Download Release");
    if (!rel.html_url.empty() && rel.html_url != download_url) {
      if (ImGui::Button(ICON_MD_OPEN_IN_NEW
                        " View Release Notes on GitHub##remote_page",
                        ImVec2(avail_x, 0))) {
        (void)SDL_OpenURL(rel.html_url.c_str());
      }
      gui::AutoRegisterLastItem("button", "View Release Notes");
    }
  }

  if (!rel.release_notes.empty()) {
    const ImGuiTreeNodeFlags flags =
        rel.update_available ? ImGuiTreeNodeFlags_DefaultOpen : 0;
    if (ImGui::CollapsingHeader(
            ICON_MD_NOTES " GitHub Release Notes##remote_notes", flags)) {
      const float notes_h = std::clamp(
          ImGui::GetTextLineHeightWithSpacing() * 7.0f, 96.0f, 180.0f);
      if (ImGui::BeginChild("##remote_release_notes", ImVec2(avail_x, notes_h),
                            ImGuiChildFlags_Borders)) {
        gui::TextWrapScope wrap_scope(0.0f);
        ImGui::TextWrapped("%s", rel.release_notes.c_str());
      }
      ImGui::EndChild();
    }
  }
}

}  // namespace editor
}  // namespace yaze
