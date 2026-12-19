#include "app/editor/menu/right_drawer_manager.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <optional>
#include <vector>

#include "absl/strings/str_format.h"
#include "absl/types/span.h"
#include "app/editor/agent/agent_ui_controller.h"
#include "app/editor/core/content_registry.h"
#include "app/editor/hack/workflow/workflow_activity_widgets.h"
#include "app/editor/layout/chrome_layout_solver.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/shell/windows/project_management_panel.h"
#include "app/editor/shell/windows/proposal_inbox_panel.h"
#include "app/editor/shell/windows/selection_properties_panel.h"
#include "app/editor/shell/windows/settings_panel.h"
#include "app/editor/system/editor_registry.h"
#include "app/editor/system/proposal_drawer.h"
#include "app/editor/system/shortcut_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/animation/animator.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/platform_keys.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/layout/viewport_layout_state.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/overlay_scrim.h"
#include "app/gui/widgets/panel_splitter.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "util/json.h"
#include "util/log.h"

namespace yaze {
namespace editor {

namespace {

struct EditorDisplayInfo {
  const char* full_name = "No Editor Selected";
  const char* badge_name = nullptr;
  const char* icon = ICON_MD_HELP;
};

EditorDisplayInfo ResolveEditorDisplayInfo(EditorType type) {
  switch (type) {
    case EditorType::kOverworld:
      return {"Overworld Editor", "Overworld", ICON_MD_MAP};
    case EditorType::kDungeon:
      return {"Dungeon Editor", "Dungeon", ICON_MD_CASTLE};
    case EditorType::kGraphics:
      return {"Graphics Editor", "Graphics", ICON_MD_IMAGE};
    case EditorType::kPalette:
      return {"Palette Editor", "Palette", ICON_MD_PALETTE};
    case EditorType::kSprite:
      return {"Sprite Editor", "Sprite", ICON_MD_PERSON};
    case EditorType::kMessage:
      return {"Message Editor", "Messages", ICON_MD_MESSAGE};
    case EditorType::kScreen:
      return {"Screen Editor", "Screen", ICON_MD_TV};
    case EditorType::kMusic:
      return {"Music Editor", "Music", ICON_MD_MUSIC_NOTE};
    case EditorType::kAssembly:
      return {"Assembly Editor", "Assembly", ICON_MD_CODE};
    case EditorType::kHex:
      return {"Memory Editor", "Memory", ICON_MD_MEMORY};
    case EditorType::kEmulator:
      return {"Emulator", "Emulator", ICON_MD_VIDEOGAME_ASSET};
    case EditorType::kAgent:
      return {"AI Agent", "Agent", ICON_MD_SMART_TOY};
    case EditorType::kPlanning:
      return {"Planning", "Planning", ICON_MD_ROUTE};
    case EditorType::kSettings:
      return {"Settings", "Settings", ICON_MD_SETTINGS};
    case EditorType::kUnknown:
    default:
      return {};
  }
}

std::string JsonValueToDisplayString(const Json& value) {
  if (value.is_string()) {
    return value.get<std::string>();
  }
  if (value.is_boolean()) {
    return value.get<bool>() ? "true" : "false";
  }
  if (value.is_number_integer()) {
    return std::to_string(value.get<long long>());
  }
  if (value.is_number_unsigned()) {
    return std::to_string(value.get<unsigned long long>());
  }
  if (value.is_number_float()) {
    return absl::StrFormat("%.3f", value.get<double>());
  }
  if (value.is_null()) {
    return "null";
  }
  return value.dump();
}

std::string SanitizeToolOutputIdFragment(const std::string& value) {
  std::string sanitized;
  sanitized.reserve(value.size());
  for (unsigned char ch : value) {
    if (std::isalnum(ch)) {
      sanitized.push_back(static_cast<char>(ch));
    } else {
      sanitized.push_back('_');
    }
  }
  return sanitized.empty() ? std::string("entry") : sanitized;
}

bool TryParseToolOutputJson(const std::string& text, Json* out) {
  if (!out || text.empty()) {
    return false;
  }
  try {
    *out = Json::parse(text);
    return out->is_object();
  } catch (...) {
    return false;
  }
}

std::optional<uint32_t> ParseToolOutputAddress(const Json& value) {
  if (value.is_number_unsigned()) {
    return static_cast<uint32_t>(value.get<uint64_t>());
  }
  if (value.is_number_integer()) {
    return static_cast<uint32_t>(value.get<int64_t>());
  }
  if (!value.is_string()) {
    return std::nullopt;
  }

  std::string token = value.get<std::string>();
  if (token.empty()) {
    return std::nullopt;
  }
  if (token[0] == '$') {
    token = token.substr(1);
  } else if (token.size() > 2 && token[0] == '0' &&
             (token[1] == 'x' || token[1] == 'X')) {
    token = token.substr(2);
  }
  try {
    return static_cast<uint32_t>(std::stoul(token, nullptr, 16));
  } catch (...) {
    return std::nullopt;
  }
}

std::optional<uint32_t> ExtractToolOutputAddress(const Json& object) {
  if (!object.is_object()) {
    return std::nullopt;
  }
  for (const char* key : {"address", "entry_address"}) {
    if (object.contains(key)) {
      auto parsed = ParseToolOutputAddress(object[key]);
      if (parsed.has_value()) {
        return parsed;
      }
    }
  }
  return std::nullopt;
}

std::string ExtractToolOutputReference(const Json& object) {
  if (!object.is_object()) {
    return {};
  }
  if (object.contains("source") && object["source"].is_string()) {
    return object["source"].get<std::string>();
  }
  if (object.contains("file") && object["file"].is_string()) {
    std::string reference = object["file"].get<std::string>();
    if (object.contains("line") && object["line"].is_number_integer()) {
      reference = absl::StrCat(reference, ":", object["line"].get<int>());
    }
    return reference;
  }
  return {};
}

std::string BuildToolOutputEntryTitle(const Json& object) {
  if (!object.is_object()) {
    return {};
  }

  const std::string address = object.contains("address")
                                  ? JsonValueToDisplayString(object["address"])
                                  : "";
  const std::string bank =
      object.contains("bank") ? JsonValueToDisplayString(object["bank"]) : "";
  const std::string name =
      object.contains("name") ? JsonValueToDisplayString(object["name"]) : "";
  const std::string source = ExtractToolOutputReference(object);

  if (!source.empty() && !address.empty()) {
    return absl::StrFormat("%s  (%s)", source.c_str(), address.c_str());
  }
  if (!name.empty() && !address.empty()) {
    return absl::StrFormat("%s  %s", name.c_str(), address.c_str());
  }
  if (!name.empty() && !bank.empty()) {
    return absl::StrFormat("%s  %s", name.c_str(), bank.c_str());
  }
  if (!source.empty()) {
    return source;
  }
  if (!address.empty()) {
    return address;
  }
  if (!bank.empty()) {
    return bank;
  }
  if (!name.empty()) {
    return name;
  }
  return {};
}

std::string BuildToolOutputActionLabel(const char* visible_label,
                                       const char* action_key,
                                       const Json& object) {
  const auto address = ExtractToolOutputAddress(object);
  if (address.has_value()) {
    return absl::StrFormat("%s##tool_output_%s_%06X", visible_label, action_key,
                           *address);
  }

  const std::string reference = ExtractToolOutputReference(object);
  if (!reference.empty()) {
    return absl::StrFormat("%s##tool_output_%s_%s", visible_label, action_key,
                           SanitizeToolOutputIdFragment(reference).c_str());
  }

  return absl::StrFormat("%s##tool_output_%s_entry", visible_label, action_key);
}

void DrawToolOutputEntryActions(
    const Json& object, const RightDrawerManager::ToolOutputActions& actions) {
  if (!object.is_object()) {
    return;
  }

  const std::string reference = ExtractToolOutputReference(object);
  const auto address = ExtractToolOutputAddress(object);
  bool drew_any = false;

  if (!reference.empty() && actions.on_open_reference) {
    const std::string label =
        BuildToolOutputActionLabel("Open", "open", object);
    if (ImGui::SmallButton(label.c_str())) {
      actions.on_open_reference(reference);
    }
    drew_any = true;
  }
  if (address.has_value() && actions.on_open_address) {
    if (drew_any) {
      ImGui::SameLine();
    }
    const std::string label =
        BuildToolOutputActionLabel("Addr", "addr", object);
    if (ImGui::SmallButton(label.c_str())) {
      actions.on_open_address(*address);
    }
    drew_any = true;
  }
  if (address.has_value() && actions.on_open_lookup) {
    if (drew_any) {
      ImGui::SameLine();
    }
    const std::string label =
        BuildToolOutputActionLabel("Lookup", "lookup", object);
    if (ImGui::SmallButton(label.c_str())) {
      actions.on_open_lookup(*address);
    }
  }
}

void DrawJsonObjectFields(const Json& object) {
  for (auto it = object.begin(); it != object.end(); ++it) {
    if (it.value().is_array() || it.value().is_object()) {
      continue;
    }
    ImGui::BulletText("%s: %s", it.key().c_str(),
                      JsonValueToDisplayString(it.value()).c_str());
  }
}

void DrawJsonObjectArraySection(
    const char* label, const Json& array,
    const RightDrawerManager::ToolOutputActions& actions,
    bool default_open = false) {
  if (!array.is_array() || array.empty()) {
    return;
  }
  const std::string header =
      absl::StrFormat("%s (%zu)###%s", label, array.size(), label);
  const ImGuiTreeNodeFlags flags =
      default_open ? ImGuiTreeNodeFlags_DefaultOpen : 0;
  if (!ImGui::CollapsingHeader(header.c_str(), flags)) {
    return;
  }
  gui::IdScope array_id(label);
  for (size_t i = 0; i < array.size(); ++i) {
    const auto& entry = array[i];
    gui::IdScope entry_id(static_cast<int>(i));
    if (entry.is_object()) {
      const std::string title = BuildToolOutputEntryTitle(entry);
      if (!title.empty()) {
        gui::ColoredText(title.c_str(), gui::GetOnSurfaceVec4());
      }
      DrawToolOutputEntryActions(entry, actions);
      if (!title.empty() || !entry.empty()) {
        ImGui::Spacing();
      }
      DrawJsonObjectFields(entry);
    } else {
      ImGui::BulletText("%s", JsonValueToDisplayString(entry).c_str());
    }
    if (i + 1 < array.size()) {
      ImGui::Separator();
    }
  }
}

std::string BuildSelectionContextSummary(const SelectionContext& selection) {
  if (selection.type == SelectionType::kNone) {
    return "";
  }
  std::string context =
      absl::StrFormat("Selection: %s", GetSelectionTypeName(selection.type));
  if (!selection.display_name.empty()) {
    context += absl::StrFormat("\nName: %s", selection.display_name);
  }
  if (selection.id >= 0) {
    context += absl::StrFormat("\nID: 0x%X", selection.id);
  }
  if (selection.secondary_id >= 0) {
    context += absl::StrFormat("\nSecondary: 0x%X", selection.secondary_id);
  }
  if (selection.read_only) {
    context += "\nRead Only: true";
  }
  return context;
}

void DrawWorkflowSummaryCard(
    const char* title, const char* fallback_icon,
    const ProjectWorkflowStatus& status,
    const std::function<void()>& cancel_callback = {}) {
  if (!status.visible) {
    return;
  }

  gui::ColoredTextF(workflow::WorkflowColor(status.state), "%s %s",
                    workflow::WorkflowIcon(status, fallback_icon), title);
  ImGui::TextWrapped("%s", status.summary.empty() ? status.label.c_str()
                                                  : status.summary.c_str());
  if (!status.detail.empty()) {
    ImGui::TextWrapped("%s", status.detail.c_str());
  }
  if (!status.output_tail.empty()) {
    ImGui::TextWrapped("%s", status.output_tail.c_str());
  }
  if (status.can_cancel && cancel_callback) {
    if (ImGui::SmallButton(ICON_MD_CANCEL " Cancel Build")) {
      cancel_callback();
    }
  }
}

void DrawWorkflowPreviewEntry(
    const ProjectWorkflowHistoryEntry& entry,
    const workflow::WorkflowActionCallbacks& callbacks) {
  gui::ColoredTextF(workflow::WorkflowColor(entry.status.state), "%s %s",
                    workflow::WorkflowIcon(
                        entry.status, entry.kind == "Run" ? ICON_MD_PLAY_ARROW
                                                          : ICON_MD_BUILD),
                    entry.kind.c_str());
  ImGui::SameLine();
  ImGui::TextDisabled("%s",
                      workflow::FormatHistoryTime(entry.timestamp).c_str());
  ImGui::TextWrapped("%s", entry.status.summary.empty()
                               ? entry.status.label.c_str()
                               : entry.status.summary.c_str());
  if (!entry.status.output_tail.empty()) {
    ImGui::TextWrapped("%s", entry.status.output_tail.c_str());
  }
  workflow::DrawHistoryActionRow(
      entry, callbacks, {.show_open_output = true, .show_copy_log = true});
}

}  // namespace

// Shared drawer catalog (persistent tabs, shortcuts, and command palette).
// Dead empty Properties tab is omitted until selection producers exist.
const std::array<DrawerCatalogEntry, 6> kDrawerCatalog = {{
    {RightDrawerManager::PanelType::kProject, "Project", ICON_MD_FOLDER_SPECIAL,
     "View: Toggle Project Panel"},
    {RightDrawerManager::PanelType::kAgentChat, "AI Agent", ICON_MD_SMART_TOY,
     "View: Toggle AI Agent Panel"},
    {RightDrawerManager::PanelType::kProposals, "Proposals",
     ICON_MD_DESCRIPTION, "View: Toggle Proposals Panel"},
    {RightDrawerManager::PanelType::kNotifications, "Notifications",
     ICON_MD_NOTIFICATIONS, "View: Toggle Notifications Panel"},
    {RightDrawerManager::PanelType::kHelp, "Help", ICON_MD_HELP,
     "View: Toggle Help Panel"},
    {RightDrawerManager::PanelType::kSettings, "Settings", ICON_MD_SETTINGS,
     "View: Toggle Settings Panel"},
}};

namespace {

int FindRightPanelIndex(RightDrawerManager::PanelType type) {
  for (size_t i = 0; i < kDrawerCatalog.size(); ++i) {
    if (kDrawerCatalog[i].type == type) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

RightDrawerManager::PanelType StepRightPanel(
    RightDrawerManager::PanelType current, int direction) {
  if (kDrawerCatalog.empty()) {
    return RightDrawerManager::PanelType::kNone;
  }
  int index = FindRightPanelIndex(current);
  if (index < 0) {
    index = 0;
  }
  const int size = static_cast<int>(kDrawerCatalog.size());
  const int next = (index + direction + size) % size;
  return kDrawerCatalog[static_cast<size_t>(next)].type;
}

}  // namespace

absl::Span<const DrawerCatalogEntry> GetDrawerCatalog() {
  return absl::MakeSpan(kDrawerCatalog);
}

const char* GetPanelShortcutAction(RightDrawerManager::PanelType type) {
  switch (type) {
    case RightDrawerManager::PanelType::kProject:
      return "View: Toggle Project Panel";
    case RightDrawerManager::PanelType::kAgentChat:
      return "View: Toggle AI Agent Panel";
    case RightDrawerManager::PanelType::kProposals:
      return "View: Toggle Proposals Panel";
    case RightDrawerManager::PanelType::kSettings:
      return "View: Toggle Settings Panel";
    case RightDrawerManager::PanelType::kHelp:
      return "View: Toggle Help Panel";
    case RightDrawerManager::PanelType::kNotifications:
      return "View: Toggle Notifications Panel";
    case RightDrawerManager::PanelType::kProperties:
      return "View: Toggle Properties Panel";
    case RightDrawerManager::PanelType::kNone:
    default:
      return "";
  }
}

const char* GetPanelTypeName(RightDrawerManager::PanelType type) {
  switch (type) {
    case RightDrawerManager::PanelType::kNone:
      return "None";
    case RightDrawerManager::PanelType::kAgentChat:
      return "AI Agent";
    case RightDrawerManager::PanelType::kProposals:
      return "Proposals";
    case RightDrawerManager::PanelType::kSettings:
      return "Settings";
    case RightDrawerManager::PanelType::kHelp:
      return "Help";
    case RightDrawerManager::PanelType::kNotifications:
      return "Notifications";
    case RightDrawerManager::PanelType::kProperties:
      return "Properties";
    case RightDrawerManager::PanelType::kProject:
      return "Project";
    case RightDrawerManager::PanelType::kToolOutput:
      return "Tool Output";
    default:
      return "Unknown";
  }
}

const char* GetPanelTypeIcon(RightDrawerManager::PanelType type) {
  switch (type) {
    case RightDrawerManager::PanelType::kNone:
      return "";
    case RightDrawerManager::PanelType::kAgentChat:
      return ICON_MD_SMART_TOY;
    case RightDrawerManager::PanelType::kProposals:
      return ICON_MD_DESCRIPTION;
    case RightDrawerManager::PanelType::kSettings:
      return ICON_MD_SETTINGS;
    case RightDrawerManager::PanelType::kHelp:
      return ICON_MD_HELP;
    case RightDrawerManager::PanelType::kNotifications:
      return ICON_MD_NOTIFICATIONS;
    case RightDrawerManager::PanelType::kProperties:
      return ICON_MD_LIST_ALT;
    case RightDrawerManager::PanelType::kProject:
      return ICON_MD_FOLDER_SPECIAL;
    case RightDrawerManager::PanelType::kToolOutput:
      return ICON_MD_ACCOUNT_TREE;
    default:
      return ICON_MD_HELP;
  }
}

std::string RightDrawerManager::PanelTypeKey(PanelType type) {
  switch (type) {
    case PanelType::kAgentChat:
      return "agent_chat";
    case PanelType::kProposals:
      return "proposals";
    case PanelType::kSettings:
      return "settings";
    case PanelType::kHelp:
      return "help";
    case PanelType::kNotifications:
      return "notifications";
    case PanelType::kProperties:
      return "properties";
    case PanelType::kProject:
      return "project";
    case PanelType::kToolOutput:
      return "tool_output";
    case PanelType::kNone:
    default:
      return "none";
  }
}

void RightDrawerManager::ToggleDrawer(PanelType type) {
  if (active_panel_ == type) {
    CloseDrawer();
  } else {
    // Opens the requested panel (also handles re-opening during close animation)
    OpenDrawer(type);
  }
}

void RightDrawerManager::ToggleLastDrawer() {
  if (active_panel_ != PanelType::kNone) {
    CloseDrawer();
    return;
  }
  OpenDrawer(last_active_panel_ == PanelType::kNone ? PanelType::kProject
                                                    : last_active_panel_);
}

void RightDrawerManager::SetToolOutput(std::string title, std::string query,
                                       std::string content,
                                       ToolOutputActions actions) {
  tool_output_title_ = std::move(title);
  tool_output_query_ = std::move(query);
  tool_output_content_ = std::move(content);
  tool_output_actions_ = std::move(actions);
}

bool RightDrawerManager::SendToolOutputToAgent() {
  if (!agent_ui_ || tool_output_content_.empty()) {
    return false;
  }
  constexpr size_t kMaxSeedBytes = 4096;
  std::string body = tool_output_content_;
  if (body.size() > kMaxSeedBytes) {
    body.resize(kMaxSeedBytes);
    body += "\n... (truncated)";
  }
  std::string context;
  if (!tool_output_query_.empty()) {
    context = "Command/Query: " + tool_output_query_ + "\n\n";
  }
  context += body;
  const std::string title =
      tool_output_title_.empty() ? "Tool Output" : tool_output_title_;
  const std::string prompt =
      tool_output_query_.empty()
          ? "Analyze the attached tool output and explain key findings or next "
            "steps."
          : ("Analyze the output from `" + tool_output_query_ +
             "` and explain key findings or next steps.");
  agent_ui_->SeedRunnerPrompt(title, context, prompt,
                              /*open_drawer=*/true);
  return true;
}

namespace {

std::atomic<uint64_t> g_next_drawer_animator_id{1};
constexpr char kDrawerSpringAnimId[] = "open_progress";

gui::SpringConfig DrawerSpringConfig() {
  gui::SpringConfig config;
  config.stiffness = 420.0f;
  config.damping_ratio = 1.0f;  // Critically damped (no width overshoot)
  config.mass = 1.0f;
  config.rest_threshold = gui::UIConfig::kAnimationSnapThreshold;
  return config;
}

}  // namespace

RightDrawerManager::RightDrawerManager()
    : animator_key_(absl::StrFormat(
          "right_drawer.%llu",
          static_cast<unsigned long long>(g_next_drawer_animator_id.fetch_add(
              1, std::memory_order_relaxed)))) {}

RightDrawerManager::~RightDrawerManager() {
  gui::GetAnimator().ClearAnimationsForPanel(animator_key_);
}

float RightDrawerManager::GetAnimationVelocity() const {
  if (!spring_seeded_) {
    return 0.0f;
  }
  return gui::GetAnimator().GetVelocity(animator_key_, kDrawerSpringAnimId);
}

void RightDrawerManager::SeedDrawerSpringIfNeeded() {
  if (!spring_seeded_) {
    gui::GetAnimator().AnimateSpring(animator_key_, kDrawerSpringAnimId,
                                     panel_animation_, DrawerSpringConfig());
    spring_seeded_ = true;
  }
}

void RightDrawerManager::ResetDrawerSpring() {
  gui::GetAnimator().ClearAnimationsForPanel(animator_key_);
  spring_seeded_ = false;
}

bool RightDrawerManager::IsDrawerExpanded() const {
  return active_panel_ != PanelType::kNone || closing_;
}

void RightDrawerManager::OpenDrawer(PanelType type) {
  if (type == PanelType::kNone) {
    CloseDrawer();
    return;
  }
  if (type == PanelType::kProposals && proposals_redirect_) {
    proposals_redirect_();
    return;
  }

  // If we were closing, cancel the close state while keeping spring continuity.
  closing_ = false;
  closing_panel_ = PanelType::kNone;

  active_panel_ = type;
  if (FindRightPanelIndex(type) >= 0) {
    last_active_panel_ = type;
  }
  animation_target_ = 1.0f;

  // Honor reduced motion / disabled animations immediately.
  if (!gui::GetAnimator().IsEnabled()) {
    panel_animation_ = 1.0f;
    animating_ = false;
    ResetDrawerSpring();
    return;
  }

  // Keep existing spring position and velocity when interrupting mid-flight;
  // only seed when starting fresh.
  SeedDrawerSpringIfNeeded();
  const float velocity = GetAnimationVelocity();
  animating_ = (std::abs(animation_target_ - panel_animation_) >
                gui::UIConfig::kAnimationSnapThreshold) ||
               (std::abs(velocity) > 1e-3f);
}

void RightDrawerManager::CloseDrawer() {
  if (active_panel_ == PanelType::kNone && !closing_) {
    return;
  }

  if (!gui::GetAnimator().IsEnabled()) {
    // Instant close
    active_panel_ = PanelType::kNone;
    closing_ = false;
    closing_panel_ = PanelType::kNone;
    panel_animation_ = 0.0f;
    animation_target_ = 0.0f;
    animating_ = false;
    ResetDrawerSpring();
    return;
  }

  // Start close animation — keep the panel type so we can still draw it while
  // reversing smoothly from current spring position & velocity.
  if (active_panel_ != PanelType::kNone) {
    closing_panel_ = active_panel_;
    active_panel_ = PanelType::kNone;
  }
  closing_ = true;
  animating_ = true;
  animation_target_ = 0.0f;
  SeedDrawerSpringIfNeeded();
}

void RightDrawerManager::CycleDrawer(int direction) {
  if (direction == 0) {
    return;
  }

  const PanelType current_panel =
      (active_panel_ != PanelType::kNone) ? active_panel_ : closing_panel_;
  if (current_panel == PanelType::kNone) {
    return;
  }

  const int step = direction > 0 ? 1 : -1;
  OpenDrawer(StepRightPanel(current_panel, step));
}

void RightDrawerManager::OnHostVisibilityChanged(bool visible) {
  // Snap transition state to a stable endpoint. This avoids stale intermediate
  // frames being composited when the OS moves the app across spaces.
  (void)visible;
  closing_ = false;
  closing_panel_ = PanelType::kNone;
  animating_ = false;

  panel_animation_ = (active_panel_ == PanelType::kNone) ? 0.0f : 1.0f;
  animation_target_ = panel_animation_;
  ResetDrawerSpring();
}

float RightDrawerManager::GetDrawerWidth() const {
  return GetExpandedDrawerWidth() * panel_animation_;
}

float RightDrawerManager::GetExpandedDrawerWidth() const {
  // Determine which panel to measure: active panel, or the one being closed
  PanelType effective_panel = active_panel_;
  if (effective_panel == PanelType::kNone && closing_) {
    effective_panel = closing_panel_;
  }
  if (effective_panel == PanelType::kNone) {
    return 0.0f;
  }

  ImGuiContext* context = ImGui::GetCurrentContext();
  if (!context) {
    return GetConfiguredPanelWidth(effective_panel);
  }

  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  if (!viewport) {
    return GetConfiguredPanelWidth(effective_panel);
  }

  return GetClampedPanelWidth(effective_panel, viewport->WorkSize.x);
}

void RightDrawerManager::SetDrawerWidth(PanelType type, float width) {
  if (type == PanelType::kNone) {
    return;
  }
  float viewport_width = 0.0f;
  if (const ImGuiViewport* viewport = ImGui::GetMainViewport()) {
    viewport_width = viewport->WorkSize.x;
  }
  if (viewport_width <= 0.0f && ImGui::GetCurrentContext()) {
    viewport_width = ImGui::GetIO().DisplaySize.x;
  }
  const float clamped =
      GetClampedPanelWidthForValue(type, viewport_width, width);

  if (std::abs(shared_width_ - clamped) < 0.5f) {
    return;
  }
  shared_width_ = clamped;
#if !defined(NDEBUG)
  LOG_INFO("RightDrawerManager",
           "SetDrawerWidth type=%d requested=%.1f clamped=%.1f",
           static_cast<int>(type), width, clamped);
#endif
  NotifyPanelWidthChanged(type, shared_width_);
}

void RightDrawerManager::ResetDrawerWidths() {
  float default_width =
      GetDefaultDrawerWidth(PanelType::kToolOutput, active_editor_type_);
  for (const DrawerCatalogEntry& entry : GetDrawerCatalog()) {
    default_width = std::max(
        default_width, GetDefaultDrawerWidth(entry.type, active_editor_type_));
  }
  SetDrawerWidth(PanelType::kProject, default_width);
}

float RightDrawerManager::GetDefaultDrawerWidth(PanelType type,
                                                EditorType editor) {
  switch (type) {
    case PanelType::kAgentChat:
      return std::max(gui::UIConfig::kPanelWidthAgentChat, 480.0f);
    case PanelType::kProposals:
      return std::max(gui::UIConfig::kPanelWidthProposals, 440.0f);
    case PanelType::kSettings:
      return std::max(gui::UIConfig::kPanelWidthSettings, 380.0f);
    case PanelType::kHelp:
      return std::max(gui::UIConfig::kPanelWidthHelp, 380.0f);
    case PanelType::kNotifications:
      return std::max(gui::UIConfig::kPanelWidthNotifications, 380.0f);
    case PanelType::kProperties:
      // Property panel can be wider in certain editors.
      if (editor == EditorType::kDungeon) {
        return 440.0f;
      }
      return std::max(gui::UIConfig::kPanelWidthProperties, 400.0f);
    case PanelType::kProject:
      return std::max(gui::UIConfig::kPanelWidthProject, 420.0f);
    case PanelType::kToolOutput:
      return 460.0f;
    default:
      return std::max(gui::UIConfig::kPanelWidthMedium, 380.0f);
  }
}

void RightDrawerManager::SetPanelSizeLimits(PanelType type,
                                            const PanelSizeLimits& limits) {
  if (type == PanelType::kNone) {
    return;
  }
  PanelSizeLimits normalized = limits;
  normalized.min_width =
      std::max(gui::UIConfig::kPanelMinWidthAbsolute, normalized.min_width);
  normalized.max_width_ratio =
      std::clamp(normalized.max_width_ratio, 0.25f, 0.95f);
  panel_size_limits_[PanelTypeKey(type)] = normalized;
}

RightDrawerManager::PanelSizeLimits RightDrawerManager::GetPanelSizeLimits(
    PanelType type) const {
  auto it = panel_size_limits_.find(PanelTypeKey(type));
  if (it != panel_size_limits_.end()) {
    return it->second;
  }

  PanelSizeLimits defaults;
  switch (type) {
    case PanelType::kAgentChat:
      defaults.min_width = gui::UIConfig::kPanelMinWidthAgentChat;
      defaults.max_width_ratio = 0.90f;
      break;
    case PanelType::kProposals:
      defaults.min_width = gui::UIConfig::kPanelMinWidthProposals;
      defaults.max_width_ratio = 0.86f;
      break;
    case PanelType::kSettings:
      defaults.min_width = gui::UIConfig::kPanelMinWidthSettings;
      defaults.max_width_ratio = 0.80f;
      break;
    case PanelType::kHelp:
      defaults.min_width = gui::UIConfig::kPanelMinWidthHelp;
      defaults.max_width_ratio = 0.80f;
      break;
    case PanelType::kNotifications:
      defaults.min_width = gui::UIConfig::kPanelMinWidthNotifications;
      defaults.max_width_ratio = 0.82f;
      break;
    case PanelType::kProperties:
      defaults.min_width = gui::UIConfig::kPanelMinWidthProperties;
      defaults.max_width_ratio = 0.90f;
      break;
    case PanelType::kProject:
      defaults.min_width = gui::UIConfig::kPanelMinWidthProject;
      defaults.max_width_ratio = 0.86f;
      break;
    case PanelType::kToolOutput:
      defaults.min_width = 360.0f;
      defaults.max_width_ratio = 0.88f;
      break;
    case PanelType::kNone:
    default:
      break;
  }
  return defaults;
}

RightDrawerManager::PanelSizeLimits
RightDrawerManager::GetSharedPanelSizeLimits() const {
  PanelSizeLimits shared{
      .min_width = gui::UIConfig::kPanelMinWidthAbsolute,
      .max_width_ratio = 0.95f,
  };
  const auto fold = [this, &shared](PanelType type) {
    const PanelSizeLimits limits = GetPanelSizeLimits(type);
    shared.min_width = std::max(shared.min_width, limits.min_width);
    shared.max_width_ratio =
        std::min(shared.max_width_ratio, limits.max_width_ratio);
  };
  for (const DrawerCatalogEntry& entry : GetDrawerCatalog()) {
    fold(entry.type);
  }
  fold(PanelType::kToolOutput);
  return shared;
}

float RightDrawerManager::GetConfiguredPanelWidth(PanelType type) const {
  return type == PanelType::kNone ? 0.0f : shared_width_;
}

namespace {

float GetDrawerHeaderHeight() {
  return std::max(
      gui::ScaledPx(gui::UIConfig::kPanelHeaderHeight),
      ImGui::GetFrameHeight() + ImGui::GetStyle().FramePadding.y * 2.0f);
}

RightDrawerBounds ComputeRightDrawerBounds(
    RightDrawerManager::PanelType type,
    const RightDrawerManager::PanelSizeLimits& active_limits,
    const RightDrawerManager::PanelSizeLimits& shared_limits, float em,
    float viewport_width, float requested_width_px) {
  (void)type;
  RightDrawerBoundsInput bounds_input;
  bounds_input.em = em;
  bounds_input.viewport_width = viewport_width;
  bounds_input.min_px_floor = active_limits.min_width;
  bounds_input.requested_width_px = requested_width_px;
  bounds_input.min_em = 22.0f;
  bounds_input.preferred_em = 30.0f;
  bounds_input.max_em = 48.0f;
  if (viewport_width > 0.0f) {
    const float ratio = viewport_width < 768.0f
                            ? std::max(0.95f, shared_limits.max_width_ratio)
                            : shared_limits.max_width_ratio;
    bounds_input.max_px_cap = viewport_width * ratio;
  }
  return ChromeLayoutSolver::ResolveRightDrawerBounds(bounds_input);
}

}  // namespace

float RightDrawerManager::GetClampedPanelWidthForValue(PanelType type,
                                                       float viewport_width,
                                                       float width) const {
  if (width <= 0.0f || type == PanelType::kNone) {
    return 0.0f;
  }
  const PanelSizeLimits limits = GetPanelSizeLimits(type);
  const PanelSizeLimits shared_limits = GetSharedPanelSizeLimits();
  const float em = (ImGui::GetCurrentContext() && ImGui::GetFontSize() > 0.0f)
                       ? ImGui::GetFontSize()
                       : 13.0f;
  return ComputeRightDrawerBounds(type, limits, shared_limits, em,
                                  viewport_width, width)
      .clamped_width;
}

float RightDrawerManager::GetClampedPanelWidth(PanelType type,
                                               float viewport_width) const {
  return GetClampedPanelWidthForValue(type, viewport_width,
                                      GetConfiguredPanelWidth(type));
}

void RightDrawerManager::NotifyPanelWidthChanged(PanelType type, float width) {
  if (on_panel_width_changed_) {
    on_panel_width_changed_(type, width);
  }
}

std::unordered_map<std::string, float>
RightDrawerManager::SerializeDrawerWidths() const {
  return {{"right_sidebar.shared", shared_width_}};
}

void RightDrawerManager::RestoreDrawerWidths(
    const std::unordered_map<std::string, float>& widths) {
#if !defined(NDEBUG)
  LOG_INFO("RightDrawerManager",
           "RestoreDrawerWidths: %zu entries from settings", widths.size());
#endif
  if (const auto shared = widths.find("right_sidebar.shared");
      shared != widths.end()) {
    SetDrawerWidth(PanelType::kProject, shared->second);
    return;
  }

  // One-way migration from #260's per-drawer map. Start at the widest
  // context-aware default, then retain any wider user value.
  float migrated =
      GetDefaultDrawerWidth(PanelType::kToolOutput, active_editor_type_);
  for (const DrawerCatalogEntry& entry : GetDrawerCatalog()) {
    migrated = std::max(migrated,
                        GetDefaultDrawerWidth(entry.type, active_editor_type_));
  }
  for (const DrawerCatalogEntry& entry : GetDrawerCatalog()) {
    if (const auto saved = widths.find(PanelTypeKey(entry.type));
        saved != widths.end()) {
      migrated = std::max(migrated, saved->second);
    }
  }
  for (const PanelType legacy_type :
       {PanelType::kProperties, PanelType::kToolOutput}) {
    if (const auto saved = widths.find(PanelTypeKey(legacy_type));
        saved != widths.end()) {
      migrated = std::max(migrated, saved->second);
    }
  }
  SetDrawerWidth(PanelType::kProject, migrated);
}

void RightDrawerManager::Draw() {
  // Nothing to draw if no panel is active and no close animation running
  if (active_panel_ == PanelType::kNone && !closing_) {
    return;
  }

  // Handle Escape key to close panel when no text input or popup owns focus
  if (active_panel_ != PanelType::kNone && !ImGui::GetIO().WantTextInput &&
      !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    CloseDrawer();
    // Don't return — we need to start drawing the close animation this frame
    if (!closing_)
      return;
  }

  const bool animations_enabled = gui::GetAnimator().IsEnabled();
  if (!animations_enabled &&
      (animating_ || panel_animation_ != animation_target_)) {
    panel_animation_ = animation_target_;
    animating_ = false;
    ResetDrawerSpring();
    if (closing_ && animation_target_ == 0.0f) {
      closing_ = false;
      closing_panel_ = PanelType::kNone;
      return;
    }
  }

  // Advance interruptible spring animation with velocity continuity.
  if (animating_ && animations_enabled) {
    SeedDrawerSpringIfNeeded();
    const gui::SpringConfig spring = DrawerSpringConfig();
    const float raw_progress = gui::GetAnimator().AnimateSpring(
        animator_key_, kDrawerSpringAnimId, animation_target_, spring);
    panel_animation_ = std::clamp(raw_progress, 0.0f, 1.0f);
    const float velocity = GetAnimationVelocity();

    if (std::abs(animation_target_ - raw_progress) <= spring.rest_threshold &&
        std::abs(velocity) <= 1e-3f) {
      panel_animation_ = animation_target_;
      animating_ = false;

      // Close animation finished — fully clean up
      if (closing_ && animation_target_ == 0.0f) {
        closing_ = false;
        closing_panel_ = PanelType::kNone;
        return;
      }
    }
  }

  // Determine which panel type to draw content for
  PanelType draw_panel = active_panel_;
  if (draw_panel == PanelType::kNone && closing_) {
    draw_panel = closing_panel_;
  }

  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  const ImVec2 work_pos = viewport ? viewport->WorkPos : ImVec2(0.0f, 0.0f);
  const ImVec2 work_size =
      viewport ? viewport->WorkSize : ImVec2(1280.0f, 720.0f);
  const ImGuiID viewport_id = viewport ? viewport->ID : 0;
  const float viewport_width = work_size.x;
  const float top_inset = gui::LayoutHelpers::GetTopInset();
  const float bottom_safe = gui::LayoutHelpers::GetSafeAreaInsets().bottom;
  const float viewport_height =
      std::max(0.0f, work_size.y - top_inset - bottom_safe);

  // Keep full-width state explicit so drag-resize and animation remain stable.
  const float full_width =
      (draw_panel == PanelType::kNone)
          ? 0.0f
          : GetClampedPanelWidth(draw_panel, viewport_width);
  const float animated_width = full_width * panel_animation_;

  // Overlay scrim + tap-outside / Esc dismiss when ChromeLayoutSolver
  // marks drawers as an overlay (compact widths or crowded desktop).
  bool is_overlay = false;
  if (viewport_width > 0.0f && draw_panel != PanelType::kNone) {
    const auto* activity_bar = ImGui::FindWindowByName("##ActivityBar");
    const auto* side_panel = ImGui::FindWindowByName("##SidePanel");
    ChromeLayoutInput chrome_input;
    chrome_input.viewport = gui::ResolveActiveViewportLayoutState(
        work_size, ImGui::GetFontSize() > 0.0f ? ImGui::GetFontSize() : 13.0f);
    chrome_input.activity_bar_width = (activity_bar && activity_bar->Active)
                                          ? activity_bar->SizeFull.x
                                          : 0.0f;
    chrome_input.left_panel_width =
        (side_panel && side_panel->Active) ? side_panel->SizeFull.x : 0.0f;
    chrome_input.right_drawer_width = full_width;
    chrome_input.right_drawer_budget_width = full_width;
    is_overlay = ChromeLayoutSolver::SolveWorkspaceChrome(chrome_input)
                     .side_panels_overlay;
  }

  if (is_overlay && active_panel_ != PanelType::kNone && !closing_ &&
      panel_animation_ > 0.05f) {
    gui::OverlayScrimOptions scrim_options;
    scrim_options.alpha_multiplier = panel_animation_;
    scrim_options.min_alpha = 0.42f;
    scrim_options.dismiss_on_escape = true;
    scrim_options.viewport_id = viewport_id;
    if (gui::DrawOverlayScrim(
            "##RightDrawerScrim", ImVec2(work_pos.x, work_pos.y + top_inset),
            ImVec2(viewport_width, viewport_height), scrim_options)) {
      CloseDrawer();
    }
  }

  // Use SurfaceContainer for slightly elevated panel background
  ImVec4 panel_bg = gui::GetSurfaceContainerVec4();
  ImVec4 panel_border = gui::GetOutlineVec4();

  ImGuiWindowFlags panel_flags =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking |
      ImGuiWindowFlags_NoNavFocus;

  // Position panel: slides from right edge. At animation=1.0, fully visible.
  // At animation=0.0, fully off-screen to the right.
  float panel_x = work_pos.x + viewport_width - animated_width;
  if (viewport_id != 0) {
    ImGui::SetNextWindowViewport(viewport_id);
  }
  ImGui::SetNextWindowPos(ImVec2(panel_x, work_pos.y + top_inset));
  ImGui::SetNextWindowSize(ImVec2(full_width, viewport_height));

  gui::StyledWindow panel("##RightPanel",
                          {.bg = panel_bg,
                           .border = panel_border,
                           .padding = ImVec2(0.0f, 0.0f),
                           .border_size = 0.0f},
                          nullptr, panel_flags);
  if (panel) {
    const char* panel_title = GetPanelTypeName(draw_panel);
    const char* panel_icon = GetPanelTypeIcon(draw_panel);
    if (draw_panel == PanelType::kToolOutput && !tool_output_title_.empty()) {
      panel_title = tool_output_title_.c_str();
    }
    // Draw enhanced panel header and navigation strip
    DrawPanelHeader(draw_panel, panel_title, panel_icon);
    DrawDrawerNavStrip(draw_panel);

    // Place the shared splitter fully inside the left scaled edge BEFORE
    // BeginContentChild so the child scroll region never steals drag hits.
    const float handle_width = gui::ScaledPx(gui::UIConfig::kSplitterWidth);
    if (!closing_ && active_panel_ != PanelType::kNone) {
      const ImVec2 win_pos = ImGui::GetWindowPos();
      const float win_height = ImGui::GetWindowHeight();
      const float em =
          (ImGui::GetFontSize() > 0.0f) ? ImGui::GetFontSize() : 13.0f;
      const RightDrawerBounds width_bounds = ComputeRightDrawerBounds(
          draw_panel, GetPanelSizeLimits(draw_panel),
          GetSharedPanelSizeLimits(), em, viewport_width, shared_width_);
      float splitter_width_val = width_bounds.clamped_width;
      gui::VerticalPanelSplitterOptions splitter_opts;
      splitter_opts.width = handle_width;
      splitter_opts.invert_delta = true;
      splitter_opts.draw_line_at_edge = true;
      splitter_opts.edge_line_x_offset = 0.0f;
      splitter_opts.restore_cursor = true;
      const gui::PanelSplitterResult split_res =
          gui::DrawVerticalPanelSplitterAt(
              "##RightPanelResizeHandle", win_pos, win_height,
              &splitter_width_val, width_bounds.min_width,
              width_bounds.max_width, splitter_opts);
      if (split_res.reset_requested) {
        ResetDrawerWidths();
      } else if (split_res.dragging) {
        SetDrawerWidth(active_panel_, splitter_width_val);
      }
    }

    // Reserve the 6px left resize strip so child content does not collide.
    ImGui::SetCursorPosX(handle_width);

    // Content area with padding and minimum height so content never collapses
    gui::StyleVarGuard content_padding(
        ImGuiStyleVar_WindowPadding,
        gui::ScaledSize(gui::UIConfig::kPanelPaddingLarge,
                        gui::UIConfig::kPanelPaddingMedium));
    const bool panel_content_open = gui::LayoutHelpers::BeginContentChild(
        "##PanelContent", ImVec2(0.0f, gui::UIConfig::kContentMinHeightList),
        ImGuiChildFlags_AlwaysUseWindowPadding);
    if (panel_content_open) {
      switch (draw_panel) {
        case PanelType::kAgentChat:
          DrawAgentChatPanel();
          break;
        case PanelType::kProposals:
          DrawProposalsPanel();
          break;
        case PanelType::kSettings:
          DrawSettingsPanel();
          break;
        case PanelType::kHelp:
          DrawHelpPanel();
          break;
        case PanelType::kNotifications:
          DrawNotificationsPanel();
          break;
        case PanelType::kProperties:
          DrawPropertiesPanel();
          break;
        case PanelType::kProject:
          DrawProjectPanel();
          break;
        case PanelType::kToolOutput:
          DrawToolOutputPanel();
          break;
        default:
          break;
      }
    }
    gui::LayoutHelpers::EndContentChild();
  }
}

void RightDrawerManager::DrawHeaderContextBadge(PanelType type,
                                                float available_width) {
  switch (type) {
    case PanelType::kAgentChat: {
      if (agent_ui_ && agent_ui_->IsAvailable()) {
        const bool busy = agent_ui_->IsRunnerBusy();
        const std::string badge = busy ? std::string("Running...")
                                       : std::string(AgentAutonomyModeLabel(
                                             agent_ui_->autonomy_mode()));
        const ImVec2 text_sz = ImGui::CalcTextSize(badge.c_str());
        const float pad_x = gui::ScaledPx(5.0f);
        const float pad_y = gui::ScaledPx(1.0f);
        const float badge_w = text_sz.x + pad_x * 2.0f;
        if (badge_w <= available_width) {
          const float badge_h = text_sz.y + pad_y * 2.0f;
          const ImVec2 p = ImGui::GetCursorScreenPos();
          ImDrawList* dl = ImGui::GetWindowDrawList();
          const ImVec4 bg = busy ? gui::GetPrimaryVec4()
                                 : gui::GetSurfaceContainerHighestVec4();
          const ImVec4 fg =
              busy ? gui::GetOnPrimaryVec4() : gui::GetPrimaryVec4();
          dl->AddRectFilled(p, ImVec2(p.x + badge_w, p.y + badge_h),
                            ImGui::GetColorU32(bg), gui::ScaledPx(4.0f));
          dl->AddText(ImVec2(p.x + pad_x, p.y + pad_y), ImGui::GetColorU32(fg),
                      badge.c_str());
          ImGui::Dummy(ImVec2(badge_w, badge_h));
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", busy ? "Agent turn is currently running"
                                         : AgentAutonomyModeDescription(
                                               agent_ui_->autonomy_mode()));
          }
        }
      }
      break;
    }
    case PanelType::kNotifications: {
      if (toast_manager_) {
        const size_t unread = toast_manager_->GetUnreadCount();
        if (unread > 0) {
          const std::string badge = absl::StrFormat("%zu", unread);
          const ImVec2 badge_size = ImGui::CalcTextSize(badge.c_str());
          const float pad_x = gui::ScaledPx(5.0f);
          const float pad_y = gui::ScaledPx(1.0f);
          const float badge_w = badge_size.x + pad_x * 2.0f;
          if (badge_w > available_width) {
            break;
          }
          const float badge_h = ImGui::GetTextLineHeight() + pad_y * 2.0f;
          const ImVec2 p = ImGui::GetCursorScreenPos();
          ImDrawList* dl = ImGui::GetWindowDrawList();
          dl->AddRectFilled(p, ImVec2(p.x + badge_w, p.y + badge_h),
                            ImGui::GetColorU32(gui::GetPrimaryVec4()),
                            gui::ScaledPx(4.0f));
          dl->AddText(ImVec2(p.x + pad_x, p.y + pad_y),
                      ImGui::GetColorU32(gui::GetOnPrimaryVec4()),
                      badge.c_str());
          ImGui::Dummy(ImVec2(badge_w, badge_h));
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(tr("%zu unread notifications"), unread);
          }
        }
      }
      break;
    }
    case PanelType::kProperties: {
      if (properties_locked_ &&
          ImGui::CalcTextSize(ICON_MD_LOCK).x <= available_width) {
        gui::ColoredText(ICON_MD_LOCK, gui::GetWarningVec4());
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("%s", tr("Selection Locked"));
        }
      }
      break;
    }
    case PanelType::kHelp: {
      const char* editor_name =
          ResolveEditorDisplayInfo(active_editor_type_).badge_name;
      if (editor_name) {
        const ImVec4 tag_bg = gui::GetSurfaceContainerHighestVec4();
        const ImVec2 text_sz = ImGui::CalcTextSize(editor_name);
        const float pad = gui::ScaledPx(5.0f);
        const float pad_y = gui::ScaledPx(1.0f);
        if (text_sz.x + pad * 2.0f > available_width) {
          break;
        }
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p,
                          ImVec2(p.x + text_sz.x + pad * 2.0f,
                                 p.y + text_sz.y + pad_y * 2.0f),
                          ImGui::GetColorU32(tag_bg), gui::ScaledPx(4.0f));
        dl->AddText(ImVec2(p.x + pad, p.y + pad_y),
                    ImGui::GetColorU32(gui::GetPrimaryVec4()), editor_name);
        ImGui::Dummy(ImVec2(text_sz.x + pad * 2.0f, text_sz.y + pad_y * 2.0f));
      }
      break;
    }
    default:
      break;
  }
}

