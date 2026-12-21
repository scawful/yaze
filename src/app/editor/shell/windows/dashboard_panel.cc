#include "app/editor/shell/windows/dashboard_panel.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cfloat>
#include <filesystem>
#include <sstream>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/system/editor_manager_interfaces.h"
#include "app/gui/core/color.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/platform_keys.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/file_util.h"
#include "yaze_config.h"

namespace yaze {
namespace editor {

namespace {

constexpr float kDashboardPreferredWidth = 760.0f;
constexpr int kDashboardMaxColumns = 4;
constexpr float kDashboardMinChipWidth = 148.0f;

float DensityFactor() {
  return std::max(0.1f,
                  gui::ThemeManager::Get().GetCurrentTheme().compact_factor);
}

bool OnLightGround() {
  const ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
  return (0.299f * bg.x + 0.587f * bg.y + 0.114f * bg.z) > 0.5f;
}

ImVec4 ScaleColor(ImVec4 color, float scale, float alpha) {
  if (!OnLightGround()) {
    color.x *= scale;
    color.y *= scale;
    color.z *= scale;
    color.w = alpha;
    return color;
  }
  const float toward_white = 1.0f - std::clamp(scale, 0.0f, 1.0f);
  color.x += (1.0f - color.x) * toward_white;
  color.y += (1.0f - color.y) * toward_white;
  color.z += (1.0f - color.z) * toward_white;
  color.w = alpha;
  return color;
}

ImVec4 WithAlpha(ImVec4 color, float alpha) {
  color.w = alpha;
  return color;
}

ImVec4 GetEditorAccentColor(EditorType type, const gui::Theme& theme) {
  switch (type) {
    case EditorType::kOverworld:
      return gui::ConvertColorToImVec4(theme.success);
    case EditorType::kDungeon:
      return gui::ConvertColorToImVec4(theme.secondary);
    case EditorType::kGraphics:
      return gui::ConvertColorToImVec4(theme.warning);
    case EditorType::kSprite:
      return gui::ConvertColorToImVec4(theme.info);
    case EditorType::kMessage:
      return gui::ConvertColorToImVec4(theme.primary);
    case EditorType::kMusic:
      return gui::ConvertColorToImVec4(theme.accent);
    case EditorType::kPalette:
      return gui::ConvertColorToImVec4(theme.error);
    case EditorType::kScreen:
      return gui::ConvertColorToImVec4(theme.info);
    case EditorType::kAssembly:
      return gui::ConvertColorToImVec4(theme.secondary);
    case EditorType::kHex:
      return gui::ConvertColorToImVec4(theme.success);
    case EditorType::kEmulator:
      return gui::ConvertColorToImVec4(theme.info);
    case EditorType::kAgent:
      return gui::ConvertColorToImVec4(theme.accent);
    case EditorType::kPlanning:
      return gui::ConvertColorToImVec4(theme.warning);
    case EditorType::kSettings:
    case EditorType::kUnknown:
    default:
      return gui::ConvertColorToImVec4(theme.text_primary);
  }
}

bool IsExperimentalEditor(EditorType type) {
  return type == EditorType::kMusic || type == EditorType::kScreen;
}

std::string MakeIdentityKey(const DashboardSnapshot& s) {
  return absl::StrCat(s.project_filepath, "|", s.rom_filepath, "|",
                      s.actual_rom_sha1, "|", s.rom_size_bytes);
}

ImVec4 WorkflowColor(ProjectWorkflowState state, const gui::Theme& theme) {
  switch (state) {
    case ProjectWorkflowState::kRunning:
      return gui::ConvertColorToImVec4(theme.info);
    case ProjectWorkflowState::kSuccess:
      return gui::ConvertColorToImVec4(theme.success);
    case ProjectWorkflowState::kFailure:
      return gui::ConvertColorToImVec4(theme.error);
    case ProjectWorkflowState::kIdle:
    default:
      return gui::ConvertColorToImVec4(theme.text_secondary);
  }
}

void DrawMutedSeparatorDot() {
  ImGui::SameLine(0.0f, 6.0f);
  gui::TextMutedUnformatted("·");
  ImGui::SameLine(0.0f, 6.0f);
}

void DrawWrappedTooltip(const char* text, const char* hint = nullptr) {
  const float wrap_w =
      std::min(360.0f, std::max(220.0f, ImGui::GetFontSize() * 22.0f));
  ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f),
                                      ImVec2(wrap_w + 20.0f, FLT_MAX));
  ImGui::BeginTooltip();
  if (text != nullptr && text[0] != '\0') {
    ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + wrap_w);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
  }
  if (hint != nullptr && hint[0] != '\0') {
    ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + wrap_w);
    gui::TextMutedUnformatted(hint);
    ImGui::PopTextWrapPos();
  }
  ImGui::EndTooltip();
}

struct AttentionAction {
  const char* label = nullptr;
  const char* tooltip = nullptr;
  bool dismiss = false;
  bool force_refresh = false;
  std::function<void()> callback;
};

