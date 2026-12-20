#include "app/editor/shell/feedback/ui_friction_reporter.h"

#include <algorithm>
#include <cfloat>
#include <fstream>
#include <limits>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "app/editor/editor.h"
#include "app/editor/editor_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#ifdef YAZE_HAS_AGENT_DESK_UI
#include "app/editor/agent/ui/window/agent_runner_panel.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"
#include "app/editor/session_types.h"
#include "app/editor/shell/feedback/scene_proposal.h"
#endif
#include "util/build_identity.h"
#include "util/i18n/tr.h"
#include "util/platform_paths.h"
#include "util/ui_thread_queue.h"
#include "yaze_config.h"

namespace yaze::editor {
namespace {

constexpr char kScenePopup[] = "Report to agent##scene_report";
constexpr char kPopupId[] = "Report UI Friction##ui_friction_report";
// A screenshot that has not arrived by then is reported as missing.
constexpr absl::Duration kScreenshotTimeout = absl::Seconds(3);

void WakeUiLoop() {
  // An idle main loop waits for events; a queued no-op renders the next frame.
  util::UiThreadQueue::Get().Post([]() {});
}

std::optional<UiFrictionReport::HoveredWidget> FindHoveredWidget(
    const ImVec2& mouse, ImGuiID hovered_id) {
  const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
  const gui::WidgetIdRegistry::WidgetInfo* best = nullptr;
  float best_area = std::numeric_limits<float>::max();
  for (const auto& [path, info] : widgets) {
    if (!info.visible || !info.bounds.valid) {
      continue;
    }
    if (hovered_id != 0 && info.imgui_id == hovered_id) {
      best = &info;
      break;
    }
    const auto& b = info.bounds;
    if (mouse.x < b.min_x || mouse.x > b.max_x || mouse.y < b.min_y ||
        mouse.y > b.max_y) {
      continue;
    }
    const float area = (b.max_x - b.min_x) * (b.max_y - b.min_y);
    if (area < best_area) {
      best_area = area;
      best = &info;
    }
  }
  if (best == nullptr) {
    return std::nullopt;
  }
  return UiFrictionReport::HoveredWidget{
      .id = best->full_path,
      .type = best->type,
      .label = best->label,
      .window_name = best->window_name,
      .imgui_id = best->imgui_id,
  };
}

std::string DescribeMouseTarget(const UiFrictionReport& report) {
  if (report.hovered_widget.has_value()) {
    return report.hovered_widget->id;
  }
  if (!report.hovered_window.empty()) {
    return report.hovered_window;
  }
  return tr("nothing (mouse outside yaze)");
}

}  // namespace

UiFrictionReport CollectUiFrictionContext(EditorManager* editor_manager) {
  UiFrictionReport report;
  report.captured_at = absl::Now();
  report.yaze_version = YAZE_VERSION_STRING;
  report.yaze_commit = std::string(util::GetBuildCommit());
  report.theme = gui::ThemeManager::Get().GetCurrentThemeName();
  report.active_editor = "None";

  if (editor_manager != nullptr) {
    const auto& prefs = editor_manager->user_settings().prefs();
    report.interface_scale = prefs.ui_scale;
    report.font_scale = prefs.font_global_scale;
    if (Editor* editor = editor_manager->GetCurrentEditor()) {
      const size_t index = EditorTypeIndex(editor->type());
      if (index < kEditorNames.size()) {
        report.active_editor = kEditorNames[index];
      }
      const EditorContextSnapshot snapshot = editor->BuildContextSnapshot();
      report.editor_context_title = snapshot.title;
      report.editor_context_subtitle = snapshot.subtitle;
    }
    report.open_panels = editor_manager->window_manager().GetVisibleWindowIds(
        editor_manager->GetCurrentSessionId());
    std::sort(report.open_panels.begin(), report.open_panels.end());
  }

  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (ctx != nullptr) {
    const ImGuiIO& io = ImGui::GetIO();
    report.display_width = io.DisplaySize.x;
    report.display_height = io.DisplaySize.y;
    report.framebuffer_scale = io.DisplayFramebufferScale.x;
    if (ImGui::IsMousePosValid(&io.MousePos)) {
      report.mouse_x = io.MousePos.x;
      report.mouse_y = io.MousePos.y;
    }
    if (ImGuiWindow* hovered = ctx->HoveredWindow) {
      report.hovered_window = hovered->Name;
      if (hovered->RootWindow != nullptr) {
        report.hovered_root_window = hovered->RootWindow->Name;
      }
    }
    const ImGuiID hovered_id =
        ctx->HoveredId != 0 ? ctx->HoveredId : ctx->HoveredIdPreviousFrame;
    report.hovered_imgui_id = hovered_id;
    report.hovered_widget = FindHoveredWidget(io.MousePos, hovered_id);
  }
  return report;
}

UiFrictionReporter::UiFrictionReporter(EditorManager* editor_manager,
                                       ToastManager& toasts)
    : editor_manager_(editor_manager), toasts_(toasts) {}

void UiFrictionReporter::Begin() {
  Start(std::nullopt);
}

void UiFrictionReporter::BeginSceneReport(bool unsaved) {
  if (IsBusy() || !editor_manager_ || !editor_manager_->GetCurrentEditor() ||
      ImGui::GetTopMostPopupModal())
    return;
  const auto snapshot =
      editor_manager_->GetCurrentEditor()->BuildContextSnapshot();
  UiFrictionReport::Scene scene;
  scene.target = snapshot.semantic_owner;
  scene.project = editor_manager_->GetCurrentProject()->filepath;
  scene.loaded_rom_hash = editor_manager_->GetCurrentRomHash();
  scene.unsaved = unsaved || snapshot.has_pending_changes;
  for (const auto& entry : snapshot.metadata) {
    absl::StrAppend(&scene.details, entry.label, " = ", entry.value, "\n");
  }
  for (const auto& diagnostic : snapshot.diagnostics) {
    absl::StrAppend(&scene.details, diagnostic.message, "\n");
  }
  scene_session_ = editor_manager_->GetCurrentSessionId();
  Start(std::move(scene));
}

void UiFrictionReporter::Start(std::optional<UiFrictionReport::Scene> scene) {
  if (state_ != State::kIdle) {
    return;  // One report at a time; the popup is already on its way.
  }

  auto root = scene ? util::PlatformPaths::GetAppDataDirectory()
                    : ResolveUiFrictionRoot();
  if (scene && !scene->project.empty()) {
    root = std::filesystem::path(scene->project).parent_path() / ".workspace" /
           "reports";
  } else if (scene && root.ok()) {
    *root /= "reports";
  }
  if (!root.ok()) {
    toasts_.Show(
        absl::StrCat(tr("Report not started: "), root.status().message()),
        ToastType::kError, 6.0f);
    return;
  }

  report_ = CollectUiFrictionContext(editor_manager_);
  report_.scene = std::move(scene);
  auto staging = CreateUiFrictionStagingFolder(*root, report_.captured_at);
  if (!staging.ok()) {
    toasts_.Show(
        absl::StrCat(tr("Report not started: "), staging.status().message()),
        ToastType::kError, 6.0f);
    return;
  }

  root_ = *root;
  staging_dir_ = *staging;
  ++generation_;
  note_buffer_.fill('\0');
  send_error_.clear();
  // Opening a popup at the top level would close the open dialog and lose
  // its input, so save straight away instead of asking for a note.
  save_without_note_ = ImGui::GetCurrentContext() != nullptr &&
                       ImGui::GetTopMostPopupModal() != nullptr;
  begin_frame_ = ImGui::GetFrameCount();
  state_ = State::kPendingCapture;
  WakeUiLoop();
}

void UiFrictionReporter::RequestScreenshot() {
  if (!screenshot_requester_) {
    report_.screenshot_error =
        tr("This yaze build cannot take screenshots (built without gRPC).");
    state_ = State::kReady;
    return;
  }
  state_ = State::kAwaitingScreenshot;
  screenshot_requested_at_ = absl::Now();
  const std::string path = (staging_dir_ / kUiFrictionScreenshotFile).string();
  std::weak_ptr<int> alive = alive_;
  const int generation = generation_;
  screenshot_requester_(
      path, [this, alive, generation](absl::StatusOr<std::string> saved) {
        if (alive.expired()) {
          return;
        }
        OnScreenshot(generation, std::move(saved));
      });
}

void UiFrictionReporter::OnScreenshot(int generation,
                                      absl::StatusOr<std::string> saved_path) {
  if (generation != generation_ || state_ == State::kIdle) {
    return;  // Report was sent or cancelled before the capture finished.
  }
  if (saved_path.ok()) {
    report_.screenshot_file =
        std::filesystem::path(*saved_path).filename().string();
    report_.screenshot_error.clear();
  } else {
    report_.screenshot_file.clear();
    report_.screenshot_error =
        absl::StrCat(tr("Screenshot failed: "), saved_path.status().message());
  }
  if (state_ == State::kAwaitingScreenshot) {
    state_ = State::kReady;
    WakeUiLoop();
  }
}

void UiFrictionReporter::Draw() {
  switch (state_) {
    case State::kIdle:
      return;
    case State::kPendingCapture:
      // Capture the frame after Begin(): the command palette (if it started
      // the report) has closed and no friction popup is drawn yet.
      if (ImGui::GetFrameCount() > begin_frame_) {
        RequestScreenshot();
      } else {
        WakeUiLoop();
      }
      if (state_ != State::kReady) {
        return;
      }
      break;
    case State::kAwaitingScreenshot:
      if (absl::Now() - screenshot_requested_at_ < kScreenshotTimeout) {
        return;
      }
      report_.screenshot_error =
          tr("Screenshot did not arrive within 3 seconds.");
      state_ = State::kReady;
      break;
    case State::kReady:
    case State::kOpen:
      break;
  }

  if (state_ == State::kReady) {
    if (save_without_note_) {
      Send();
      return;
    }
    ImGui::OpenPopup(report_.scene ? kScenePopup : kPopupId);
    focus_note_ = true;
    state_ = State::kOpen;
  }
  DrawPopup();
}

void UiFrictionReporter::DrawPopup() {
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing,
                          ImVec2(0.5f, 0.5f));
  const float width = ImGui::GetFontSize() * 30.0f;
  ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f),
                                      ImVec2(width * 1.5f, FLT_MAX));
  if (!ImGui::BeginPopupModal(report_.scene ? kScenePopup : kPopupId, nullptr,
                              ImGuiWindowFlags_AlwaysAutoResize |
                                  ImGuiWindowFlags_NoSavedSettings)) {
    // Closed from outside (another popup replaced it): keep nothing behind.
    if (state_ == State::kOpen) {
      Cancel();
    }
    return;
  }

  if (report_.scene) {
    DrawScenePopup();
    ImGui::EndPopup();
    return;
  }
  {
    gui::StyleColorGuard secondary(ImGuiCol_Text, gui::GetTextSecondaryVec4());
    ImGui::TextWrapped(
        "%s", tr("Saves a screenshot and what is under the mouse so agents "
                 "can fix it."));
  }
  ImGui::Spacing();

  if (focus_note_) {
    ImGui::SetKeyboardFocusHere();
    focus_note_ = false;
  }
  ImGui::SetNextItemWidth(-FLT_MIN);
  const bool submitted = ImGui::InputTextWithHint(
      "##ui_friction_note", tr("What felt wrong? (optional)"),
      note_buffer_.data(), note_buffer_.size(),
      ImGuiInputTextFlags_EnterReturnsTrue);

  ImGui::Spacing();
  if (report_.screenshot_error.empty()) {
    ImGui::TextColored(gui::GetSuccessColor(), "%s %s", ICON_MD_PHOTO_CAMERA,
                       tr("Screenshot captured"));
  } else {
    ImGui::TextColored(gui::GetWarningColor(), "%s", ICON_MD_WARNING);
    ImGui::SameLine();
    ImGui::TextWrapped("%s", report_.screenshot_error.c_str());
  }
  {
    gui::StyleColorGuard secondary(ImGuiCol_Text, gui::GetTextSecondaryVec4());
    ImGui::TextWrapped("%s %s  ·  %s %s", tr("Editor:"),
                       report_.active_editor.c_str(), tr("Under mouse:"),
                       DescribeMouseTarget(report_).c_str());
  }
  if (!send_error_.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), "%s", ICON_MD_ERROR);
    ImGui::SameLine();
    ImGui::TextWrapped("%s", send_error_.c_str());
  }

  ImGui::Spacing();
  bool send = submitted;
  if (gui::PrimaryButton(absl::StrCat(ICON_MD_SEND " ", tr("Send")).c_str())) {
    send = true;
  }
  ImGui::SameLine();
  bool cancel = ImGui::Button(tr("Cancel"));
  // Escape cancels the report even while the note field has focus.
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
    cancel = true;
  }

  if (send) {
    Send();
    if (state_ == State::kIdle) {
      ImGui::CloseCurrentPopup();
    }
  } else if (cancel) {
    Cancel();
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void UiFrictionReporter::DrawScenePopup() {
  const auto& scene = *report_.scene;
  ImGui::TextWrapped("%s", report_.editor_context_title.c_str());
  if (scene.unsaved)
    ImGui::TextWrapped("%s", tr("Unsaved edits may differ from disk."));
  if (focus_note_) {
    ImGui::SetKeyboardFocusHere();
    focus_note_ = false;
  }
  ImGui::InputTextMultiline(
      "##scene_note", note_buffer_.data(), note_buffer_.size(),
      ImVec2(-FLT_MIN, ImGui::GetTextLineHeightWithSpacing() * 4));
  gui::AutoRegisterLastItem("textbox", "Report note");
  ImGui::TextWrapped(
      "%s", report_.screenshot_error.empty()
                ? tr("Saves the note and full Yaze screenshot locally.")
                : report_.screenshot_error.c_str());
  if (ImGui::SmallButton(tr("Copy reports folder"))) {
    ImGui::SetClipboardText(root_.string().c_str());
  }
  ImGui::SetItemTooltip("%s", root_.string().c_str());
  bool ready = false;
#ifdef YAZE_HAS_AGENT_DESK_UI
  auto* ui = editor_manager_->GetAgentUiController();
  auto* runner = ui ? ui->runner_view() : nullptr;
  if (runner && !runner->is_running() && !runner->is_probing() &&
      !runner->is_running_command() && runner->prompt_text().empty()) {
    ready = true;
    ImGui::TextWrapped(tr("Ask agent sends the note and scene details to %s. A "
                          "local agent can read the screenshot."),
                       runner->selected_provider().empty()
                           ? "Auto"
                           : runner->selected_provider().c_str());
    ImGui::TextWrapped(
        "%s",
        scene.target.starts_with("dungeon.")
            ? tr("Compare door colors before accepting. A shared pattern can "
                 "affect other rooms.")
            : tr("Review proposed tile changes before accepting and saving."));
  } else if (runner) {
    ImGui::TextWrapped(
        "%s", tr("Finish the current agent task or draft to ask here."));
  }
#endif
  if (!send_error_.empty())
    ImGui::TextWrapped("%s", send_error_.c_str());
  ImGui::BeginDisabled(absl::StripAsciiWhitespace(note_buffer_.data()).empty());
  bool ask = false;
  if (ready) {
    ask = gui::PrimaryButton(tr("Ask agent"));
    gui::AutoRegisterLastItem("button", "Ask agent");
    ImGui::SameLine();
  }
  bool save = ImGui::Button(tr("Save locally"));
  gui::AutoRegisterLastItem("button", "Save locally");
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button(tr("Cancel")) ||
      ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    Cancel();
  } else if (ask || save) {
    if (ask &&
        (scene_session_ != editor_manager_->GetCurrentSessionId() ||
         scene.project != editor_manager_->GetCurrentProject()->filepath ||
         scene.loaded_rom_hash != editor_manager_->GetCurrentRomHash() ||
         !editor_manager_->GetCurrentEditor() ||
         scene.target != editor_manager_->GetCurrentEditor()
                             ->BuildContextSnapshot()
                             .semantic_owner)) {
      send_error_ = tr("Scene changed. Save locally or start a new report.");
      return;
    }
    Send(ask);
  }
  if (!IsBusy())
    ImGui::CloseCurrentPopup();
}