void RightDrawerManager::DrawHeaderActions(PanelType type [[maybe_unused]]) {
  // Panel-specific actions are handled inline within DrawPanelHeader.
}

void RightDrawerManager::DrawPanelHeader(PanelType type, const char* title,
                                         const char* icon) {
  const float header_height = GetDrawerHeaderHeight();
  const float padding = gui::ScaledPx(gui::UIConfig::kPanelPaddingLarge);

  // Keep the header on the drawer surface; the navigation divider supplies
  // separation without another outlined region around the title.
  ImVec2 header_min = ImGui::GetCursorScreenPos();

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  // Match the title's text color rather than introducing a separate accent.
  const float icon_chip_size =
      std::max(gui::ScaledPx(24.0f), ImGui::GetFrameHeight());
  const float chip_y = header_min.y + (header_height - icon_chip_size) * 0.5f;
  ImVec2 chip_min(header_min.x + padding, chip_y);
  const ImVec2 icon_sz = ImGui::CalcTextSize(icon);
  draw_list->AddText(ImVec2(chip_min.x + (icon_chip_size - icon_sz.x) * 0.5f,
                            chip_min.y + (icon_chip_size - icon_sz.y) * 0.5f),
                     ImGui::GetColorU32(gui::GetTextPrimaryVec4()), icon);

  // Reserve fixed chrome width so title truncation stays stable as badges /
  // panel actions appear. Layout (right → left): close, then panel actions.
  const ImVec2 chrome_btn_size(icon_chip_size, icon_chip_size);
  const float chrome_gap = gui::ScaledPx(4.0f);
  int chrome_button_count = 1;  // close
  if (type == PanelType::kProperties) {
    chrome_button_count += 1;
  } else if (type == PanelType::kNotifications) {
    if (toast_manager_) {
      chrome_button_count += 2;
    }
  } else if (type == PanelType::kToolOutput) {
    if (!tool_output_content_.empty()) {
      chrome_button_count += (agent_ui_ != nullptr ? 2 : 1);
    }
  } else if (type == PanelType::kHelp) {
    chrome_button_count += 1;
  }
  const float chrome_reserve =
      chrome_button_count * chrome_btn_size.x +
      std::max(0, chrome_button_count - 1) * chrome_gap + padding;

  // Title: truncate into the remaining space so drawer width no longer breathes
  // when chrome buttons appear/disappear.
  const float title_x = padding + icon_chip_size + gui::ScaledPx(6.0f);
  const float title_y = ImGui::GetCursorPosY() +
                        (header_height - ImGui::GetTextLineHeight()) * 0.5f;
  ImGui::SetCursorPos(ImVec2(title_x, title_y));
  const float title_max_x = std::max(
      title_x, ImGui::GetWindowWidth() - chrome_reserve - gui::ScaledPx(8.0f));
  const float title_avail = std::max(0.0f, title_max_x - title_x);
  ImVec2 title_size = ImGui::CalcTextSize(title);
  const ImVec2 text_min = ImGui::GetCursorScreenPos();
  const ImVec2 text_max =
      ImVec2(text_min.x + title_avail, text_min.y + ImGui::GetTextLineHeight());
  ImGui::RenderTextEllipsis(draw_list, text_min, text_max, text_max.x, title,
                            nullptr, &title_size);
  const float drawn_title_w = std::min(title_size.x, title_avail);
  ImGui::Dummy(ImVec2(drawn_title_w, ImGui::GetTextLineHeight()));
  if (title_size.x > title_avail && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", title);
  }

  // Dummy() advances to the next line and resets cursor X. Measure from the
  // title's right edge instead, then require the complete badge to fit.
  const float badge_gap = gui::ScaledPx(6.0f);
  const float badge_x = title_x + drawn_title_w + badge_gap;
  if (badge_x < title_max_x) {
    ImGui::SameLine(0.0f, badge_gap);
    DrawHeaderContextBadge(type, title_max_x - badge_x);
  }

  // Right-aligned chrome buttons (right → left)
  const float btn_y = header_min.y + (header_height - chrome_btn_size.y) * 0.5f;
  float current_x = ImGui::GetWindowWidth() - chrome_btn_size.x - padding;

  // 1. Close Button
  ImGui::SetCursorScreenPos(ImVec2(header_min.x + current_x, btn_y));
  if (gui::TransparentIconButton(ICON_MD_CLOSE, chrome_btn_size,
                                 "Close Drawer (Esc)", false, ImVec4{},
                                 "right_sidebar", "close_panel")) {
    CloseDrawer();
  }

  // Panel-specific quick actions
  if (type == PanelType::kProperties) {
    current_x -= (chrome_btn_size.x + chrome_gap);
    ImGui::SetCursorScreenPos(ImVec2(header_min.x + current_x, btn_y));
    if (gui::TransparentIconButton(
            properties_locked_ ? ICON_MD_LOCK : ICON_MD_LOCK_OPEN,
            chrome_btn_size,
            properties_locked_ ? "Unlock Selection" : "Lock Selection",
            properties_locked_, ImVec4{}, "right_sidebar", "lock_selection")) {
      properties_locked_ = !properties_locked_;
    }
  } else if (type == PanelType::kNotifications) {
    if (toast_manager_) {
      const bool has_history = !toast_manager_->GetHistory().empty();
      const bool has_unread = toast_manager_->GetUnreadCount() > 0;
      current_x -= (chrome_btn_size.x + chrome_gap);
      ImGui::SetCursorScreenPos(ImVec2(header_min.x + current_x, btn_y));
      {
        gui::DisabledScope clear_disabled(!has_history);
        if (gui::TransparentIconButton(ICON_MD_DELETE_SWEEP, chrome_btn_size,
                                       "Clear All Notifications", false,
                                       ImVec4{}, "right_sidebar",
                                       "notif_clear_all")) {
          toast_manager_->ClearHistory();
        }
      }
      current_x -= (chrome_btn_size.x + chrome_gap);
      ImGui::SetCursorScreenPos(ImVec2(header_min.x + current_x, btn_y));
      {
        gui::DisabledScope read_disabled(!has_unread);
        if (gui::TransparentIconButton(ICON_MD_DONE_ALL, chrome_btn_size,
                                       "Mark All Read", false, ImVec4{},
                                       "right_sidebar", "notif_mark_read")) {
          toast_manager_->MarkAllRead();
        }
      }
    }
  } else if (type == PanelType::kToolOutput) {
    if (!tool_output_content_.empty()) {
      current_x -= (chrome_btn_size.x + chrome_gap);
      ImGui::SetCursorScreenPos(ImVec2(header_min.x + current_x, btn_y));
      if (gui::TransparentIconButton(ICON_MD_CONTENT_COPY, chrome_btn_size,
                                     "Copy Output", false, ImVec4{},
                                     "right_sidebar", "tool_copy_out")) {
        ImGui::SetClipboardText(tool_output_content_.c_str());
      }
      if (agent_ui_ != nullptr) {
        current_x -= (chrome_btn_size.x + chrome_gap);
        ImGui::SetCursorScreenPos(ImVec2(header_min.x + current_x, btn_y));
        if (gui::TransparentIconButton(
                ICON_MD_SMART_TOY, chrome_btn_size, "Send Output to AI Agent",
                false, ImVec4{}, "right_sidebar", "tool_send_agent")) {
          SendToolOutputToAgent();
        }
      }
    }
  } else if (type == PanelType::kHelp) {
    current_x -= (chrome_btn_size.x + chrome_gap);
    ImGui::SetCursorScreenPos(ImVec2(header_min.x + current_x, btn_y));
    if (gui::TransparentIconButton(ICON_MD_OPEN_IN_NEW, chrome_btn_size,
                                   "Open Online Documentation", false, ImVec4{},
                                   "right_sidebar", "help_open_docs")) {
      gui::OpenUrl("https://github.com/scawful/yaze/wiki");
    }
  }

  ImGui::SetCursorPosY(header_height);
}

