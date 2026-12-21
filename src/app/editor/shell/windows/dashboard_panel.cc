#include "app/editor/shell/windows/dashboard_panel.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cfloat>
#include <filesystem>
#include <sstream>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/layout/chrome_layout_solver.h"
#include "app/editor/system/editor_manager_interfaces.h"
#include "app/gui/core/color.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/platform_keys.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "rom/rom.h"
#include "util/file_util.h"
#include "yaze_config.h"

namespace yaze {
namespace editor {

namespace {

constexpr int kDashboardMaxCompactColumns = 6;
constexpr float kDashboardChipMinWidth = 118.0f;
constexpr float kDashboardRecentChipMinWidth = 96.0f;
constexpr float kDashboardSplitMinWidth = 640.0f;

// The Display Density preset's multiplier (0.75 / 1.0 / 1.25). It reaches
// ImGui only through FramePadding/ItemSpacing, so anything sized from a flat
// pixel constant ignores the setting entirely.
float DensityFactor() {
  return std::max(0.1f,
                  gui::ThemeManager::Get().GetCurrentTheme().compact_factor);
}

bool OnLightGround() {
  const ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
  return (0.299f * bg.x + 0.587f * bg.y + 0.114f * bg.z) > 0.5f;
}

// Shifts `color` away from the text and toward the page so tinted chips and
// surfaces stay readable on both dark and light presets.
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

ImVec4 SurfaceBgColor(float alpha = 1.0f) {
  return WithAlpha(ImGui::GetStyleColorVec4(ImGuiCol_ChildBg), alpha);
}

ImVec4 SubtleBorderColor(float alpha = 0.55f) {
  return WithAlpha(ImGui::GetStyleColorVec4(ImGuiCol_Border), alpha);
}

void DrawCompactSectionTitle(const char* icon, const char* title) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  ImGui::TextColored(gui::ConvertColorToImVec4(theme.accent), "%s %s", icon,
                     title);
}

bool DrawInlineActionButton(const char* label, const char* tooltip,
                            bool enabled, bool emphasize = false,
                            bool first_in_row = false,
                            float row_right_screen_x = 0.0f) {
  const ImGuiStyle& style = ImGui::GetStyle();
  const float button_w =
      ImGui::CalcTextSize(label).x + style.FramePadding.x * 2.0f + 4.0f;
  if (!first_in_row && row_right_screen_x > 0.0f) {
    const float next_right =
        ImGui::GetItemRectMax().x + style.ItemSpacing.x + button_w;
    if (next_right <= row_right_screen_x) {
      ImGui::SameLine(0.0f, style.ItemSpacing.x);
    }
  }

  bool clicked = false;
  {
    gui::DisabledScope disabled(!enabled);
    if (emphasize && enabled) {
      clicked = gui::ColoredButton(label, gui::ButtonType::Info);
    } else {
      clicked = ImGui::Button(label);
    }
  }
  if (tooltip && tooltip[0] != '\0' &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tooltip);
  }
  return clicked && enabled;
}

bool BeginDashboardCard(const char* id, const ImVec2& size) {
  const ImGuiStyle& style = ImGui::GetStyle();
  const ImVec4 bg =
      OnLightGround()
          ? ScaleColor(ImGui::GetStyleColorVec4(ImGuiCol_FrameBg), 0.45f, 0.55f)
          : SurfaceBgColor(0.55f);
  gui::StyleColorGuard card_colors(
      {{ImGuiCol_ChildBg, bg}, {ImGuiCol_Border, SubtleBorderColor()}});
  gui::StyleVarGuard card_vars(
      {{ImGuiStyleVar_ChildRounding, std::max(4.0f, style.FrameRounding)},
       {ImGuiStyleVar_ChildBorderSize, 1.0f},
       {ImGuiStyleVar_WindowPadding,
        ImVec2(style.WindowPadding.x * 0.85f, style.WindowPadding.y * 0.7f)}});
  return ImGui::BeginChild(
      id, size, ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
      ImGuiWindowFlags_NoScrollbar);
}

void EndDashboardCard() {
  ImGui::EndChild();
}

void DrawKeyValueLabel(const char* label) {
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  gui::TextMutedUnformatted(label);
  ImGui::TableNextColumn();
}

void DrawTagPill(const char* text, const ImVec4& tint) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 pad(6.0f, 1.5f);
  const ImVec2 text_sz = ImGui::CalcTextSize(text);
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const ImVec2 end(pos.x + text_sz.x + pad.x * 2.0f,
                   pos.y + text_sz.y + pad.y * 2.0f);
  const float rounding = (end.y - pos.y) * 0.5f;
  dl->AddRectFilled(
      pos, end, ImGui::GetColorU32(ScaleColor(tint, 0.35f, 0.45f)), rounding);
  dl->AddRect(pos, end, ImGui::GetColorU32(WithAlpha(tint, 0.6f)), rounding);
  dl->AddText(ImVec2(pos.x + pad.x, pos.y + pad.y),
              ImGui::GetColorU32(ImGui::GetStyleColorVec4(ImGuiCol_Text)),
              text);
  ImGui::Dummy(ImVec2(end.x - pos.x, end.y - pos.y));
}

gui::ButtonType WritePolicyBadgeType(project::RomWritePolicy policy) {
  switch (policy) {
    case project::RomWritePolicy::kReadOnly:
    case project::RomWritePolicy::kBlock:
      return gui::ButtonType::Error;
    case project::RomWritePolicy::kWarn:
      return gui::ButtonType::Warning;
    case project::RomWritePolicy::kAllow:
    default:
      return gui::ButtonType::Success;
  }
}