AttentionAction BuildPrimaryAttentionAction(const DashboardSnapshot& s,
                                            const DashboardActions& actions) {
  AttentionAction action;
  if (s.has_external_rom_conflict) {
    if (actions.on_open_project_management) {
      action.label = "Review";
      action.tooltip = "Open Project panel to inspect or reload the ROM";
      action.dismiss = true;
      action.callback = actions.on_open_project_management;
    }
    return action;
  }
  if (s.has_pending_write_confirm) {
    if (actions.on_save) {
      action.label = "Review";
      action.tooltip = "Run Save to review the pending ROM write confirmation";
      action.callback = actions.on_save;
    }
    return action;
  }
  if (s.has_project && s.has_rom &&
      (s.rom_hash_mismatch || s.rom_identity_mismatch)) {
    if (actions.on_open_project_management) {
      action.label = "Review";
      action.tooltip =
          "Open Project panel to reload the expected ROM or check hash policy";
      action.dismiss = true;
      action.callback = actions.on_open_project_management;
    }
    return action;
  }
  if (s.has_project && !s.project_yaze_version.empty() &&
      !s.running_yaze_version.empty() &&
      s.project_yaze_version != s.running_yaze_version) {
    if (actions.on_save) {
      action.label = "Save Project";
      action.tooltip = "Save to update the project's recorded Yaze version";
      action.force_refresh = true;
      action.callback = actions.on_save;
    }
    return action;
  }
  if (s.has_unopted_expansions) {
    if (actions.on_open_project_management) {
      action.label = "Review Flags";
      action.tooltip =
          "Open Project panel -> Capability Profile to review or sync detected "
          "flags";
      action.dismiss = true;
      action.callback = actions.on_open_project_management;
    }
    return action;
  }
  if (!s.missing_files.empty()) {
    if (actions.on_edit_project_file) {
      action.label = "Edit .yaze";
      action.tooltip = "Open the project file to fix missing paths";
      action.dismiss = true;
      action.callback = actions.on_edit_project_file;
    } else if (actions.on_open_project_management) {
      action.label = "Project";
      action.tooltip = "Open Project panel to check configured file paths";
      action.dismiss = true;
      action.callback = actions.on_open_project_management;
    }
    return action;
  }
  if (s.editor_lock_configured && !s.editor_lock_held) {
    action.label = "Recheck";
    action.tooltip = "Re-check editor lock and project file status";
    action.force_refresh = true;
  }
  return action;
}

}  // namespace

DashboardPanel::DashboardPanel(IEditorSwitcher* editor_switcher)
    : editor_switcher_(editor_switcher),
      window_("Dashboard", ICON_MD_DASHBOARD) {
  window_.SetSaveSettings(false);

  const char* ctrl = gui::GetCtrlDisplayName();
  editors_ = {
      {"Overworld", ICON_MD_MAP,
       "Edit overworld maps, entrances, and properties",
       absl::StrFormat("%s+1", ctrl), EditorType::kOverworld},
      {"Dungeon", ICON_MD_CASTLE,
       "Design dungeon rooms, layouts, and mechanics",
       absl::StrFormat("%s+2", ctrl), EditorType::kDungeon},
      {"Graphics", ICON_MD_PALETTE, "Modify tiles, palettes, and graphics sets",
       absl::StrFormat("%s+3", ctrl), EditorType::kGraphics},
      {"Sprites", ICON_MD_EMOJI_EMOTIONS, "Edit sprite graphics and properties",
       absl::StrFormat("%s+4", ctrl), EditorType::kSprite},
      {"Messages", ICON_MD_CHAT_BUBBLE, "Edit dialogue, signs, and text",
       absl::StrFormat("%s+5", ctrl), EditorType::kMessage},
      {"Music", ICON_MD_MUSIC_NOTE, "Configure music and sound effects",
       absl::StrFormat("%s+6", ctrl), EditorType::kMusic},
      {"Palettes", ICON_MD_COLOR_LENS, "Edit color palettes and animations",
       absl::StrFormat("%s+7", ctrl), EditorType::kPalette},
      {"Screens", ICON_MD_TV, "Edit title screen and ending screens",
       absl::StrFormat("%s+8", ctrl), EditorType::kScreen},
      {"Assembly", ICON_MD_CODE, "Write and edit assembly code",
       absl::StrFormat("%s+9", ctrl), EditorType::kAssembly},
      {"Hex Editor", ICON_MD_DATA_ARRAY,
       "Direct ROM memory editing and comparison",
       absl::StrFormat("%s+0", ctrl), EditorType::kHex},
      {"Emulator", ICON_MD_VIDEOGAME_ASSET,
       "Test and debug your ROM in real-time",
       absl::StrFormat("%s+Shift+E", ctrl), EditorType::kEmulator},
      {"Planning", ICON_MD_ROUTE,
       "Plan goals, milestones, the play route and open decisions", "",
       EditorType::kPlanning, false, false},
  };

  LoadRecentEditors();
}

std::string DashboardPanel::FormatRomSize(size_t bytes) {
  if (bytes == 0) {
    return "0 B";
  }
  constexpr double kKiB = 1024.0;
  constexpr double kMiB = 1024.0 * 1024.0;
  if (static_cast<double>(bytes) >= kMiB) {
    return absl::StrFormat("%.2f MB", static_cast<double>(bytes) / kMiB);
  }
  if (static_cast<double>(bytes) >= kKiB) {
    return absl::StrFormat("%.0f KB", static_cast<double>(bytes) / kKiB);
  }
  return absl::StrFormat("%zu B", bytes);
}