void RightDrawerManager::DrawDrawerNavStrip(PanelType current_panel) {
  const float tab_h = std::max(gui::ScaledPx(24.0f), ImGui::GetFrameHeight());
  const float padding = std::clamp(gui::LayoutHelpers::GetStandardSpacing(),
                                   gui::ScaledPx(4.0f), gui::ScaledPx(8.0f));
  const float left_inset =
      std::max(padding, gui::ScaledPx(gui::UIConfig::kSplitterWidth));
  const float gap = std::max(gui::ScaledPx(2.0f), padding * 0.5f);
  const float nav_height = tab_h + padding * 2.0f;

  const ImVec2 nav_min = ImGui::GetCursorScreenPos();
  const ImVec2 nav_max =
      ImVec2(nav_min.x + ImGui::GetWindowWidth(), nav_min.y + nav_height);

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  draw_list->AddRectFilled(nav_min, nav_max,
                           ImGui::GetColorU32(gui::GetSurfaceContainerVec4()));
  draw_list->AddLineH(nav_min.x, nav_max.x, nav_max.y,
                      ImGui::GetColorU32(gui::GetOutlineVec4()));

  const auto catalog = GetDrawerCatalog();
  const size_t count = catalog.size();
  if (count == 0) {
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + nav_height + 4.0f);
    return;
  }

  const float avail_w =
      std::max(1.0f, ImGui::GetWindowWidth() - left_inset - padding);
  const float tab_y = nav_min.y + (nav_height - tab_h) * 0.5f;
  std::vector<float> labeled_widths;
  labeled_widths.reserve(count);
  float labeled_total = gap * static_cast<float>(count - 1);
  for (const DrawerCatalogEntry& entry : catalog) {
    const std::string label = absl::StrFormat("%s %s", entry.icon, entry.name);
    const float width =
        std::max(tab_h, ImGui::CalcTextSize(label.c_str()).x + padding * 2.0f);
    labeled_widths.push_back(width);
    labeled_total += width;
  }
  const bool show_labels = labeled_total <= avail_w;
  const float extra_per_tab =
      show_labels ? std::max(0.0f, (avail_w - labeled_total) / count) : 0.0f;
  const float compact_tab_w =
      std::max(tab_h, std::floor((avail_w - (count - 1) * gap) / count));
  float tab_x = nav_min.x + left_inset;

  for (size_t i = 0; i < count; ++i) {
    const DrawerCatalogEntry& entry = catalog[i];
    const bool is_active = (current_panel == entry.type);
    const float tab_w =
        show_labels ? labeled_widths[i] + extra_per_tab : compact_tab_w;

    const ImVec2 tab_rect_min(tab_x, tab_y);
    const ImVec2 tab_rect_max(tab_x + tab_w, tab_y + tab_h);

    ImGui::SetCursorScreenPos(tab_rect_min);
    const std::string tab_id = absl::StrFormat("##drawer_nav_%zu_%s", i,
                                               entry.name ? entry.name : "x");
    if (ImGui::InvisibleButton(tab_id.c_str(), ImVec2(tab_w, tab_h))) {
      if (!is_active) {
        OpenDrawer(entry.type);
      }
    }
    const bool hovered = ImGui::IsItemHovered();

    if (is_active) {
      ImVec4 active_bg = gui::GetPrimaryVec4();
      active_bg.w = hovered ? 0.24f : 0.16f;
      draw_list->AddRectFilled(tab_rect_min, tab_rect_max,
                               ImGui::GetColorU32(active_bg),
                               gui::ScaledPx(4.0f));
      draw_list->AddLine(
          ImVec2(tab_rect_min.x + gui::ScaledPx(3.0f), tab_rect_max.y - 1.0f),
          ImVec2(tab_rect_max.x - gui::ScaledPx(3.0f), tab_rect_max.y - 1.0f),
          ImGui::GetColorU32(gui::GetPrimaryVec4()), gui::ScaledPx(2.0f));
    } else if (hovered) {
      draw_list->AddRectFilled(
          tab_rect_min, tab_rect_max,
          ImGui::GetColorU32(gui::GetSurfaceContainerHighVec4()),
          gui::ScaledPx(4.0f));
    }

    const std::string tab_label =
        show_labels ? absl::StrFormat("%s %s", entry.icon, entry.name)
                    : std::string(entry.icon);
    const ImVec2 label_size = ImGui::CalcTextSize(tab_label.c_str());
    const ImVec2 label_pos(tab_rect_min.x + (tab_w - label_size.x) * 0.5f,
                           tab_rect_min.y + (tab_h - label_size.y) * 0.5f);
    const ImVec4 icon_col = is_active ? gui::GetPrimaryVec4()
                                      : (hovered ? gui::GetTextPrimaryVec4()
                                                 : gui::GetTextSecondaryVec4());
    draw_list->AddText(label_pos, ImGui::GetColorU32(icon_col),
                       tab_label.c_str());

    // Unread badge dot on Notifications tab
    if (entry.type == PanelType::kNotifications && toast_manager_ &&
        toast_manager_->GetUnreadCount() > 0) {
      const float dot_r = gui::ScaledPx(3.0f);
      draw_list->AddCircleFilled(
          ImVec2(tab_rect_max.x - dot_r - 1.0f, tab_rect_min.y + dot_r + 1.0f),
          dot_r, ImGui::GetColorU32(gui::GetPrimaryVec4()));
    }

    // Pending proposals badge on Proposals tab
    if (entry.type == PanelType::kProposals && proposal_inbox_panel_ &&
        proposal_inbox_panel_->pending_count() > 0) {
      const std::string count =
          absl::StrFormat("%d", proposal_inbox_panel_->pending_count());
      const ImVec2 count_sz = ImGui::CalcTextSize(count.c_str());
      const float badge_pad = gui::ScaledPx(3.0f);
      const float badge_w =
          std::max(count_sz.x + badge_pad * 2.0f, gui::ScaledPx(12.0f));
      const float badge_h = count_sz.y + badge_pad;
      const ImVec2 badge_min(tab_rect_max.x - badge_w - gui::ScaledPx(1.0f),
                             tab_rect_min.y + gui::ScaledPx(1.0f));
      draw_list->AddRectFilled(
          badge_min, ImVec2(badge_min.x + badge_w, badge_min.y + badge_h),
          ImGui::GetColorU32(gui::GetPrimaryVec4()), gui::ScaledPx(6.0f));
      draw_list->AddText(ImVec2(badge_min.x + (badge_w - count_sz.x) * 0.5f,
                                badge_min.y + (badge_h - count_sz.y) * 0.5f),
                         ImGui::GetColorU32(gui::GetOnPrimaryVec4()),
                         count.c_str());
    }

    if (hovered) {
      std::string tip = entry.name ? entry.name : "";
      std::string sc;
      if (entry.shortcut_action && entry.shortcut_action[0] != '\0') {
        sc = GetShortcutLabel(entry.shortcut_action, "");
      }
      if ((sc.empty() || sc == "Unassigned") &&
          entry.type == PanelType::kNotifications) {
        sc = GetShortcutLabel("View: Toggle Notifications", "");
      } else if ((sc.empty() || sc == "Unassigned") &&
                 entry.type == PanelType::kSettings) {
        sc = GetShortcutLabel(
            absl::StrFormat("switch.%d",
                            static_cast<int>(EditorType::kSettings)),
            gui::FormatCtrlShortcut(ImGuiKey_Comma));
      }
      if (!sc.empty() && sc != "Unassigned") {
        tip = absl::StrFormat("%s (%s)", entry.name, sc.c_str());
      }
      ImGui::SetTooltip("%s", tip.c_str());
    }
    tab_x += tab_w + gap;
  }

  // Advance cursor past the nav strip + small gap
  const float header_height = GetDrawerHeaderHeight();
  ImGui::SetCursorPosY(header_height + nav_height + gui::ScaledPx(4.0f));
}