gui::ButtonType WorkflowBadgeType(ProjectWorkflowState state) {
  switch (state) {
    case ProjectWorkflowState::kRunning:
      return gui::ButtonType::Info;
    case ProjectWorkflowState::kSuccess:
      return gui::ButtonType::Success;
    case ProjectWorkflowState::kFailure:
      return gui::ButtonType::Error;
    case ProjectWorkflowState::kIdle:
    default:
      return gui::ButtonType::Default;
  }
}

const char* WorkflowBadgeIcon(ProjectWorkflowState state) {
  switch (state) {
    case ProjectWorkflowState::kRunning:
      return ICON_MD_SYNC;
    case ProjectWorkflowState::kSuccess:
      return ICON_MD_CHECK_CIRCLE;
    case ProjectWorkflowState::kFailure:
      return ICON_MD_ERROR;
    case ProjectWorkflowState::kIdle:
    default:
      return ICON_MD_SCHEDULE;
  }
}

}  // namespace

DashboardPanel::DashboardPanel(IEditorSwitcher* editor_switcher)
    : editor_switcher_(editor_switcher),
      window_("Dashboard", ICON_MD_DASHBOARD) {
  window_.SetSaveSettings(false);
  window_.SetDefaultSize(920, 620);
  window_.SetPosition(gui::PanelWindow::Position::Center);

  // Use platform-aware shortcut strings (Cmd on macOS, Ctrl elsewhere)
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
        "Loaded ROM hash differs from expected_hash (%s vs %s).",
        ShortHash(s.expected_hash).c_str(),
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
      // Carry forward the cached filesystem/git/capability probe fields while
      // refreshing all cheap live session state every frame.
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

  // Fallback when no snapshot provider is wired (standalone/tests).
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
  if (!show_)
    return;

  ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImVec2 center = viewport->GetCenter();
  ImVec2 view_size = viewport->WorkSize;
  const ImVec2 desired_size(std::min(view_size.x * 0.9f, 940.0f),
                            std::min(view_size.y * 0.88f, 660.0f));
  const auto bounds = ChromeLayoutSolver::ConstrainModalSize(
      desired_size, ImVec2(320.0f, 300.0f), view_size, 0.95f);
  ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(bounds.initial_size, ImGuiCond_Appearing);
  ImGui::SetNextWindowSizeConstraints(bounds.min_size, bounds.max_size);

  if (window_.Begin(&show_)) {
    if (ImGui::IsWindowAppearing()) {
      needs_expensive_refresh_ = true;
    }
    RefreshSnapshot(/*force_expensive=*/false);

    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
      Dismiss();
      window_.End();
      return;
    }

    DrawProjectHeader();
    ImGui::Spacing();
    DrawQuickActions();
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    DrawAttentionBanner();
    DrawCompactEditors();
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    DrawProjectDetails();
  }
  window_.End();
}