std::string DashboardPanel::ShortHash(const std::string& hash, size_t len) {
  if (hash.empty()) {
    return "";
  }
  if (len == 0 || hash.size() <= len) {
    return hash;
  }
  return hash.substr(0, len);
}

std::string DashboardPanel::BasenameForDisplay(const std::string& path) {
  if (path.empty()) {
    return "";
  }
  const std::string name = std::filesystem::path(path).filename().string();
  return name.empty() ? path : name;
}

std::vector<std::string> DashboardPanel::BuildAttentionSummary(
    const DashboardSnapshot& s) {
  std::vector<std::string> items;
  if (s.has_external_rom_conflict) {
    items.push_back("ROM changed on disk while local edits are unsaved.");
  }
  if (s.has_pending_write_confirm) {
    items.push_back("A ROM write confirmation is waiting for review.");
  }
  if (s.has_project && s.has_rom &&
      (s.rom_hash_mismatch || s.rom_identity_mismatch)) {
    items.push_back(absl::StrFormat(
        "ROM hash mismatch (%s vs %s)", ShortHash(s.expected_hash).c_str(),
        ShortHash(s.actual_rom_sha1.empty() ? s.actual_rom_hash
                                            : s.actual_rom_sha1)
            .c_str()));
  }
  if (s.has_project && !s.project_yaze_version.empty() &&
      !s.running_yaze_version.empty() &&
      s.project_yaze_version != s.running_yaze_version) {
    items.push_back(absl::StrFormat("Project saved with Yaze %s (running %s).",
                                    s.project_yaze_version.c_str(),
                                    s.running_yaze_version.c_str()));
  }
  if (s.has_unopted_expansions) {
    items.push_back(
        "Detected ROM expansions are not opted into project feature_flags.");
  }
  if (!s.missing_files.empty()) {
    if (s.missing_files.size() == 1) {
      items.push_back(
          absl::StrCat("Missing project file: ", s.missing_files.front()));
    } else {
      items.push_back(absl::StrFormat("%zu missing project files (first: %s).",
                                      s.missing_files.size(),
                                      s.missing_files.front().c_str()));
    }
  }
  if (s.editor_lock_configured && !s.editor_lock_held) {
    items.push_back(absl::StrCat("Project editor lock not held: ",
                                 BasenameForDisplay(s.editor_lock_path)));
  }
  return items;
}

int DashboardPanel::CountAttentionItems(const DashboardSnapshot& snapshot) {
  return static_cast<int>(BuildAttentionSummary(snapshot).size());
}

int DashboardPanel::ComputeCompactColumnCount(float avail_width,
                                              float min_chip_width,
                                              float spacing, int max_columns,
                                              int item_count) {
  if (item_count <= 0) {
    return 1;
  }
  const int capped = std::max(1, std::min(max_columns, item_count));
  if (avail_width <= 0.0f || min_chip_width <= 0.0f) {
    return 1;
  }
  const int fit = std::max(1, static_cast<int>((avail_width + spacing) /
                                               (min_chip_width + spacing)));
  return std::clamp(fit, 1, capped);
}

void DashboardPanel::RefreshSnapshot(bool force_expensive) {
  if (snapshot_provider_) {
    DashboardSnapshot live = snapshot_provider_(false);
    const std::string key = MakeIdentityKey(live);
    const bool build_finished =
        last_build_state_ == ProjectWorkflowState::kRunning &&
        live.build_status.state != ProjectWorkflowState::kRunning;
    if (force_expensive || needs_expensive_refresh_ ||
        key != last_identity_key_ || build_finished) {
      snapshot_ = snapshot_provider_(true);
      last_identity_key_ = MakeIdentityKey(snapshot_);
      needs_expensive_refresh_ = false;
    } else {
      live.missing_files = snapshot_.missing_files;
      live.opted_in_tier = snapshot_.opted_in_tier;
      live.effective_tier = snapshot_.effective_tier;
      live.has_unopted_expansions = snapshot_.has_unopted_expansions;
      live.output_rom_path = snapshot_.output_rom_path;
      live.has_planning_file = snapshot_.has_planning_file;
      live.git_initialized = snapshot_.git_initialized;
      live.git_head_hash = snapshot_.git_head_hash;
      live.has_build_log = snapshot_.has_build_log || live.has_build_log;
      snapshot_ = std::move(live);
    }
    last_build_state_ = snapshot_.build_status.state;
    has_rom_ = snapshot_.has_rom;
    return;
  }

  Rom* rom = editor_switcher_ ? editor_switcher_->GetCurrentRom() : nullptr;
  has_rom_ = rom != nullptr && rom->is_loaded();
  snapshot_ = DashboardSnapshot{};
  snapshot_.has_rom = has_rom_;
  snapshot_.running_yaze_version = YAZE_VERSION_STRING;
  if (has_rom_) {
    snapshot_.rom_filepath = rom->filename();
    snapshot_.rom_filename = BasenameForDisplay(rom->filename());
    snapshot_.rom_title = rom->title();
    snapshot_.rom_size_bytes = rom->size();
    snapshot_.rom_dirty = rom->dirty();
  }
  needs_expensive_refresh_ = false;
}