// =============================================================================
// Panel Styling Helpers
// =============================================================================

bool RightDrawerManager::BeginPanelSection(const char* label, const char* icon,
                                           bool default_open) {
  gui::StyleColorGuard section_colors({
      {ImGuiCol_Header, gui::GetSurfaceContainerHighVec4()},
      {ImGuiCol_HeaderHovered, gui::GetSurfaceContainerHighestVec4()},
      {ImGuiCol_HeaderActive, gui::GetSurfaceContainerHighestVec4()},
  });
  gui::StyleVarGuard section_vars({
      {ImGuiStyleVar_FramePadding, gui::ScaledSize(8.0f, 6.0f)},
      {ImGuiStyleVar_FrameRounding, gui::ScaledPx(4.0f)},
  });

  // Build header text with icon if provided
  std::string header_text;
  if (icon) {
    header_text = std::string(icon) + "  " + label;
  } else {
    header_text = label;
  }

  ImGuiTreeNodeFlags flags =
      ImGuiTreeNodeFlags_Framed | ImGuiTreeNodeFlags_SpanAvailWidth |
      ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_FramePadding;
  if (default_open) {
    flags |= ImGuiTreeNodeFlags_DefaultOpen;
  }

  bool is_open = ImGui::TreeNodeEx(header_text.c_str(), flags);

  if (is_open) {
    ImGui::Spacing();
    ImGui::Indent(gui::ScaledPx(4.0f));
  }

  return is_open;
}