void UiFrictionReporter::Send(bool ask_agent) {
  report_.note = note_buffer_.data();
#ifdef YAZE_HAS_AGENT_DESK_UI
  const auto original_scene = report_.scene;
  auto doors = nlohmann::json::array();
  if (ask_agent && report_.scene &&
      report_.scene->target.starts_with("dungeon.")) {
    auto* editors = editor_manager_->GetCurrentEditorSet();
    auto* active =
        editors ? editors->GetExistingEditor(EditorType::kDungeon) : nullptr;
    if (active && active == editor_manager_->GetCurrentEditor()) {
      auto* dungeon = static_cast<DungeonEditorV2*>(active);
      const int room_id = dungeon->current_room_id();
      if (auto* studio = dungeon->placed_pattern_studio())
        doors = studio->DoorColorOptions(room_id);
      if (!doors.empty()) {
        auto& details = report_.scene->details;
        absl::StrAppend(&details, "Editable doors (decimal): ", doors.dump(),
                        "\n");
        const auto& colors = dungeon->rooms()[room_id].rendered_palette();
        for (int row = 0; row < 8 && colors.size() >= 128; ++row) {
          absl::StrAppend(&details, "Color row ", row, " RGB:");
          for (int pixel = 1; pixel < 16; ++pixel) {
            auto c = colors[row * 16 + pixel];
            absl::StrAppend(&details,
                            absl::StrFormat(" %02X%02X%02X", c.r, c.g, c.b));
          }
          details += "\n";
        }
      }
    }
  }
#endif
  auto saved = CommitUiFrictionReport(staging_dir_, root_, report_);
  if (!saved.ok()) {
#ifdef YAZE_HAS_AGENT_DESK_UI
    report_.scene = original_scene;
#endif
    send_error_ = absl::StrCat(tr("Not saved: "), saved.status().message());
    toasts_.Show(send_error_, ToastType::kError, 6.0f);
    if (save_without_note_) {
      // No popup to retry from; drop the capture folder.
      (void)DiscardUiFrictionStaging(staging_dir_, root_);
      Reset();
    }
    return;
  }

  const std::string folder = saved->string();
  if (report_.scene) {
    const auto& scene = *report_.scene;
    const std::string handoff =
        absl::StrCat("Investigate ", scene.target, " in ", folder,
                     "/report.json. Inspect the screenshot and check the "
                     "loaded ROM revision and any unsaved edits first. ",
                     "Stage a scoped, reviewable fix in Yaze Proposals if "
                     "supported. Otherwise explain the exact edit needed. "
                     "Never overwrite active work.\n",
                     report_.note);
    std::string message = tr("Report saved locally");
#ifdef YAZE_HAS_AGENT_DESK_UI
    if (ask_agent) {
      auto* ui = editor_manager_->GetAgentUiController();
      auto* runner = ui->runner_view();
      const bool dungeon = scene.target.starts_with("dungeon.");
      auto prompt = absl::StrCat(
          "Investigate ", scene.target, " (hex ID), ",
          report_.editor_context_title, "\n", scene.details,
          scene.unsaved ? "Unsaved edits may differ from disk.\n" : "",
          "Local report folder (inspect report.json and screenshot.png if "
          "available): ",
          folder,
          "\nExplain what you verified and the smallest safe fix. Do not "
          "change files. ",
          "Only if you know the exact location, include one fenced yaze block "
          "with JSON, using decimal integers. ",
          dungeon
              ? "For a door color complaint, propose one editable shared door "
                "pattern. Set target to the decimal room field in Editable "
                "doors. "
                "Use the supplied door list and RGB rows. Return target "
                "(decimal room number), "
                "title, door (listed index), from (one of its current rows), "
                "and to (different row 0-7). "
                "Explain the choice and shared impact. If ambiguous, ask which "
                "door or color. "
                "For a review marker instead give target (room number), title "
                "(short fix), x and y (0-63 in 8px tiles)."
              : "For verified Tile16 replacements give target (map "
                "number), title, and cells (array of x,y at 0-31, expected "
                "and proposed Tile16 IDs). Never guess IDs.",
          "\nUser observation: ", report_.note);
      runner->SetPromptText(std::move(prompt));
      std::weak_ptr<int> alive = alive_;
      runner->StartRunAsync([this, alive, scene, folder, doors,
                             session = scene_session_](AgentRunnerTurn& turn) {
        const std::filesystem::path dir(folder);
        const auto save = [&dir](const char* name, const std::string& text) {
          std::ofstream out(dir / name, std::ios::binary);
          out << text;
          out.close();
          return out.good();
        };
        const bool written =
            save("response.md",
                 turn.response ? turn.response->text_response : turn.error);
        if (alive.expired())
          return false;
        if (!written)
          toasts_.Show(tr("Could not save agent reply"), ToastType::kWarning);
        // Scene reports can only offer the locally generated review packet.
        turn.native_actions.clear();
        if (session != editor_manager_->GetCurrentSessionId() ||
            scene.project != editor_manager_->GetCurrentProject()->filepath ||
            scene.loaded_rom_hash != editor_manager_->GetCurrentRomHash())
          return false;
        if (!turn.response)
          return true;
        for (const auto& block :
             ParseAgentResponseBlocks(turn.response->text_response)) {
          if (block.kind != AgentResponseBlockKind::kCodeBlock ||
              block.language != "yaze")
            continue;
          auto packet = BuildSceneProposal(scene.target,
                                           "report-" + dir.filename().string(),
                                           block.text, doors);
          if (packet.empty() || !save("review.json", packet)) {
            toasts_.Show(tr("Could not stage the suggested change. See the "
                            "agent reply."),
                         ToastType::kWarning);
            return true;
          }
          AgentReviewActionChip chip;
          chip.command = "proposal.load";
          chip.proposal_path = (dir / "review.json").string();
          chip.label = nlohmann::json::parse(packet).value("schema", "") ==
                               kDoorColorSchema
                           ? tr("Compare door colors")
                       : scene.target.starts_with("dungeon.")
                           ? tr("Show room marker")
                           : tr("Review tiles");
          turn.native_actions.push_back(std::move(chip));
          return true;
        }
        return true;
      });
      ui->ShowChatHistory();
      message = tr("Report saved. Check Agent Chat for the result.");
    }
#endif
    toasts_.Show(message, ToastType::kSuccess, 9.0f, tr("Copy fix request"),
                 [handoff]() { ImGui::SetClipboardText(handoff.c_str()); });
    Reset();
    return;
  }
  std::string message =
      save_without_note_
          ? absl::StrCat(tr("UI friction report saved without a note (a "
                            "dialog was open): "),
                         saved->filename().string())
          : absl::StrCat(tr("UI friction report saved: "),
                         saved->filename().string());
  if (!report_.screenshot_error.empty()) {
    absl::StrAppend(&message, tr(" (no screenshot)"));
  }
  toasts_.Show(message,
               report_.screenshot_error.empty() ? ToastType::kSuccess
                                                : ToastType::kWarning,
               5.0f, tr("Copy path"),
               [folder]() { ImGui::SetClipboardText(folder.c_str()); });
  Reset();
}

void UiFrictionReporter::Cancel() {
  auto status = DiscardUiFrictionStaging(staging_dir_, root_);
  if (!status.ok()) {
    toasts_.Show(absl::StrCat(tr("Report cancelled, but its capture folder "
                                 "was left behind: "),
                              status.message()),
                 ToastType::kWarning, 6.0f);
  }
  Reset();
}

void UiFrictionReporter::Reset() {
  state_ = State::kIdle;
  save_without_note_ = false;
  staging_dir_.clear();
  send_error_.clear();
  note_buffer_.fill('\0');
  report_ = UiFrictionReport{};
  ++generation_;
}

}  // namespace yaze::editor