void DashboardPanel::Dismiss() {
  if (editor_switcher_) {
    editor_switcher_->DismissEditorSelection();
  }
  show_ = false;
}

void DashboardPanel::CopyWithFeedback(const std::string& value,
                                      const char* label) {
  if (value.empty()) {
    return;
  }
  ImGui::SetClipboardText(value.c_str());
  if (actions_.on_copied) {
    actions_.on_copied(
        absl::StrFormat("%s copied to clipboard", label ? label : "Value"));
  }
}

void DashboardPanel::Draw() {
  if (!show_) {
    return;
  }

  ImGuiViewport* viewport = ImGui::GetMainViewport();
  const ImVec2 view_size = viewport->WorkSize;
  const float scale = std::max(ImGui::GetFontSize() / 16.0f, 0.8f);
  const float target_w = std::clamp(kDashboardPreferredWidth * scale,
                                    std::min(320.0f, view_size.x * 0.92f),
                                    std::max(320.0f, view_size.x * 0.92f));
  const float max_h = std::max(220.0f, view_size.y * 0.90f);

  ImGui::SetNextWindowViewport(viewport->ID);
  ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing,
                          ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSizeConstraints(ImVec2(target_w, 0.0f),
                                      ImVec2(target_w, max_h));

  const ImGuiWindowFlags flags =
      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking;

  gui::StyleVarGuard win_pad(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
  if (ImGui::Begin(ICON_MD_DASHBOARD " Dashboard", &show_, flags)) {
    if (ImGui::IsWindowAppearing()) {
      needs_expensive_refresh_ = true;
    }
    RefreshSnapshot(/*force_expensive=*/false);

    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
      Dismiss();
      ImGui::End();
      return;
    }

    DrawProjectHeader();
    ImGui::Spacing();
    DrawQuickActions();
    DrawAttentionBanner();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    DrawCompactEditors();

    if (snapshot_.has_project || snapshot_.has_rom) {
      ImGui::Spacing();
      ImGui::Separator();
      ImGui::Spacing();
      DrawProjectDetails();
    }
  }
  ImGui::End();
}

void DashboardPanel::DrawProjectHeader() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 accent = gui::ConvertColorToImVec4(theme.accent);
  const ImVec4 warn = gui::ConvertColorToImVec4(theme.warning);
  const ImGuiStyle& style = ImGui::GetStyle();
  const float row_right_x =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;

  const std::string heading =
      snapshot_.has_project && !snapshot_.project_name.empty()
          ? snapshot_.project_name
          : (snapshot_.has_rom && !snapshot_.rom_filename.empty()
                 ? snapshot_.rom_filename
                 : std::string("Dashboard"));

  {
    gui::TextRoleScope heading_font(gui::TextRole::kHeading);
    ImGui::TextColored(accent, "%s", heading.c_str());
  }
  if (snapshot_.has_project && !snapshot_.project_filepath.empty()) {
    if (ImGui::IsItemHovered()) {
      DrawWrappedTooltip(snapshot_.project_filepath.c_str(),
                         "Click to copy path");
    }
    if (ImGui::IsItemClicked()) {
      CopyWithFeedback(snapshot_.project_filepath, "Project path");
    }
  }

  // Right-aligned minimal status + icon actions
  const float icon_btn_w = ImGui::GetFrameHeight();
  const bool show_refresh = snapshot_.has_project;
  const bool show_settings = static_cast<bool>(actions_.on_open_settings);
  const bool dirty = snapshot_.project_dirty || snapshot_.rom_dirty;
  const char* dirty_text = dirty ? "Unsaved" : nullptr;
  float right_w = 0.0f;
  if (dirty_text != nullptr) {
    right_w += ImGui::CalcTextSize(dirty_text).x + style.ItemSpacing.x * 1.5f;
  }
  if (show_refresh) {
    right_w += icon_btn_w;
  }
  if (show_settings) {
    if (show_refresh) {
      right_w += style.ItemSpacing.x;
    }
    right_w += icon_btn_w;
  }

  ImGui::SameLine();
  const float target_x = row_right_x - right_w;
  if (target_x > ImGui::GetCursorScreenPos().x) {
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         (target_x - ImGui::GetCursorScreenPos().x));
  }

  if (dirty_text != nullptr) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(warn, "%s", dirty_text);
    if (show_refresh || show_settings) {
      ImGui::SameLine(0.0f, style.ItemSpacing.x * 1.5f);
    }
  }

  if (show_refresh) {
    if (gui::CenteredIconButton(ICON_MD_REFRESH "##dash_refresh", icon_btn_w)) {
      RefreshSnapshot(/*force_expensive=*/true);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Refresh project checks"));
    }
    if (show_settings) {
      ImGui::SameLine();
    }
  }

  if (show_settings) {
    if (gui::CenteredIconButton(ICON_MD_SETTINGS "##dash_settings",
                                icon_btn_w)) {
      Dismiss();
      actions_.on_open_settings();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Settings"));
    }
  }
}