void RightDrawerManager::EndPanelSection() {
  ImGui::Unindent(gui::ScaledPx(4.0f));
  ImGui::TreePop();
  ImGui::Spacing();
}

void RightDrawerManager::DrawPanelDivider() {
  ImGui::Spacing();
  {
    gui::StyleColorGuard sep_color(ImGuiCol_Separator, gui::GetOutlineVec4());
    ImGui::Separator();
  }
  ImGui::Spacing();
}

void RightDrawerManager::DrawPanelLabel(const char* label) {
  gui::ColoredText(label, gui::GetTextSecondaryVec4());
}

void RightDrawerManager::DrawPanelValue(const char* label, const char* value) {
  gui::ColoredTextF(gui::GetTextSecondaryVec4(), "%s:", label);
  ImGui::SameLine();
  gui::TextWrapScope wrap_scope(0.0f);
  ImGui::TextWrapped("%s", value);
}

void RightDrawerManager::DrawPanelDescription(const char* text) {
  gui::StyleColorGuard desc_color(ImGuiCol_Text, gui::GetTextDisabledVec4());
  gui::TextWrapScope wrap_scope(ImGui::GetContentRegionAvail().x);
  ImGui::TextWrapped("%s", text);
}

std::string RightDrawerManager::GetShortcutLabel(
    const std::string& action, const std::string& fallback) const {
  if (!shortcut_manager_) {
    return fallback;
  }

  const Shortcut* shortcut = shortcut_manager_->FindShortcut(action);
  if (!shortcut) {
    return fallback;
  }
  if (shortcut->keys.empty()) {
    return "Unassigned";
  }

  return PrintShortcut(shortcut->keys);
}