void DashboardPanel::DrawProjectHeader() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 accent = gui::ConvertColorToImVec4(theme.accent);
  const ImVec4 text_secondary = gui::ConvertColorToImVec4(theme.text_secondary);
  const float em = std::max(ImGui::GetFontSize(), 1.0f);

  const float refresh_w = ImGui::GetFrameHeight();
  const float avail_x = ImGui::GetContentRegionAvail().x;
  const float row_right_screen_x = ImGui::GetCursorScreenPos().x + avail_x;
  const bool wide_header = avail_x >= em * 30.0f;

  // Title + right-aligned refresh button
  {
    const std::string heading =
        snapshot_.has_project && !snapshot_.project_name.empty()
            ? absl::StrCat(ICON_MD_FOLDER_SPECIAL " ", snapshot_.project_name)
            : (snapshot_.has_rom && !snapshot_.rom_filename.empty()
                   ? absl::StrCat(ICON_MD_MEMORY " ", snapshot_.rom_filename)
                   : std::string(ICON_MD_DASHBOARD " Dashboard"));
    gui::TextRoleScope heading_font(gui::TextRole::kHeading);
    ImGui::TextColored(accent, "%s", heading.c_str());
  }

  ImGui::SameLine();
  const float target_screen_x = row_right_screen_x - refresh_w;
  if (wide_header && target_screen_x > ImGui::GetCursorScreenPos().x) {
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         (target_screen_x - ImGui::GetCursorScreenPos().x));
  }
  if (ImGui::Button(ICON_MD_REFRESH "##dashboard_refresh",
                    ImVec2(refresh_w, ImGui::GetFrameHeight()))) {
    RefreshSnapshot(/*force_expensive=*/true);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        tr("Refresh missing files, capability profile, and git HEAD"));
  }

  // Inline metadata & badges line
  const bool any_dirty = snapshot_.project_dirty || snapshot_.rom_dirty;
  if (snapshot_.has_project) {
    std::string meta;
    if (!snapshot_.author.empty()) {
      absl::StrAppend(&meta, "by ", snapshot_.author);
    }
    if (!snapshot_.project_version.empty()) {
      if (!meta.empty())
        absl::StrAppend(&meta, "  ·  ");
      absl::StrAppend(&meta, "v", snapshot_.project_version);
    }
    if (!snapshot_.project_format.empty()) {
      if (!meta.empty())
        absl::StrAppend(&meta, "  ·  ");
      absl::StrAppend(&meta, snapshot_.project_format);
    }
    if (snapshot_.is_bundle && !snapshot_.bundle_name.empty()) {
      if (!meta.empty())
        absl::StrAppend(&meta, "  ·  ");
      absl::StrAppend(&meta, snapshot_.bundle_name);
    }
    if (!snapshot_.last_modified.empty()) {
      if (!meta.empty())
        absl::StrAppend(&meta, "  ·  ");
      absl::StrAppend(&meta, "saved ", snapshot_.last_modified);
    }
    if (!meta.empty()) {
      ImGui::TextColored(text_secondary, "%s", meta.c_str());
    }

    if (!snapshot_.description.empty()) {
      gui::TextWrapScope wrap_scope(0.0f);
      gui::TextMutedUnformatted(snapshot_.description.c_str());
    }

    if (!snapshot_.project_filepath.empty()) {
      gui::IdScope path_scope("proj_hdr_path");
      gui::StyleColorGuard path_color(ImGuiCol_Text, text_secondary);
      const std::string display =
          absl::StrCat(ICON_MD_DESCRIPTION " ", snapshot_.project_filepath);
      if (ImGui::Selectable(display.c_str(), false,
                            ImGuiSelectableFlags_None)) {
        CopyWithFeedback(snapshot_.project_filepath, "Project path");
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(tr("Click to copy project path"));
      }
    }
  } else if (snapshot_.has_rom) {
    ImGui::TextColored(
        text_secondary, "%s",
        tr("Raw ROM session (no .yaze project open). Open or create a project "
           "to track paths, policies, and builds."));
  } else {
    ImGui::TextColored(
        text_secondary, "%s",
        tr("Load a ROM or open a .yaze project to enable editors."));
  }

  ImGui::Spacing();

  // Status badge strip
  bool need_same_line = false;
  auto next_badge = [&]() {
    if (need_same_line) {
      ImGui::SameLine(0.0f, ImGui::GetStyle().ItemSpacing.x * 0.75f);
    }
    need_same_line = true;
  };

  if (snapshot_.has_project || snapshot_.has_rom) {
    next_badge();
    if (any_dirty) {
      const char* label =
          (snapshot_.project_dirty && snapshot_.rom_dirty)
              ? "Unsaved Project + ROM"
              : (snapshot_.rom_dirty ? "Unsaved ROM" : "Unsaved Project");
      gui::StatusBadge(label, gui::ButtonType::Warning, ICON_MD_EDIT);
    } else {
      gui::StatusBadge("Clean", gui::ButtonType::Success, ICON_MD_CHECK_CIRCLE);
    }
  }

  if (snapshot_.is_private_draft) {
    next_badge();
    gui::StatusBadge("Private Draft", gui::ButtonType::Info, ICON_MD_SHIELD);
  }

  if (snapshot_.has_project && snapshot_.is_oracle_compatible) {
    next_badge();
    gui::StatusBadge("Oracle", gui::ButtonType::Info, ICON_MD_AUTO_FIX_HIGH);
  }

  if (snapshot_.editor_lock_configured) {
    next_badge();
    if (snapshot_.editor_lock_held) {
      gui::StatusBadge("Lock Held", gui::ButtonType::Success, ICON_MD_LOCK);
    } else {
      gui::StatusBadge("Lock Missing", gui::ButtonType::Warning,
                       ICON_MD_LOCK_OPEN);
    }
    if (ImGui::IsItemHovered() && !snapshot_.editor_lock_path.empty()) {
      ImGui::SetTooltip("%s", snapshot_.editor_lock_path.c_str());
    }
  }

  if (snapshot_.proposal_inbox_available &&
      snapshot_.proposal_inbox_count >= 0) {
    next_badge();
    gui::ScopedTabularFont tabular;
    const std::string label =
        snapshot_.proposal_inbox_count == 1
            ? "1 Proposal"
            : absl::StrFormat("%d Proposals", snapshot_.proposal_inbox_count);
    gui::StatusBadge(label.c_str(),
                     snapshot_.proposal_inbox_count > 0
                         ? gui::ButtonType::Warning
                         : gui::ButtonType::Default,
                     ICON_MD_INBOX);
  }

  if (snapshot_.open_session_count > 1) {
    next_badge();
    gui::ScopedTabularFont tabular;
    const std::string label =
        absl::StrFormat("%d Sessions", snapshot_.open_session_count);
    gui::StatusBadge(label.c_str(), gui::ButtonType::Default, ICON_MD_LAYERS);
  }
}