void DashboardPanel::DrawQuickActions() {
  const bool dirty = snapshot_.project_dirty || snapshot_.rom_dirty;
  bool first = true;
  auto next = [&]() {
    if (!first) {
      ImGui::SameLine();
    }
    first = false;
  };

  if (snapshot_.has_project) {
    if (actions_.on_save) {
      next();
      const bool clicked = dirty ? gui::ColoredButton(ICON_MD_SAVE " Save",
                                                      gui::ButtonType::Info)
                                 : ImGui::Button(ICON_MD_SAVE " Save");
      if (clicked) {
        actions_.on_save();
        RefreshSnapshot(/*force_expensive=*/false);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(tr("Save project and ROM changes"));
      }
    }

    if (snapshot_.build_status.state == ProjectWorkflowState::kRunning &&
        actions_.on_cancel_build) {
      next();
      if (ImGui::Button(ICON_MD_CANCEL " Cancel")) {
        actions_.on_cancel_build();
      }
    } else if (actions_.on_build) {
      const bool has_build = !snapshot_.build_script.empty();
      next();
      gui::DisabledScope disabled(!has_build);
      if (ImGui::Button(ICON_MD_BUILD " Build") && has_build) {
        actions_.on_build();
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (has_build) {
          DrawWrappedTooltip(snapshot_.build_script.c_str(), "Build command");
        } else {
          DrawWrappedTooltip(tr("No build script configured"));
        }
      }
    }

    if (actions_.on_run) {
      const bool can_run = !snapshot_.run_script.empty() ||
                           !snapshot_.output_rom_path.empty() ||
                           snapshot_.has_rom;
      next();
      gui::DisabledScope disabled(!can_run);
      if (ImGui::Button(ICON_MD_PLAY_ARROW " Run") && can_run) {
        actions_.on_run();
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (snapshot_.run_script.empty()) {
          DrawWrappedTooltip(tr("Run in built-in emulator"));
        } else {
          DrawWrappedTooltip(snapshot_.run_script.c_str(), "Run command");
        }
      }
    }

    if (actions_.on_open_project_management) {
      next();
      if (ImGui::Button(ICON_MD_TUNE " Project")) {
        Dismiss();
        actions_.on_open_project_management();
        return;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            tr("Open Project panel (settings, capabilities, snapshots)"));
      }
    }

    if (actions_.on_open_proposals && snapshot_.proposal_inbox_available &&
        snapshot_.proposal_inbox_count > 0) {
      next();
      const std::string label = absl::StrFormat(ICON_MD_INBOX " Proposals (%d)",
                                                snapshot_.proposal_inbox_count);
      if (gui::ColoredButton(label.c_str(), gui::ButtonType::Warning)) {
        Dismiss();
        actions_.on_open_proposals();
        return;
      }
    }

    if (actions_.on_show_build_log &&
        (snapshot_.build_status.visible || snapshot_.has_build_log)) {
      next();
      const bool failed =
          snapshot_.build_status.state == ProjectWorkflowState::kFailure;
      const bool clicked =
          failed ? gui::ColoredButton(ICON_MD_TERMINAL " Build Log",
                                      gui::ButtonType::Error)
                 : ImGui::Button(ICON_MD_TERMINAL " Build Log");
      if (clicked) {
        Dismiss();
        actions_.on_show_build_log();
        return;
      }
    }
  } else if (actions_.on_open_project) {
    next();
    if (gui::ColoredButton(ICON_MD_FOLDER_OPEN " Open Project...",
                           gui::ButtonType::Info)) {
      Dismiss();
      actions_.on_open_project();
      return;
    }
  }
}

void DashboardPanel::DrawAttentionBanner() {
  const std::vector<std::string> items = BuildAttentionSummary(snapshot_);
  if (items.empty()) {
    return;
  }

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 warn = gui::ConvertColorToImVec4(theme.warning);
  const ImGuiStyle& style = ImGui::GetStyle();
  const AttentionAction action =
      BuildPrimaryAttentionAction(snapshot_, actions_);

  ImGui::Spacing();
  std::string line = absl::StrCat(ICON_MD_WARNING " ", items.front());
  if (items.size() > 1) {
    absl::StrAppendFormat(&line, "  (+%zu more)", items.size() - 1);
  }

  const float avail_x = ImGui::GetContentRegionAvail().x;
  const float btn_w = action.label != nullptr
                          ? ImGui::CalcTextSize(action.label).x +
                                style.FramePadding.x * 2.0f + 4.0f
                          : 0.0f;
  const auto draw_warning_text = [&]() {
    ImGui::AlignTextToFramePadding();
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(warn, "%s", line.c_str());
    if (ImGui::IsItemHovered() && items.size() > 1) {
      const float tip_wrap_w =
          std::min(360.0f, std::max(220.0f, ImGui::GetFontSize() * 22.0f));
      ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f),
                                          ImVec2(tip_wrap_w + 20.0f, FLT_MAX));
      ImGui::BeginTooltip();
      ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + tip_wrap_w);
      for (const auto& item : items) {
        ImGui::TextUnformatted(item.c_str());
      }
      ImGui::PopTextWrapPos();
      ImGui::EndTooltip();
    }
  };

  if (action.label == nullptr) {
    draw_warning_text();
    return;
  }

  (void)avail_x;
  if (ImGui::BeginTable(
          "DashboardAttentionRow", 2,
          ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoPadOuterX)) {
    ImGui::TableSetupColumn("Msg", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Act", ImGuiTableColumnFlags_WidthFixed, btn_w);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    draw_warning_text();
    ImGui::TableNextColumn();
    const std::string btn_id = absl::StrCat(action.label, "##dash_warn_fix");
    if (ImGui::Button(btn_id.c_str(), ImVec2(btn_w, 0.0f))) {
      if (action.dismiss) {
        Dismiss();
      }
      if (action.callback) {
        action.callback();
      }
      if (!action.dismiss) {
        RefreshSnapshot(action.force_refresh);
      }
    }
    if (action.tooltip != nullptr && ImGui::IsItemHovered()) {
      DrawWrappedTooltip(action.tooltip);
    }
    ImGui::EndTable();
  }
}