void RightDrawerManager::DrawShortcutRow(const std::string& action,
                                         const char* description,
                                         const std::string& fallback) {
  std::string label = GetShortcutLabel(action, fallback);
  DrawPanelValue(label.c_str(), description);
}

// =============================================================================
// Panel Content Drawing
// =============================================================================

void RightDrawerManager::DrawAgentChatPanel() {
  if (agent_ui_ && agent_ui_->IsAvailable() &&
      agent_ui_->DrawEmbeddedRunner()) {
    return;
  }
  gui::EmptyStateOptions opts;
  opts.icon = ICON_MD_SMART_TOY;
  opts.title = "Agent Runner Unavailable";
  opts.detail =
      "Agent Runner is disabled in this build configuration. "
      "Review boards and live proposals remain available.";
  opts.compact = true;
  gui::DrawEmptyState(opts);
}

bool RightDrawerManager::DrawAgentQuickActions() {
  return false;
}

void RightDrawerManager::DrawProposalsPanel() {
  if (proposal_drawer_ && rom_) {
    proposal_drawer_->SetRom(rom_);
  }

  if (proposal_inbox_panel_) {
    proposal_inbox_panel_->DrawCompactDrawer(open_proposal_inbox_cb_);
    if (proposal_drawer_ &&
        proposal_drawer_->HasActiveProposalsOrPendingAction()) {
      ImGui::Separator();
      if (ImGui::CollapsingHeader("Legacy Sandbox Proposals",
                                  ImGuiTreeNodeFlags_DefaultOpen)) {
        proposal_drawer_->DrawContent();
      }
    }
    return;
  }

  if (agent_ui_ && agent_ui_->IsAvailable()) {
    const bool has_legacy =
        proposal_drawer_ &&
        proposal_drawer_->HasActiveProposalsOrPendingAction();
    if (!has_legacy) {
      agent_ui_->DrawEmbeddedInbox();
      return;
    }

    const float avail_y = std::max(0.0f, ImGui::GetContentRegionAvail().y);
    const float inbox_h = std::clamp(avail_y * 0.55f, gui::ScaledPx(160.0f),
                                     gui::ScaledPx(360.0f));
    ImGui::BeginChild("##UnifiedProposalsDrawerInbox", ImVec2(0.0f, inbox_h),
                      false);
    agent_ui_->DrawEmbeddedInbox();
    ImGui::EndChild();

    ImGui::Separator();
    if (ImGui::CollapsingHeader("Legacy Sandbox Proposals",
                                ImGuiTreeNodeFlags_DefaultOpen)) {
      proposal_drawer_->DrawContent();
    }
    return;
  }

  if (proposal_drawer_) {
    proposal_drawer_->DrawContent();
  } else {
    gui::EmptyStateOptions opts;
    opts.icon = ICON_MD_DESCRIPTION;
    opts.title = "Proposals Not Available";
    opts.detail = "";
    opts.compact = true;
    gui::DrawEmptyState(opts);
  }
}

void RightDrawerManager::DrawSettingsPanel() {
  if (!settings_panel_ && settings_panel_provider_) {
    settings_panel_ = settings_panel_provider_();
  }
  if (settings_panel_) {
    // Draw settings inline (no card windows)
    settings_panel_->Draw();
  } else {
    gui::EmptyStateOptions opts;
    opts.icon = ICON_MD_SETTINGS;
    opts.title = "Settings Unavailable";
    opts.detail = "";
    opts.compact = true;
    gui::DrawEmptyState(opts);
  }
}

void RightDrawerManager::DrawHelpPanel() {
  // Context-aware editor header
  DrawEditorContextHeader();

  // Keyboard Shortcuts section (editor-specific shortcuts open, global tucked)
  if (BeginPanelSection("Keyboard Shortcuts", ICON_MD_KEYBOARD, true)) {
    DrawEditorSpecificShortcuts();
    ImGui::Spacing();
    if (ImGui::TreeNodeEx(tr("Global Shortcuts"),
                          ImGuiTreeNodeFlags_SpanAvailWidth)) {
      DrawGlobalShortcuts();
      ImGui::TreePop();
    }
    EndPanelSection();
  }

  // Editor-specific help (expanded automatically when an editor is active)
  const bool has_active_editor = active_editor_type_ != EditorType::kUnknown;
  if (BeginPanelSection("Editor Guide", ICON_MD_HELP, has_active_editor)) {
    DrawEditorSpecificHelp();
    EndPanelSection();
  }

  // Quick Actions (collapsed by default)
  if (BeginPanelSection("Quick Actions", ICON_MD_BOLT, false)) {
    DrawQuickActionButtons();
    EndPanelSection();
  }

  // About section (collapsed by default)
  if (BeginPanelSection("About", ICON_MD_INFO, false)) {
    DrawAboutSection();
    EndPanelSection();
  }
}

void RightDrawerManager::DrawEditorContextHeader() {
  const EditorDisplayInfo info = ResolveEditorDisplayInfo(active_editor_type_);

  // Draw context header with editor info
  gui::ColoredTextF(gui::GetPrimaryVec4(), "%s %s Help", info.icon,
                    info.full_name);

  DrawPanelDivider();
}

void RightDrawerManager::DrawGlobalShortcuts() {
  const char* ctrl = gui::GetCtrlDisplayName();
  const char* alt = gui::GetAltDisplayName();
  const float indent = gui::ScaledPx(8.0f);
  ImGui::Indent(indent);
  DrawShortcutRow("Open", "Open ROM", absl::StrFormat("%s+O", ctrl));
  DrawShortcutRow("Save", "Save project and ROM edits",
                  absl::StrFormat("%s+S", ctrl));
  DrawShortcutRow("Save As", "Save ROM As",
                  absl::StrFormat("%s+Shift+S", ctrl));
  DrawShortcutRow("Undo", "Undo", absl::StrFormat("%s+Z", ctrl));
  DrawShortcutRow("Redo", "Redo", absl::StrFormat("%s+Shift+Z", ctrl));
  DrawShortcutRow("Command Palette", "Command Palette",
                  absl::StrFormat("%s+Shift+P", ctrl));
  DrawShortcutRow("Global Search", "Global Search",
                  absl::StrFormat("%s+Shift+K", ctrl));
  DrawShortcutRow("Window Browser", "Window Browser",
                  absl::StrFormat("%s+Shift+B", ctrl));
  DrawShortcutRow("view.toggle_activity_bar", "Toggle Activity Bar",
                  absl::StrFormat("%s+B", ctrl));
  DrawShortcutRow("view.toggle_side_panel", "Toggle Sidebar Panel",
                  absl::StrFormat("%s+%s+E", ctrl, alt));
  DrawShortcutRow("View: Previous Right Drawer", "Previous Right Drawer",
                  absl::StrFormat("%s+%s+[", ctrl, alt));
  DrawShortcutRow("View: Next Right Drawer", "Next Right Drawer",
                  absl::StrFormat("%s+%s+]", ctrl, alt));
  DrawShortcutRow("Show About", "About / Help", "F1");
  DrawPanelValue("Esc", "Close Drawer");
  ImGui::Unindent(indent);
  ImGui::Spacing();
}