void DashboardPanel::DrawQuickActions() {
  const float row_right_screen_x =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  bool first = true;
  auto step = [&]() {
    const bool f = first;
    first = false;
    return f;
  };

  const bool can_save = snapshot_.has_project || snapshot_.has_rom;
  if (snapshot_.has_project) {
    const bool dirty = snapshot_.project_dirty || snapshot_.rom_dirty;
    if (actions_.on_save &&
        DrawInlineActionButton(ICON_MD_SAVE " Save",
                               "Save project and ROM changes", can_save, dirty,
                               step(), row_right_screen_x)) {
      actions_.on_save();
      RefreshSnapshot(/*force_expensive=*/false);
    }

    if (snapshot_.build_status.state == ProjectWorkflowState::kRunning &&
        actions_.on_cancel_build) {
      if (DrawInlineActionButton(ICON_MD_CANCEL " Cancel Build",
                                 "Cancel the active project build", true, false,
                                 step(), row_right_screen_x)) {
        actions_.on_cancel_build();
      }
    } else if (actions_.on_build) {
      const bool has_build = !snapshot_.build_script.empty();
      if (DrawInlineActionButton(
              ICON_MD_BUILD " Build",
              has_build ? snapshot_.build_script.c_str()
                        : "Configure a build script in Project settings",
              has_build, false, step(), row_right_screen_x)) {
        actions_.on_build();
      }
    }

    if (actions_.on_run) {
      const bool can_run = !snapshot_.run_script.empty() ||
                           !snapshot_.output_rom_path.empty() ||
                           snapshot_.has_rom;
      if (DrawInlineActionButton(ICON_MD_PLAY_ARROW " Run",
                                 snapshot_.run_script.empty()
                                     ? "Run in built-in emulator"
                                     : snapshot_.run_script.c_str(),
                                 can_run, false, step(), row_right_screen_x)) {
        actions_.on_run();
      }
    }

    if (actions_.on_open_project_management) {
      if (DrawInlineActionButton(ICON_MD_TUNE " Project Panel",
                                 "Open Project Management in the right sidebar",
                                 true, false, step(), row_right_screen_x)) {
        Dismiss();
        actions_.on_open_project_management();
        return;
      }
    }

    if (actions_.on_edit_project_file) {
      if (DrawInlineActionButton(ICON_MD_EDIT_NOTE " Edit .yaze",
                                 "Open raw project file editor", true, false,
                                 step(), row_right_screen_x)) {
        Dismiss();
        actions_.on_edit_project_file();
        return;
      }
    }

    if (actions_.on_open_proposals && snapshot_.proposal_inbox_available) {
      const std::string label =
          snapshot_.proposal_inbox_count > 0
              ? absl::StrFormat(ICON_MD_INBOX " Proposals (%d)",
                                snapshot_.proposal_inbox_count)
              : std::string(ICON_MD_INBOX " Proposals");
      if (DrawInlineActionButton(label.c_str(), "Open Proposal Inbox", true,
                                 snapshot_.proposal_inbox_count > 0, step(),
                                 row_right_screen_x)) {
        Dismiss();
        actions_.on_open_proposals();
        return;
      }
    }

    if (actions_.on_show_build_log &&
        (snapshot_.has_build_log || snapshot_.build_status.visible)) {
      if (DrawInlineActionButton(
              ICON_MD_TERMINAL " Build Log",
              "Open workflow build output window", true,
              snapshot_.build_status.state == ProjectWorkflowState::kFailure,
              step(), row_right_screen_x)) {
        Dismiss();
        actions_.on_show_build_log();
        return;
      }
    }
  } else if (actions_.on_open_project) {
    if (DrawInlineActionButton(ICON_MD_FOLDER_OPEN " Open Project...",
                               "Open a .yaze project file", true, true, step(),
                               row_right_screen_x)) {
      Dismiss();
      actions_.on_open_project();
      return;
    }
  }

  if (actions_.on_open_settings) {
    if (DrawInlineActionButton(ICON_MD_SETTINGS " Settings",
                               "Open Yaze Settings", true, false, step(),
                               row_right_screen_x)) {
      Dismiss();
      actions_.on_open_settings();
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

  gui::StyleColorGuard colors(
      {{ImGuiCol_ChildBg,
        ScaleColor(warn, 0.25f, OnLightGround() ? 0.28f : 0.22f)},
       {ImGuiCol_Border, WithAlpha(warn, 0.65f)}});
  gui::StyleVarGuard vars(
      {{ImGuiStyleVar_ChildRounding, std::max(4.0f, style.FrameRounding)},
       {ImGuiStyleVar_ChildBorderSize, 1.0f},
       {ImGuiStyleVar_WindowPadding,
        ImVec2(style.WindowPadding.x * 0.8f, style.WindowPadding.y * 0.55f)}});
  if (ImGui::BeginChild("DashboardAttention", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                        ImGuiWindowFlags_NoScrollbar)) {
    ImGui::TextColored(warn, ICON_MD_WARNING " %d Attention %s",
                       static_cast<int>(items.size()),
                       items.size() == 1 ? "Item" : "Items");
    for (const auto& item : items) {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextUnformatted(absl::StrCat("  • ", item).c_str());
    }
  }
  ImGui::EndChild();
  ImGui::Spacing();
}

void DashboardPanel::DrawCompactEditors() {
  const ImGuiStyle& style = ImGui::GetStyle();
  const float avail_width = ImGui::GetContentRegionAvail().x;
  const float scale = std::max(ImGui::GetFontSize() / 16.0f, 0.75f);
  const float density = DensityFactor();
  const float chip_height = ImGui::GetFrameHeight() + 6.0f * density;
  const float spacing = std::max(4.0f, style.ItemSpacing.x * 0.75f);

  // Recent editor pills (compact single row)
  if (!recent_editors_.empty()) {
    const float row_right_screen_x =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    DrawCompactSectionTitle(ICON_MD_HISTORY, "Recent");
    ImGui::SameLine(0.0f, style.ItemSpacing.x);
    int recent_drawn = 0;
    for (EditorType type : recent_editors_) {
      auto it = std::find_if(
          editors_.begin(), editors_.end(),
          [type](const EditorInfo& info) { return info.type == type; });
      if (it == editors_.end()) {
        continue;
      }
      const bool enabled = has_rom_ || !it->requires_rom;
      const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
      const ImVec4 base = GetEditorAccentColor(it->type, theme);
      const std::string label = absl::StrCat(it->icon, " ", it->name);
      const float pill_w = std::max(kDashboardRecentChipMinWidth * scale,
                                    ImGui::CalcTextSize(label.c_str()).x +
                                        style.FramePadding.x * 2.0f + 8.0f);
      if (recent_drawn > 0 &&
          ImGui::GetItemRectMax().x + spacing + pill_w <= row_right_screen_x) {
        ImGui::SameLine(0.0f, spacing);
      }

      gui::IdScope recent_scope(static_cast<int>(type) + 1000);
      gui::StyleColorGuard pill_colors(
          {{ImGuiCol_Button, ScaleColor(base, 0.42f, enabled ? 0.65f : 0.25f)},
           {ImGuiCol_ButtonHovered,
            ScaleColor(base, 0.62f, enabled ? 0.85f : 0.30f)},
           {ImGuiCol_ButtonActive, WithAlpha(base, enabled ? 0.95f : 0.35f)}});
      bool clicked = false;
      {
        gui::DisabledScope disabled(!enabled);
        clicked = ImGui::Button(label.c_str(),
                                ImVec2(pill_w, ImGui::GetFrameHeight()));
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(enabled ? "%s" : tr("Load a ROM to open %s"),
                          enabled ? it->description.c_str() : it->name.c_str());
      }
      if (clicked && enabled && editor_switcher_) {
        MarkRecentlyUsed(type);
        editor_switcher_->SwitchToEditor(type);
        Dismiss();
        return;
      }
      ++recent_drawn;
    }
    ImGui::Spacing();
  }

  // Compact editor shortcut grid
  DrawCompactSectionTitle(ICON_MD_APPS, "Editors");
  ImGui::SameLine(0.0f, style.ItemSpacing.x);
  gui::TextMutedUnformatted(has_rom_ ? tr("Jump straight into an editor")
                                     : tr("Load a ROM to enable ROM editors"));
  ImGui::Spacing();

  const float min_chip_w = kDashboardChipMinWidth * scale;
  const int cols = ComputeCompactColumnCount(avail_width, min_chip_w, spacing,
                                             kDashboardMaxCompactColumns,
                                             static_cast<int>(editors_.size()));
  const float chip_w =
      std::max(min_chip_w * 0.75f,
               (avail_width - spacing * static_cast<float>(cols - 1)) /
                   static_cast<float>(cols));

  const ImGuiTableFlags table_flags =
      ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoPadOuterX;
  const ImVec2 cell_padding(spacing * 0.5f, style.ItemSpacing.y * 0.4f);
  gui::StyleVarGuard cell_guard(ImGuiStyleVar_CellPadding, cell_padding);
  if (ImGui::BeginTable("DashboardCompactEditors", cols, table_flags)) {
    for (size_t i = 0; i < editors_.size(); ++i) {
      ImGui::TableNextColumn();
      const bool enabled = has_rom_ || !editors_[i].requires_rom;
      const bool is_recent =
          std::find(recent_editors_.begin(), recent_editors_.end(),
                    editors_[i].type) != recent_editors_.end();
      DrawEditorChip(editors_[i], static_cast<int>(i),
                     ImVec2(chip_w, chip_height), enabled, is_recent);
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

  const ImVec4 fill = ScaleColor(base, OnLightGround() ? 0.25f : 0.18f,
                                 (OnLightGround() ? 0.35f : 0.42f) * alpha);
  const ImVec4 border = is_recent ? WithAlpha(base, 0.85f * alpha)
                                  : ScaleColor(base, 0.55f, 0.55f * alpha);

  dl->AddRectFilled(pos, end, ImGui::GetColorU32(fill), rounding);
  dl->AddRect(pos, end, ImGui::GetColorU32(border), rounding, 0,
              is_recent ? 1.5f : 1.0f);
  const float font_size = ImGui::GetFontSize();
  const float scale = std::max(font_size / 16.0f, 0.75f);
  const float bar_w = 3.0f * scale;
  dl->AddRectFilled(pos, ImVec2(pos.x + bar_w, end.y),
                    ImGui::GetColorU32(WithAlpha(base, 0.92f * alpha)),
                    rounding, ImDrawFlags_RoundCornersLeft);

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

  // Icon
  const ImVec2 icon_sz =
      font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, info.icon.c_str());
  dl->AddText(font, font_size, ImVec2(pos.x + pad_x, center_y),
              ImGui::GetColorU32(WithAlpha(base, alpha)), info.icon.c_str());

  // Right-side hint (shortcut or "Exp" for experimental editors)
  const char* hint =
      IsExperimentalEditor(info.type)
          ? "Exp"
          : (info.shortcut.empty() ? nullptr : info.shortcut.c_str());
  float hint_reserved = 0.0f;
  if (hint != nullptr) {
    const float hint_font_size = font_size * 0.82f;
    const ImVec2 hint_sz =
        font->CalcTextSizeA(hint_font_size, FLT_MAX, 0.0f, hint);
    if (chip_size.x >= 132.0f * scale || IsExperimentalEditor(info.type)) {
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
  }

  // Editor name (clipped cleanly before right-side hint)
  const float name_x = pos.x + pad_x + icon_sz.x + 5.0f;
  const float name_max_x = end.x - 6.0f - hint_reserved;
  if (name_max_x > name_x) {
    const ImVec4 name_clip(name_x, pos.y, name_max_x, end.y);
    dl->AddText(font, font_size, ImVec2(name_x, center_y),
                ImGui::GetColorU32(text_primary), info.name.c_str(), nullptr,
                0.0f, &name_clip);
  }

  if (hovered) {
    const float tooltip_width = 270.0f;
    ImGui::SetNextWindowSize(ImVec2(tooltip_width, 0), ImGuiCond_Always);
    ImGui::BeginTooltip();
    {
      gui::TextRoleScope tooltip_font(gui::TextRole::kSubheading);
      ImGui::TextColored(WithAlpha(base, alpha), "%s %s", info.icon.c_str(),
                         info.name.c_str());
    }
    ImGui::Separator();
    {
      gui::TextWrapScope wrap_scope(ImGui::GetCursorPos().x + tooltip_width -
                                    20.0f);
      if (!enabled) {
        ImGui::TextWrapped(tr("Load a ROM to open this editor."));
      } else {
        ImGui::TextWrapped("%s", info.description.c_str());
      }
    }
    if (IsExperimentalEditor(info.type)) {
      ImGui::Spacing();
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning),
                         ICON_MD_WARNING " Experimental");
    }
    if (enabled && !info.shortcut.empty()) {
      ImGui::Spacing();
      gui::ScopedTabularFont tabular;
      ImGui::TextColored(WithAlpha(base, alpha), ICON_MD_KEYBOARD " %s",
                         info.shortcut.c_str());
    }
    if (is_recent) {
      ImGui::Spacing();
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.accent),
                         ICON_MD_STAR " Recently used");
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
  const float avail_x = ImGui::GetContentRegionAvail().x;
  const float spacing = ImGui::GetStyle().ItemSpacing.x;
  const bool two_col = avail_x >= kDashboardSplitMinWidth;

  if (two_col) {
    const float half_w = (avail_x - spacing) * 0.5f;
    if (ImGui::BeginTable(
            "DashboardInfoColumns", 2,
            ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX)) {
      ImGui::TableSetupColumn("Left", ImGuiTableColumnFlags_WidthFixed, half_w);
      ImGui::TableSetupColumn("Right", ImGuiTableColumnFlags_WidthFixed,
                              half_w);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      DrawRomSafetyCard();
      ImGui::TableNextColumn();
      DrawBuildAndCapabilitiesCard();
      ImGui::EndTable();
    }
  } else {
    DrawRomSafetyCard();
    ImGui::Spacing();
    DrawBuildAndCapabilitiesCard();
  }
}

void DashboardPanel::DrawCopyablePathRow(const char* label,
                                         const std::string& display_text,
                                         const std::string& full_value,
                                         const char* id_suffix) {
  DrawKeyValueLabel(label);
  if (display_text.empty()) {
    gui::TextMutedUnformatted("—");
    return;
  }
  gui::IdScope row_scope(id_suffix);
  gui::ScopedTabularFont tabular;
  if (ImGui::Selectable(display_text.c_str(), false,
                        ImGuiSelectableFlags_None)) {
    CopyWithFeedback(full_value.empty() ? display_text : full_value, label);
  }
  if (ImGui::IsItemHovered()) {
    if (!full_value.empty() && full_value != display_text) {
      ImGui::SetTooltip("%s\n(Click to copy)", full_value.c_str());
    } else {
      ImGui::SetTooltip(tr("Click to copy"));
    }
  }
}

void DashboardPanel::DrawRomSafetyCard() {
  if (!BeginDashboardCard("DashboardRomCard", ImVec2(0.0f, 0.0f))) {
    EndDashboardCard();
    return;
  }

  DrawCompactSectionTitle(ICON_MD_MEMORY, "ROM & Safety");
  ImGui::Spacing();

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 warn = gui::ConvertColorToImVec4(theme.warning);
  const ImVec4 success = gui::ConvertColorToImVec4(theme.success);
  const ImVec4 err = gui::ConvertColorToImVec4(theme.error);
  const float em = std::max(ImGui::GetFontSize(), 1.0f);

  if (ImGui::BeginTable(
          "DashboardRomTable", 2,
          ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoHostExtendX)) {
    ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, em * 6.8f);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

    DrawCopyablePathRow("ROM",
                        snapshot_.has_rom
                            ? snapshot_.rom_filename
                            : BasenameForDisplay(snapshot_.rom_filepath),
                        snapshot_.rom_filepath, "rom_file");

    DrawKeyValueLabel("Header");
    if (snapshot_.has_rom) {
      gui::ScopedTabularFont tabular;
      const std::string title =
          snapshot_.rom_title.empty() ? "(untitled)" : snapshot_.rom_title;
      ImGui::Text("%s  ·  %s", title.c_str(),
                  FormatRomSize(snapshot_.rom_size_bytes).c_str());
    } else {
      gui::TextMutedUnformatted("Not loaded");
    }

    if (snapshot_.has_project) {
      DrawKeyValueLabel("Role / Policy");
      const std::string role_str = project::RomRoleToString(snapshot_.rom_role);
      const std::string policy_str =
          project::RomWritePolicyToString(snapshot_.write_policy);
      gui::StatusBadge(role_str.c_str(), gui::ButtonType::Default,
                       ICON_MD_LABEL);
      ImGui::SameLine(0.0f, 4.0f);
      gui::StatusBadge(policy_str.c_str(),
                       WritePolicyBadgeType(snapshot_.write_policy),
                       ICON_MD_SHIELD);

      DrawKeyValueLabel("Hash Check");
      const std::string loaded_hash = snapshot_.actual_rom_sha1.empty()
                                          ? snapshot_.actual_rom_hash
                                          : snapshot_.actual_rom_sha1;
      if (!snapshot_.has_rom) {
        gui::TextMutedUnformatted("No ROM loaded");
      } else if (snapshot_.expected_hash.empty()) {
        gui::ScopedTabularFont tabular;
        if (!loaded_hash.empty()) {
          gui::IdScope hash_scope("rom_hash_only");
          if (ImGui::Selectable(
                  absl::StrCat(ShortHash(loaded_hash, 12), " (unpinned)")
                      .c_str(),
                  false)) {
            CopyWithFeedback(loaded_hash, "ROM hash");
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s\n(Click to copy)", loaded_hash.c_str());
          }
        } else {
          gui::TextMutedUnformatted("Unpinned");
        }
      } else if (snapshot_.rom_hash_mismatch ||
                 snapshot_.rom_identity_mismatch) {
        gui::ScopedTabularFont tabular;
        ImGui::TextColored(err, ICON_MD_ERROR " Mismatch");
        ImGui::SameLine(0.0f, 6.0f);
        gui::IdScope hash_scope("rom_hash_mismatch");
        const std::string diff =
            absl::StrCat(ShortHash(loaded_hash, 8),
                         " != ", ShortHash(snapshot_.expected_hash, 8));
        if (ImGui::Selectable(diff.c_str(), false)) {
          CopyWithFeedback(loaded_hash, "Loaded ROM hash");
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              "Loaded:   %s\nExpected: %s\n(Click to copy loaded)",
              loaded_hash.c_str(), snapshot_.expected_hash.c_str());
        }
      } else {
        gui::ScopedTabularFont tabular;
        ImGui::TextColored(success, ICON_MD_CHECK_CIRCLE " Match");
        ImGui::SameLine(0.0f, 6.0f);
        gui::IdScope hash_scope("rom_hash_ok");
        const std::string short_expected =
            ShortHash(snapshot_.expected_hash, 10);
        if (ImGui::Selectable(short_expected.c_str(), false)) {
          CopyWithFeedback(snapshot_.expected_hash, "Expected hash");
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("%s\n(Click to copy)",
                            snapshot_.expected_hash.c_str());
        }
      }

      if (snapshot_.editor_lock_configured) {
        DrawKeyValueLabel("Lock");
        if (snapshot_.editor_lock_held) {
          ImGui::TextColored(
              success, ICON_MD_LOCK " %s",
              BasenameForDisplay(snapshot_.editor_lock_path).c_str());
        } else {
          ImGui::TextColored(
              warn, ICON_MD_LOCK_OPEN " Not held (%s)",
              BasenameForDisplay(snapshot_.editor_lock_path).c_str());
        }
        if (ImGui::IsItemHovered() && !snapshot_.editor_lock_path.empty()) {
          ImGui::SetTooltip("%s", snapshot_.editor_lock_path.c_str());
        }
      }

      if (!snapshot_.project_yaze_version.empty() ||
          !snapshot_.running_yaze_version.empty()) {
        DrawKeyValueLabel("Yaze Ver");
        gui::ScopedTabularFont tabular;
        const bool mismatch =
            !snapshot_.project_yaze_version.empty() &&
            !snapshot_.running_yaze_version.empty() &&
            snapshot_.project_yaze_version != snapshot_.running_yaze_version;
        if (mismatch) {
          ImGui::TextColored(warn, "file %s  ·  app %s",
                             snapshot_.project_yaze_version.c_str(),
                             snapshot_.running_yaze_version.c_str());
        } else {
          ImGui::Text("%s", snapshot_.running_yaze_version.empty()
                                ? snapshot_.project_yaze_version.c_str()
                                : snapshot_.running_yaze_version.c_str());
        }
      }
    }

    ImGui::EndTable();
  }

  EndDashboardCard();
}