void DashboardPanel::DrawCompactEditors() {
  const ImGuiStyle& style = ImGui::GetStyle();
  const float avail_width = ImGui::GetContentRegionAvail().x;
  const float scale = std::max(ImGui::GetFontSize() / 16.0f, 0.75f);
  const float chip_height = ImGui::GetFrameHeight() + 2.0f * DensityFactor();
  const float spacing = std::max(5.0f, style.ItemSpacing.x * 0.75f);

  gui::TextMutedUnformatted(has_rom_ ? tr("Editors")
                                     : tr("Editors (load a ROM to enable)"));
  ImGui::Dummy(ImVec2(0.0f, 2.0f));

  const float min_chip_w = kDashboardMinChipWidth * scale;
  const int cols = ComputeCompactColumnCount(avail_width, min_chip_w, spacing,
                                             kDashboardMaxColumns,
                                             static_cast<int>(editors_.size()));

  const ImVec2 cell_padding(spacing * 0.5f, spacing * 0.35f);
  gui::StyleVarGuard cell_guard(ImGuiStyleVar_CellPadding, cell_padding);
  if (ImGui::BeginTable(
          "DashboardCompactEditors", cols,
          ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX)) {
    for (size_t i = 0; i < editors_.size(); ++i) {
      ImGui::TableNextColumn();
      const bool enabled = has_rom_ || !editors_[i].requires_rom;
      const bool is_recent = !recent_editors_.empty() &&
                             recent_editors_.front() == editors_[i].type;
      const float cell_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
      DrawEditorChip(editors_[i], static_cast<int>(i),
                     ImVec2(cell_w, chip_height), enabled, is_recent);
    }
    ImGui::EndTable();
  }
}