void RightDrawerManager::DrawEditorSpecificShortcuts() {
  const char* ctrl = gui::GetCtrlDisplayName();
  const char* alt = gui::GetAltDisplayName();
  const float indent = gui::ScaledPx(8.0f);
  switch (active_editor_type_) {
    case EditorType::kOverworld:
      DrawPanelLabel("Overworld");
      ImGui::Indent(indent);
      DrawPanelValue("1 / 2 / 3", "Select / Paint / Entrances");
      DrawPanelValue(
          absl::StrFormat("%s+1 / %s+2 / %s+3", alt, alt, alt).c_str(),
          "Switch World (LW/DW/SP)");
      DrawPanelValue("Arrow Keys", "Navigate Maps");
      DrawPanelValue("E", "Entity Mode");
      DrawPanelValue("T", "Tile Mode");
      DrawShortcutRow("overworld.brush_toggle", "Toggle brush", "B");
      DrawShortcutRow("overworld.fill", "Fill tool", "F");
      DrawShortcutRow("overworld.next_tile", "Next tile", "]");
      DrawShortcutRow("overworld.prev_tile", "Previous tile", "[");
      DrawPanelValue("Right Click", "Pick Tile");
      ImGui::Unindent(indent);
      break;

    case EditorType::kDungeon:
      DrawPanelLabel("Dungeon");
      ImGui::Indent(indent);
      DrawShortcutRow("dungeon.object.select_tool", "Select tool", "S");
      DrawShortcutRow("dungeon.object.place_tool", "Place tool", "P");
      DrawShortcutRow("dungeon.object.delete_tool", "Delete tool", "D");
      DrawShortcutRow("dungeon.object.copy", "Copy selection",
                      absl::StrFormat("%s+C", ctrl));
      DrawShortcutRow("dungeon.object.paste", "Paste selection",
                      absl::StrFormat("%s+V", ctrl));
      DrawPanelValue(absl::StrFormat("%s+D", ctrl).c_str(), "Duplicate");
      DrawPanelValue(absl::StrFormat("%s+A", ctrl).c_str(), "Select All");
      DrawShortcutRow("dungeon.object.delete", "Delete selection", "Delete");
      DrawPanelValue("Arrow Keys", "Move Object");
      ImGui::Unindent(indent);
      break;

    case EditorType::kGraphics:
      DrawPanelLabel("Graphics");
      ImGui::Indent(indent);
      DrawShortcutRow("graphics.prev_sheet", "Previous sheet", "PageUp");
      DrawShortcutRow("graphics.next_sheet", "Next sheet", "PageDown");
      DrawShortcutRow("graphics.tool.pencil", "Pencil tool", "B");
      DrawShortcutRow("graphics.tool.fill", "Fill tool", "G");
      DrawPanelValue("X", "Swap Primary / Secondary Color");
      DrawPanelValue("Right Click Swatch", "Set Secondary Color");
      DrawPanelValue("0 / + / -", "Reset / Zoom In / Out");
      DrawShortcutRow("graphics.toggle_grid", "Toggle grid",
                      absl::StrFormat("%s+G", ctrl));
      ImGui::Unindent(indent);
      break;

    case EditorType::kPalette:
      DrawPanelLabel("Palette");
      ImGui::Indent(indent);
      DrawPanelValue("Click", "Select Color");
      DrawPanelValue("Double Click", "Edit Color");
      DrawPanelValue(absl::StrFormat("%s+C / %s+V", ctrl, ctrl).c_str(),
                     "Copy / Paste #RRGGBB");
      DrawPanelValue(absl::StrFormat("%s+F", ctrl).c_str(), "Filter Palettes");
      ImGui::Unindent(indent);
      break;

    case EditorType::kMusic:
      DrawPanelLabel("Music");
      ImGui::Indent(indent);
      DrawShortcutRow("music.play_pause", "Play/Pause", "Space");
      DrawShortcutRow("music.stop", "Stop", "Esc");
      DrawShortcutRow("music.speed_up", "Speed up", "+");
      DrawShortcutRow("music.speed_down", "Slow down", "-");
      DrawPanelValue(absl::StrFormat("%s+F", ctrl).c_str(), "Filter Songs");
      DrawPanelValue(absl::StrFormat("%s+Scroll", ctrl).c_str(),
                     "Zoom Piano Roll");
      ImGui::Unindent(indent);
      break;

    case EditorType::kMessage:
      DrawPanelLabel("Message");
      ImGui::Indent(indent);
      DrawPanelValue(absl::StrFormat("%s+F", ctrl).c_str(), "Find Messages");
      DrawPanelValue(absl::StrFormat("%s+G / %s+Shift+G", ctrl, ctrl).c_str(),
                     "Find Next / Previous");
      DrawPanelValue(absl::StrFormat("%s+Enter", ctrl).c_str(),
                     "Insert Line Break");
      DrawPanelValue("Up/Down", "Navigate Messages");
      ImGui::Unindent(indent);
      break;

    case EditorType::kScreen:
      DrawPanelLabel("Screen");
      ImGui::Indent(indent);
      DrawPanelValue(absl::StrFormat("%s+Scroll", ctrl).c_str(), "Zoom Canvas");
      DrawPanelValue("0 / + / -", "Reset 100% / Zoom In / Out");
      ImGui::Unindent(indent);
      break;

    case EditorType::kAssembly:
    case EditorType::kHex:
      DrawPanelLabel(active_editor_type_ == EditorType::kHex ? "Hex Editor"
                                                             : "Assembly");
      ImGui::Indent(indent);
      DrawPanelValue(absl::StrFormat("%s+F", ctrl).c_str(), "Find");
      DrawPanelValue(absl::StrFormat("%s+G / F3", ctrl).c_str(),
                     "Find Next / Prev (Shift)");
      if (active_editor_type_ == EditorType::kHex) {
        DrawPanelValue(absl::StrFormat("%s+L", ctrl).c_str(),
                       "Jump to Address");
      }
      ImGui::Unindent(indent);
      break;

    default:
      DrawPanelLabel("Editor Shortcuts");
      ImGui::Indent(indent);
      {
        gui::StyleColorGuard text_color(ImGuiCol_Text,
                                        gui::GetTextSecondaryVec4());
        ImGui::TextWrapped(tr("Open an editor to inspect its shortcuts."));
      }
      ImGui::Unindent(indent);
      break;
  }
}

void RightDrawerManager::DrawEditorSpecificHelp() {
  switch (active_editor_type_) {
    case EditorType::kOverworld: {
      gui::StyleColorGuard text_color(ImGuiCol_Text,
                                      ImGui::GetStyleColorVec4(ImGuiCol_Text));
      ImGui::Bullet();
      ImGui::TextWrapped(
          tr("Right-click on the map to sample any Tile16 for painting"));
      ImGui::Bullet();
      ImGui::TextWrapped(
          tr("Alt+1/2/3 switches Light World, Dark World, and Special Areas"));
      ImGui::Bullet();
      ImGui::TextWrapped(
          tr("Entity Mode edits entrances, exits, items, sprites, and warps"));
    } break;

    case EditorType::kDungeon: {
      gui::StyleColorGuard text_color(ImGuiCol_Text,
                                      ImGui::GetStyleColorVec4(ImGuiCol_Text));
      ImGui::Bullet();
      ImGui::TextWrapped(
          tr("Drag tabs or pop out rooms to compare multiple rooms across "
             "monitors"));
      ImGui::Bullet();
      ImGui::TextWrapped(tr(
          "Room Header controls palette, blockset, spriteset, and collision"));
      ImGui::Bullet();
      ImGui::TextWrapped(
          tr("Use Custom Collision and Layer toggles in the canvas toolbar"));
    } break;

    case EditorType::kGraphics: {
      gui::StyleColorGuard text_color(ImGuiCol_Text,
                                      ImGui::GetStyleColorVec4(ImGuiCol_Text));
      ImGui::Bullet();
      ImGui::TextWrapped(tr(
          "Right-click palette swatches to set the secondary color; X swaps"));
      ImGui::Bullet();
      ImGui::TextWrapped(tr(
          "Marquee tool supports Cmd/Ctrl+A select-all and Delete to clear"));
      ImGui::Bullet();
      ImGui::TextWrapped(tr(
          "Sheet Browser supports 3bpp/4bpp SNES sheets and Tile16 linkage"));
    } break;

    case EditorType::kPalette: {
      gui::StyleColorGuard text_color(ImGuiCol_Text,
                                      ImGui::GetStyleColorVec4(ImGuiCol_Text));
      ImGui::Bullet();
      ImGui::TextWrapped(tr(
          "Colors use 15-bit SNES BGR555; edits update live across editors"));
      ImGui::Bullet();
      ImGui::TextWrapped(
          tr("Copy/paste #RRGGBB hex codes directly on any selected swatch"));
    } break;

    case EditorType::kMusic: {
      gui::StyleColorGuard text_color(ImGuiCol_Text,
                                      ImGui::GetStyleColorVec4(ImGuiCol_Text));
      ImGui::Bullet();
      ImGui::TextWrapped(
          tr("BRR samples loop on 16-sample boundaries; pitch $1000 = 1.0x"));
      ImGui::Bullet();
      ImGui::TextWrapped(tr(
          "Right-click songs in Song Browser to import or export N-SPC ASM"));
      ImGui::Bullet();
      ImGui::TextWrapped(tr(
          "Instruments use SNES ADSR/GAIN envelopes with live SPC700 preview"));
    } break;

    case EditorType::kMessage: {
      gui::StyleColorGuard text_color(ImGuiCol_Text,
                                      ImGui::GetStyleColorVec4(ImGuiCol_Text));
      ImGui::Bullet();
      ImGui::TextWrapped(
          tr("Dictionary tokens compress automatically; preview reflects font "
             "width"));
      ImGui::Bullet();
      ImGui::TextWrapped(tr(
          "Use Find (Cmd/Ctrl+F) and Next/Prev (Cmd/Ctrl+G) to jump dialogs"));
    } break;

    default: {
      const char* ctrl = gui::GetCtrlDisplayName();
      ImGui::Bullet();
      ImGui::TextWrapped(tr("%s+O opens a ROM or .yaze project"), ctrl);
      ImGui::Bullet();
      ImGui::TextWrapped(tr("%s+Shift+P opens the Command Palette"), ctrl);
      ImGui::Bullet();
      ImGui::TextWrapped(
          tr("Tear off any tab or panel to place editors across multiple "
             "monitors"));
    } break;
  }
}

void RightDrawerManager::DrawQuickActionButtons() {
  const float button_width = ImGui::GetContentRegionAvail().x;

  gui::StyleVarGuard button_vars({
      {ImGuiStyleVar_FramePadding, gui::ScaledSize(10.0f, 7.0f)},
      {ImGuiStyleVar_FrameRounding, gui::ScaledPx(6.0f)},
      {ImGuiStyleVar_FrameBorderSize, 1.0f},
  });

  auto draw_link_button = [&](const char* icon, const char* label,
                              const char* url) {
    gui::StyleColorGuard btn_colors({
        {ImGuiCol_Button, gui::GetSurfaceContainerHighVec4()},
        {ImGuiCol_ButtonHovered, gui::GetSurfaceContainerHighestVec4()},
        {ImGuiCol_Border, gui::GetOutlineVec4()},
    });
    const std::string text =
        absl::StrFormat("%s  %s  " ICON_MD_OPEN_IN_NEW, icon, label);
    if (ImGui::Button(text.c_str(), ImVec2(button_width, 0))) {
      gui::OpenUrl(url);
    }
  };

  draw_link_button(ICON_MD_DESCRIPTION, "Open Documentation",
                   "https://github.com/scawful/yaze/wiki");
  ImGui::Spacing();
  draw_link_button(ICON_MD_BUG_REPORT, "Report Issue",
                   "https://github.com/scawful/yaze/issues/new");
  ImGui::Spacing();
  draw_link_button(ICON_MD_FORUM, "Join Discord",
                   "https://discord.gg/zU5qDm8MZg");
}

void RightDrawerManager::DrawAboutSection() {
  gui::ColoredText("YAZE - Yet Another Zelda3 Editor", gui::GetPrimaryVec4());

  ImGui::Spacing();
  DrawPanelDescription("ALTTP ROM & Project Editor");

  DrawPanelDivider();

  DrawPanelLabel("Credits");
  ImGui::Spacing();
  ImGui::Text(tr("Written by: scawful"));
  ImGui::Text(tr("Special Thanks: Zarby89, JaredBrian"));

  DrawPanelDivider();

  DrawPanelLabel("Links");
  ImGui::Spacing();
  gui::ColoredText(ICON_MD_LINK " github.com/scawful/yaze",
                   gui::GetTextSecondaryVec4());
}