void DashboardPanel::DrawBuildAndCapabilitiesCard() {
  if (!BeginDashboardCard("DashboardBuildCard", ImVec2(0.0f, 0.0f))) {
    EndDashboardCard();
    return;
  }

  DrawCompactSectionTitle(ICON_MD_BUILD, "Build, Profile & Repo");
  ImGui::Spacing();

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 warn = gui::ConvertColorToImVec4(theme.warning);
  const ImVec4 info = gui::ConvertColorToImVec4(theme.info);
  const ImVec4 accent = gui::ConvertColorToImVec4(theme.accent);
  const ImVec4 success = gui::ConvertColorToImVec4(theme.success);
  const float em = std::max(ImGui::GetFontSize(), 1.0f);

  if (!snapshot_.has_project) {
    gui::TextMutedWrapped(tr(
        "Open a .yaze project file to see build targets, capability profile, "
        "z3dk/Oracle integrations, and git HEAD."));
    EndDashboardCard();
    return;
  }

  if (ImGui::BeginTable(
          "DashboardBuildTable", 2,
          ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoHostExtendX)) {
    ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, em * 6.8f);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

    const std::string target_display =
        snapshot_.build_target.empty()
            ? BasenameForDisplay(snapshot_.output_rom_path)
            : snapshot_.build_target;
    DrawCopyablePathRow("Target", target_display,
                        snapshot_.output_rom_path.empty()
                            ? snapshot_.build_target
                            : snapshot_.output_rom_path,
                        "build_target");

    if (!snapshot_.build_script.empty()) {
      DrawCopyablePathRow("Build Cmd", snapshot_.build_script,
                          snapshot_.build_script, "build_cmd");
    }

    if (!snapshot_.asm_entry_point.empty()) {
      DrawCopyablePathRow("ASM Entry", snapshot_.asm_entry_point,
                          snapshot_.asm_entry_point, "asm_entry");
    }

    DrawKeyValueLabel("Build");
    if (snapshot_.build_status.visible) {
      const std::string label =
          snapshot_.build_status.summary.empty()
              ? ProjectWorkflowStateName(snapshot_.build_status.state)
              : snapshot_.build_status.summary;
      gui::StatusBadge(label.c_str(),
                       WorkflowBadgeType(snapshot_.build_status.state),
                       WorkflowBadgeIcon(snapshot_.build_status.state));
      if (snapshot_.build_number > 0) {
        ImGui::SameLine(0.0f, 6.0f);
        gui::ScopedTabularFont tabular;
        gui::TextMuted("#%d", snapshot_.build_number);
      }
      if (!snapshot_.build_status.detail.empty() && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", snapshot_.build_status.detail.c_str());
      }
    } else if (snapshot_.build_number > 0) {
      gui::ScopedTabularFont tabular;
      gui::TextMuted("Idle  ·  #%d", snapshot_.build_number);
    } else {
      gui::TextMutedUnformatted("Not run this session");
    }

    DrawKeyValueLabel("Profile");
    const char* opted_name =
        project::CapabilityTierName(snapshot_.opted_in_tier);
    const char* eff_name =
        project::CapabilityTierName(snapshot_.effective_tier);
    if (snapshot_.has_unopted_expansions ||
        snapshot_.effective_tier != snapshot_.opted_in_tier) {
      ImGui::TextColored(warn, "%s -> %s", opted_name, eff_name);
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            tr("Opted-in tier differs from detected ROM profile."));
      }
    } else {
      ImGui::Text("%s", opted_name);
    }

    DrawKeyValueLabel("Git HEAD");
    if (snapshot_.git_initialized) {
      gui::ScopedTabularFont tabular;
      const std::string short_head =
          snapshot_.git_head_hash.empty()
              ? "initialized"
              : ShortHash(snapshot_.git_head_hash, 7);
      gui::IdScope git_scope("git_head");
      if (!snapshot_.git_head_hash.empty() &&
          ImGui::Selectable(
              absl::StrCat(ICON_MD_COMMIT " ", short_head).c_str(), false)) {
        CopyWithFeedback(snapshot_.git_head_hash, "Git commit");
      } else if (snapshot_.git_head_hash.empty()) {
        ImGui::TextUnformatted(short_head.c_str());
      }
      if (!snapshot_.git_head_hash.empty() && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s\n(Click to copy)",
                          snapshot_.git_head_hash.c_str());
      }
    } else {
      gui::TextMutedUnformatted("Not initialized");
    }

    ImGui::EndTable();
  }

  // Compact capability & project feature tags
  struct Tag {
    std::string label;
    ImVec4 color;
  };
  std::vector<Tag> tags;
  if (snapshot_.has_hack_manifest) {
    tags.push_back(
        {snapshot_.hack_manifest_name.empty()
             ? "Manifest"
             : absl::StrCat("Manifest: ", snapshot_.hack_manifest_name),
         accent});
  }
  if (snapshot_.has_z3dk_config) {
    tags.push_back({snapshot_.z3dk_preset.empty()
                        ? "z3dk"
                        : absl::StrCat("z3dk: ", snapshot_.z3dk_preset),
                    info});
  }
  if (snapshot_.has_planning_file) {
    tags.push_back({"Planning", warn});
  }
  if (snapshot_.has_custom_collision) {
    tags.push_back({"Collision JSON", success});
  }
  if (snapshot_.has_source_spec) {
    tags.push_back({"Source Spec", info});
  }
  if (snapshot_.experimental_page_tile16) {
    tags.push_back({"Page Tile16 (Exp)", warn});
  }
  if (snapshot_.reserved_sheet_count > 0 || snapshot_.flagged_sheet_count > 0) {
    tags.push_back({absl::StrFormat("Sheets: %zu res / %zu flag",
                                    snapshot_.reserved_sheet_count,
                                    snapshot_.flagged_sheet_count),
                    gui::ConvertColorToImVec4(theme.text_secondary)});
  }

  if (!tags.empty()) {
    ImGui::Spacing();
    const float row_right_screen_x =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    const float gap = 5.0f;
    for (size_t i = 0; i < tags.size(); ++i) {
      const float pill_w = ImGui::CalcTextSize(tags[i].label.c_str()).x + 12.0f;
      if (i > 0 &&
          ImGui::GetItemRectMax().x + gap + pill_w <= row_right_screen_x) {
        ImGui::SameLine(0.0f, gap);
      }
      DrawTagPill(tags[i].label.c_str(), tags[i].color);
    }
  }

  EndDashboardCard();
}

void DashboardPanel::MarkRecentlyUsed(EditorType type) {
  // Remove if already in list
  auto it = std::find(recent_editors_.begin(), recent_editors_.end(), type);
  if (it != recent_editors_.end()) {
    recent_editors_.erase(it);
  }

  // Add to front
  recent_editors_.insert(recent_editors_.begin(), type);

  // Limit size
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