void DashboardPanel::DrawEditorChip(const EditorInfo& info, int index,
                                    const ImVec2& chip_size, bool enabled,
                                    bool is_recent) {
  gui::IdScope chip_scope(index);

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImGuiStyle& style = ImGui::GetStyle();
  const float alpha = enabled ? 1.0f : 0.40f;
  const ImVec4 base = GetEditorAccentColor(info.type, theme);
  ImVec4 text_primary = gui::ConvertColorToImVec4(theme.text_primary);
  ImVec4 text_secondary = gui::ConvertColorToImVec4(theme.text_secondary);
  text_primary.w *= enabled ? 1.0f : 0.55f;
  text_secondary.w *= enabled ? 1.0f : 0.50f;

  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const ImVec2 end(pos.x + chip_size.x, pos.y + chip_size.y);
  const float rounding = std::max(4.0f, style.FrameRounding);
  ImDrawList* dl = ImGui::GetWindowDrawList();

  const ImVec4 fill = ScaleColor(base, OnLightGround() ? 0.20f : 0.14f,
                                 (OnLightGround() ? 0.30f : 0.38f) * alpha);
  const ImVec4 border = is_recent ? WithAlpha(base, 0.85f * alpha)
                                  : ScaleColor(base, 0.45f, 0.45f * alpha);

  dl->AddRectFilled(pos, end, ImGui::GetColorU32(fill), rounding);
  dl->AddRect(pos, end, ImGui::GetColorU32(border), rounding,
              is_recent ? 1.5f : 1.0f);
  const float font_size = ImGui::GetFontSize();
  const float scale = std::max(font_size / 16.0f, 0.75f);
  const float bar_w = 3.0f * scale;
  dl->AddRectFilled(pos, ImVec2(pos.x + bar_w, end.y),
                    ImGui::GetColorU32(WithAlpha(base, 0.90f * alpha)),
                    rounding, ImDrawFlags_RoundLeft);

  ImVec4 btn_bg = ImGui::GetStyleColorVec4(ImGuiCol_Button);
  btn_bg.w = 0.0f;
  gui::StyleColorGuard btn_colors(
      {{ImGuiCol_Button, btn_bg},
       {ImGuiCol_ButtonHovered,
        ScaleColor(base, 0.42f, enabled ? 0.35f : 0.12f)},
       {ImGuiCol_ButtonActive,
        ScaleColor(base, 0.62f, enabled ? 0.50f : 0.18f)}});

  bool clicked = false;
  {
    gui::DisabledScope disabled(!enabled);
    clicked =
        ImGui::Button(absl::StrCat("##chip_", info.name).c_str(), chip_size);
  }
  const bool hovered =
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);

  ImFont* font = ImGui::GetFont();
  const float pad_x = bar_w + 7.0f * scale;
  const float center_y = pos.y + (chip_size.y - font_size) * 0.5f;

  const ImVec2 icon_sz =
      font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, info.icon.c_str());
  dl->AddText(font, font_size, ImVec2(pos.x + pad_x, center_y),
              ImGui::GetColorU32(WithAlpha(base, alpha)), info.icon.c_str());

  const char* hint =
      IsExperimentalEditor(info.type)
          ? "Exp"
          : (info.shortcut.empty() ? nullptr : info.shortcut.c_str());
  float hint_reserved = 0.0f;
  if (hint != nullptr &&
      (chip_size.x >= 145.0f * scale || IsExperimentalEditor(info.type))) {
    const float hint_font_size = font_size * 0.80f;
    const ImVec2 hint_sz =
        font->CalcTextSizeA(hint_font_size, FLT_MAX, 0.0f, hint);
    hint_reserved = hint_sz.x + 8.0f;
    const ImVec2 hint_pos(end.x - 7.0f - hint_sz.x,
                          pos.y + (chip_size.y - hint_font_size) * 0.5f);
    const ImVec4 hint_col =
        IsExperimentalEditor(info.type)
            ? WithAlpha(gui::ConvertColorToImVec4(theme.warning), alpha)
            : text_secondary;
    dl->AddText(font, hint_font_size, hint_pos, ImGui::GetColorU32(hint_col),
                hint);
  }

  const float name_x = pos.x + pad_x + icon_sz.x + 5.0f;
  const float name_max_x = end.x - 6.0f - hint_reserved;
  if (name_max_x > name_x) {
    const ImVec4 name_clip(name_x, pos.y, name_max_x, end.y);
    dl->AddText(font, font_size, ImVec2(name_x, center_y),
                ImGui::GetColorU32(text_primary), info.name.c_str(), nullptr,
                0.0f, &name_clip);
  }

  if (hovered) {
    ImGui::BeginTooltip();
    ImGui::TextColored(WithAlpha(base, alpha), "%s %s", info.icon.c_str(),
                       info.name.c_str());
    ImGui::TextUnformatted(enabled ? info.description.c_str()
                                   : tr("Load a ROM to open this editor."));
    if (IsExperimentalEditor(info.type)) {
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning), "%s",
                         tr("Experimental"));
    }
    if (enabled && !info.shortcut.empty()) {
      gui::TextMuted("%s", info.shortcut.c_str());
    }
    ImGui::EndTooltip();
  }

  if (clicked && enabled && editor_switcher_) {
    MarkRecentlyUsed(info.type);
    editor_switcher_->SwitchToEditor(info.type);
    Dismiss();
  }
}