void RightDrawerManager::DrawNotificationsPanel() {
  if (!toast_manager_) {
    gui::EmptyStateOptions opts;
    opts.icon = ICON_MD_NOTIFICATIONS_OFF;
    opts.title = "Notifications Unavailable";
    opts.detail = "";
    opts.compact = true;
    gui::DrawEmptyState(opts);
    return;
  }

  const size_t initial_unread = toast_manager_->GetUnreadCount();
  const bool initial_empty = toast_manager_->GetHistory().empty();

  // Header actions (responsively stacked when drawer is narrow or scaled)
  const float avail = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  const float item_spacing_x = ImGui::GetStyle().ItemSpacing.x;
  const float frame_pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
  const char* mark_label = ICON_MD_DONE_ALL " Mark All Read";
  const char* clear_label = ICON_MD_DELETE_SWEEP " Clear All";
  const float min_btn_w =
      std::max(ImGui::CalcTextSize(mark_label).x + frame_pad_x,
               ImGui::CalcTextSize(clear_label).x + frame_pad_x);
  const bool stack_actions = avail < (min_btn_w * 2.0f + item_spacing_x);
  const float btn_width =
      stack_actions ? avail : std::max(1.0f, (avail - item_spacing_x) * 0.5f);

  {
    gui::StyleColorGuard btn_colors({
        {ImGuiCol_Button, gui::GetSurfaceContainerHighVec4()},
        {ImGuiCol_ButtonHovered, gui::GetSurfaceContainerHighestVec4()},
    });

    {
      gui::DisabledScope read_disabled(initial_unread == 0);
      if (ImGui::Button(mark_label, ImVec2(btn_width, 0))) {
        toast_manager_->MarkAllRead();
      }
    }
    if (!stack_actions) {
      ImGui::SameLine();
    }
    {
      gui::DisabledScope clear_disabled(initial_empty);
      if (ImGui::Button(clear_label, ImVec2(btn_width, 0))) {
        toast_manager_->ClearHistory();
      }
    }
  }

  DrawPanelDivider();

  const auto build_status = ContentRegistry::Context::build_workflow_status();
  const auto run_status = ContentRegistry::Context::run_workflow_status();
  const auto workflow_history = ContentRegistry::Context::workflow_history();
  workflow::WorkflowActionCallbacks workflow_callbacks;
  workflow_callbacks.start_build =
      ContentRegistry::Context::start_build_workflow_callback();
  workflow_callbacks.run_project =
      ContentRegistry::Context::run_project_workflow_callback();
  workflow_callbacks.show_output =
      ContentRegistry::Context::show_workflow_output_callback();
  const auto cancel_build =
      ContentRegistry::Context::cancel_build_workflow_callback();

  if (build_status.visible || run_status.visible || !workflow_history.empty()) {
    const bool workflow_active = build_status.visible || run_status.visible;
    if (BeginPanelSection("Workflow Activity", ICON_MD_BUILD,
                          workflow_active)) {
      if (build_status.visible) {
        DrawWorkflowSummaryCard("Build", ICON_MD_BUILD, build_status,
                                cancel_build);
        ImGui::Spacing();
      }
      if (run_status.visible) {
        DrawWorkflowSummaryCard("Run", ICON_MD_PLAY_ARROW, run_status);
        ImGui::Spacing();
      }
      if (!workflow_history.empty()) {
        DrawPanelLabel("Recent Workflow History");
        const auto preview_entries =
            workflow::SelectWorkflowPreviewEntries(workflow_history, 3);
        for (size_t i = 0; i < preview_entries.size(); ++i) {
          {
            gui::IdScope entry_id(static_cast<int>(i));
            DrawWorkflowPreviewEntry(preview_entries[i], workflow_callbacks);
          }
          if (i + 1 < preview_entries.size()) {
            ImGui::Separator();
          }
        }
        if (workflow_history.size() > preview_entries.size()) {
          ImGui::Spacing();
          ImGui::TextDisabled(
              tr("+%zu more entries available in Workflow Output"),
              workflow_history.size() - preview_entries.size());
          if (workflow_callbacks.show_output) {
            if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW
                                   " View Full History##workflow_view_full")) {
              workflow_callbacks.show_output();
            }
          }
        }
      }
      EndPanelSection();
    }
    DrawPanelDivider();
  }

  // Notification history
  const auto& history = toast_manager_->GetHistory();
  if (history.empty()) {
    gui::EmptyStateOptions opts;
    opts.icon = ICON_MD_INBOX;
    opts.title = "No notifications";
    opts.detail = "Notifications will appear here when actions complete.";
    opts.compact = true;
    gui::DrawEmptyState(opts);
    return;
  }

  // Stats
  const size_t unread_count = toast_manager_->GetUnreadCount();
  if (unread_count > 0) {
    gui::ColoredTextF(gui::GetPrimaryVec4(), "%zu unread", unread_count);
  } else {
    gui::ColoredText("All caught up", gui::GetTextSecondaryVec4());
  }

  ImGui::Spacing();

  // Scrollable notification list (minimum height so list never collapses)
  const bool notification_list_open = gui::LayoutHelpers::BeginContentChild(
      "##NotificationList", ImVec2(0.0f, gui::UIConfig::kContentMinHeightList),
      ImGuiChildFlags_None, ImGuiWindowFlags_AlwaysVerticalScrollbar);
  if (notification_list_open) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    auto now = std::chrono::system_clock::now();

    // Group by time (Today, Yesterday, Older)
    bool shown_today = false;
    bool shown_yesterday = false;
    bool shown_older = false;

    for (const auto& entry : history) {
      auto diff =
          std::chrono::duration_cast<std::chrono::hours>(now - entry.timestamp)
              .count();

      // Time grouping headers
      if (diff < 24 && !shown_today) {
        DrawPanelLabel("Today");
        shown_today = true;
      } else if (diff >= 24 && diff < 48 && !shown_yesterday) {
        ImGui::Spacing();
        DrawPanelLabel("Yesterday");
        shown_yesterday = true;
      } else if (diff >= 48 && !shown_older) {
        ImGui::Spacing();
        DrawPanelLabel("Older");
        shown_older = true;
      }

      // Notification item
      {
        gui::IdScope entry_id(&entry);

        // Icon and color based on type
        const char* icon;
        ImVec4 color;
        switch (entry.type) {
          case ToastType::kSuccess:
            icon = ICON_MD_CHECK_CIRCLE;
            color = gui::ConvertColorToImVec4(theme.success);
            break;
          case ToastType::kWarning:
            icon = ICON_MD_WARNING;
            color = gui::ConvertColorToImVec4(theme.warning);
            break;
          case ToastType::kError:
            icon = ICON_MD_ERROR;
            color = gui::ConvertColorToImVec4(theme.error);
            break;
          default:
            icon = ICON_MD_INFO;
            color = gui::ConvertColorToImVec4(theme.info);
            break;
        }

        // Unread indicator
        if (!entry.read) {
          gui::ColoredText(ICON_MD_FIBER_MANUAL_RECORD, gui::GetPrimaryVec4());
          ImGui::SameLine();
        }

        // Icon
        gui::ColoredTextF(color, "%s", icon);
        ImGui::SameLine();

        // Message
        ImGui::TextWrapped("%s", entry.message.c_str());

        // Timestamp
        auto diff_sec = std::chrono::duration_cast<std::chrono::seconds>(
                            now - entry.timestamp)
                            .count();
        std::string time_str;
        if (diff_sec < 60) {
          time_str = "just now";
        } else if (diff_sec < 3600) {
          time_str = absl::StrFormat("%dm ago", diff_sec / 60);
        } else if (diff_sec < 86400) {
          time_str = absl::StrFormat("%dh ago", diff_sec / 3600);
        } else {
          time_str = absl::StrFormat("%dd ago", diff_sec / 86400);
        }

        gui::ColoredTextF(gui::GetTextDisabledVec4(), "  %s", time_str.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Copy"))) {
          ImGui::SetClipboardText(entry.message.c_str());
        }
      }
      ImGui::Spacing();
    }
  }
  gui::LayoutHelpers::EndContentChild();
}

void RightDrawerManager::DrawPropertiesPanel() {
  if (properties_panel_) {
    properties_panel_->Draw();
  } else {
    gui::DrawEmptyState(gui::EmptyNoSelection(/*compact=*/true));
  }
}

void RightDrawerManager::DrawProjectPanel() {
  if (project_panel_) {
    project_panel_->Draw();
  } else {
    gui::DrawEmptyState(gui::EmptyNoProject(/*compact=*/true));
  }
}

void RightDrawerManager::DrawToolOutputPanel() {
  if (!tool_output_query_.empty()) {
    gui::ColoredText(ICON_MD_TERMINAL " Query", gui::GetPrimaryVec4());
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy")) {
      ImGui::SetClipboardText(tool_output_query_.c_str());
    }
    ImGui::TextWrapped("%s", tool_output_query_.c_str());
    DrawPanelDivider();
  }

  if (tool_output_content_.empty()) {
    gui::EmptyStateOptions opts;
    opts.icon = ICON_MD_TERMINAL;
    opts.title = "No tool output";
    opts.detail =
        "Run a project-graph query from the editor to inspect its output here.";
    opts.compact = true;
    gui::DrawEmptyState(opts);
    return;
  }

  Json parsed;
  const bool has_json = TryParseToolOutputJson(tool_output_content_, &parsed);

  gui::ColoredText(ICON_MD_ACCOUNT_TREE " Result", gui::GetPrimaryVec4());
  if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy Result")) {
    ImGui::SetClipboardText(tool_output_content_.c_str());
  }

  if (has_json) {
    if (BeginPanelSection("Summary", ICON_MD_INFO, true)) {
      {
        gui::IdScope summary_id("summary");
        DrawToolOutputEntryActions(parsed, tool_output_actions_);
        if (!parsed.empty()) {
          ImGui::Spacing();
        }
        DrawJsonObjectFields(parsed);
      }
      EndPanelSection();
    }
    if (parsed.contains("source") && parsed["source"].is_object() &&
        BeginPanelSection("Resolved Source", ICON_MD_CODE, true)) {
      {
        gui::IdScope source_id("resolved_source");
        DrawToolOutputEntryActions(parsed["source"], tool_output_actions_);
        if (!parsed["source"].empty()) {
          ImGui::Spacing();
        }
        DrawJsonObjectFields(parsed["source"]);
      }
      EndPanelSection();
    }
    DrawJsonObjectArraySection("Matching Symbols", parsed["matching_symbols"],
                               tool_output_actions_, /*default_open=*/true);
    DrawJsonObjectArraySection("Sources", parsed["sources"],
                               tool_output_actions_);
    DrawJsonObjectArraySection("Hooks", parsed["hooks"], tool_output_actions_);
    DrawJsonObjectArraySection("Writes", parsed["writes"],
                               tool_output_actions_);
    DrawJsonObjectArraySection("Banks", parsed["banks"], tool_output_actions_);
    DrawJsonObjectArraySection("Symbols", parsed["symbols"],
                               tool_output_actions_);
  }

  if (ImGui::CollapsingHeader(tr("Raw Output"),
                              has_json ? 0 : ImGuiTreeNodeFlags_DefaultOpen)) {
    if (ImGui::BeginChild(
            "##tool_output_result", ImVec2(0.0f, gui::ScaledPx(220.0f)),
            ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar)) {
      ImGui::TextUnformatted(tool_output_content_.c_str());
    }
    ImGui::EndChild();
  }
}

bool RightDrawerManager::DrawSidebarToggleButton() {
  const bool sidebar_open = active_panel_ != PanelType::kNone;
  gui::StyleColorGuard button_colors({
      {ImGuiCol_Button,
       gui::ThemeManager::Get().GetCurrentTheme().button.WithAlpha(0.0f)},
      {ImGuiCol_ButtonHovered, gui::GetSurfaceContainerHighVec4()},
      {ImGuiCol_ButtonActive, gui::GetSurfaceContainerHighestVec4()},
      {ImGuiCol_Text,
       sidebar_open ? gui::GetPrimaryVec4() : gui::GetTextSecondaryVec4()},
  });

  bool interacted = false;
  if (ImGui::SmallButton(ICON_MD_VIEW_SIDEBAR "##RightSidebarToggle")) {
    ToggleLastDrawer();
    interacted = true;
  }
  if (ImGui::IsItemHovered()) {
    const std::string tooltip =
        sidebar_open ? tr("Close Right Sidebar (Esc)")
                     : absl::StrFormat("Open Right Sidebar (%s)",
                                       GetPanelTypeName(last_active_panel_));
    ImGui::SetTooltip("%s", tooltip.c_str());
  }

  return interacted;
}

float RightDrawerManager::GetSidebarToggleWidth() {
  const float frame_padding = ImGui::GetStyle().FramePadding.x;
  const float icon_width = ImGui::CalcTextSize(ICON_MD_VIEW_SIDEBAR).x;
  return icon_width + frame_padding * 2.0f;
}

}  // namespace editor
}  // namespace yaze