void DashboardPanel::DrawProjectDetails() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 success = gui::ConvertColorToImVec4(theme.success);
  const ImVec4 err = gui::ConvertColorToImVec4(theme.error);
  const float em = std::max(ImGui::GetFontSize(), 1.0f);

  if (!ImGui::BeginTable(
          "DashboardSummary", 2,
          ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoHostExtendX)) {
    return;
  }
  ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, em * 3.8f);
  ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

  // Row 1: ROM
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  gui::TextMutedUnformatted("ROM");
  ImGui::TableNextColumn();

  const std::string rom_label =
      snapshot_.has_rom ? snapshot_.rom_filename
                        : BasenameForDisplay(snapshot_.rom_filepath);
  if (!rom_label.empty()) {
    gui::IdScope rom_scope("summary_rom");
    if (ImGui::Selectable(rom_label.c_str(), false, ImGuiSelectableFlags_None,
                          ImGui::CalcTextSize(rom_label.c_str()))) {
      CopyWithFeedback(snapshot_.rom_filepath, "ROM path");
    }
    if (ImGui::IsItemHovered() && !snapshot_.rom_filepath.empty()) {
      DrawWrappedTooltip(snapshot_.rom_filepath.c_str(), "Click to copy");
    }
  } else {
    gui::TextMutedUnformatted("Not loaded");
  }

  if (snapshot_.has_rom && snapshot_.rom_size_bytes > 0) {
    DrawMutedSeparatorDot();
    gui::ScopedTabularFont tabular;
    gui::TextMuted("%s", FormatRomSize(snapshot_.rom_size_bytes).c_str());
  }

  if (snapshot_.has_project) {
    DrawMutedSeparatorDot();
    gui::TextMuted(
        "%s", project::RomWritePolicyToString(snapshot_.write_policy).c_str());

    const std::string loaded_hash = snapshot_.actual_rom_sha1.empty()
                                        ? snapshot_.actual_rom_hash
                                        : snapshot_.actual_rom_sha1;
    if (snapshot_.has_rom && !snapshot_.expected_hash.empty()) {
      DrawMutedSeparatorDot();
      gui::ScopedTabularFont tabular;
      if (snapshot_.rom_hash_mismatch || snapshot_.rom_identity_mismatch) {
        ImGui::TextColored(err, ICON_MD_ERROR " Mismatch");
        if (ImGui::IsItemHovered()) {
          DrawWrappedTooltip(absl::StrFormat("Loaded:   %s\nExpected: %s",
                                             loaded_hash.c_str(),
                                             snapshot_.expected_hash.c_str())
                                 .c_str());
        }
      } else {
        ImGui::TextColored(success, ICON_MD_CHECK_CIRCLE " %s",
                           ShortHash(snapshot_.expected_hash, 8).c_str());
        if (ImGui::IsItemHovered()) {
          DrawWrappedTooltip(snapshot_.expected_hash.c_str(), "Click to copy");
        }
        if (ImGui::IsItemClicked()) {
          CopyWithFeedback(snapshot_.expected_hash, "Expected hash");
        }
      }
    }
  }

  // Row 2: Build target / live status / git HEAD
  if (snapshot_.has_project) {
    const std::string target_label =
        snapshot_.build_target.empty()
            ? BasenameForDisplay(snapshot_.output_rom_path)
            : BasenameForDisplay(snapshot_.build_target);
    const bool show_build_state = snapshot_.build_status.visible;
    const bool show_git =
        snapshot_.git_initialized && !snapshot_.git_head_hash.empty();
    if (!target_label.empty() || show_build_state || show_git) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      gui::TextMutedUnformatted("Build");
      ImGui::TableNextColumn();

      bool has_item = false;
      if (!target_label.empty()) {
        gui::IdScope target_scope("summary_target");
        const std::string target_full = snapshot_.output_rom_path.empty()
                                            ? snapshot_.build_target
                                            : snapshot_.output_rom_path;
        if (ImGui::Selectable(target_label.c_str(), false,
                              ImGuiSelectableFlags_None,
                              ImGui::CalcTextSize(target_label.c_str()))) {
          CopyWithFeedback(target_full, "Build target");
        }
        if (ImGui::IsItemHovered() && !target_full.empty()) {
          DrawWrappedTooltip(target_full.c_str(), "Click to copy");
        }
        has_item = true;
      }

      if (show_build_state) {
        if (has_item) {
          DrawMutedSeparatorDot();
        }
        const std::string status_text =
            snapshot_.build_status.summary.empty()
                ? ProjectWorkflowStateName(snapshot_.build_status.state)
                : snapshot_.build_status.summary;
        ImGui::TextColored(WorkflowColor(snapshot_.build_status.state, theme),
                           "%s", status_text.c_str());
        if (ImGui::IsItemHovered() && !snapshot_.build_status.detail.empty()) {
          DrawWrappedTooltip(snapshot_.build_status.detail.c_str());
        }
        has_item = true;
      }

      if (show_git) {
        if (has_item) {
          DrawMutedSeparatorDot();
        }
        gui::ScopedTabularFont tabular;
        const std::string short_head = ShortHash(snapshot_.git_head_hash, 7);
        gui::TextMuted("git %s", short_head.c_str());
        if (ImGui::IsItemHovered()) {
          DrawWrappedTooltip(snapshot_.git_head_hash.c_str(), "Click to copy");
        }
        if (ImGui::IsItemClicked()) {
          CopyWithFeedback(snapshot_.git_head_hash, "Git commit");
        }
      }
    }
  }

  ImGui::EndTable();
}

void DashboardPanel::MarkRecentlyUsed(EditorType type) {
  auto it = std::find(recent_editors_.begin(), recent_editors_.end(), type);
  if (it != recent_editors_.end()) {
    recent_editors_.erase(it);
  }
  recent_editors_.insert(recent_editors_.begin(), type);
  if (recent_editors_.size() > kMaxRecentEditors) {
    recent_editors_.resize(kMaxRecentEditors);
  }
  SaveRecentEditors();
}

std::vector<EditorType> DashboardPanel::ParseRecentEditors(
    const std::string& data, size_t max_entries) {
  std::vector<EditorType> parsed;
  std::istringstream ss(data);
  std::string line;
  while (std::getline(ss, line) && parsed.size() < max_entries) {
    int type_int = 0;
    try {
      type_int = std::stoi(line);
    } catch (const std::exception&) {
      continue;
    }
    if (type_int <= static_cast<int>(EditorType::kUnknown) ||
        type_int > static_cast<int>(kLastEditorType)) {
      continue;
    }
    const auto type = static_cast<EditorType>(type_int);
    if (std::find(parsed.begin(), parsed.end(), type) != parsed.end()) {
      continue;
    }
    parsed.push_back(type);
  }
  return parsed;
}

void DashboardPanel::LoadRecentEditors() {
  recent_editors_ = ParseRecentEditors(
      util::LoadFileFromConfigDir("recent_editors.txt"), kMaxRecentEditors);
}

void DashboardPanel::SaveRecentEditors() {
  try {
    std::ostringstream ss;
    for (EditorType type : recent_editors_) {
      ss << static_cast<int>(type) << "\n";
    }
    util::SaveFile("recent_editors.txt", ss.str());
  } catch (...) {
    // Ignore save errors
  }
}

void DashboardPanel::ClearRecentEditors() {
  recent_editors_.clear();
  SaveRecentEditors();
}

}  // namespace editor
}  // namespace yaze
