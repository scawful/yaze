#include "app/editor/shell/feedback/ui_friction_reporter.h"

#include <algorithm>
#include <cfloat>
#include <limits>
#include <utility>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "app/editor/editor.h"
#include "app/editor/editor_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "util/i18n/tr.h"
#include "util/ui_thread_queue.h"
#include "yaze_config.h"

#if __has_include("yaze_build_commit.h")
#include "yaze_build_commit.h"
#endif
#ifndef YAZE_BUILD_COMMIT
#define YAZE_BUILD_COMMIT "unknown"
#endif

namespace yaze::editor {
namespace {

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
  report.yaze_commit = YAZE_BUILD_COMMIT;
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
  if (state_ != State::kIdle) {
    return;  // One report at a time; the popup is already on its way.
  }

  auto root = ResolveUiFrictionRoot();
  if (!root.ok()) {
    toasts_.Show(absl::StrCat(tr("UI friction report not started: "),
                              root.status().message()),
                 ToastType::kError, 6.0f);
    return;
  }

  report_ = CollectUiFrictionContext(editor_manager_);
  auto staging = CreateUiFrictionStagingFolder(*root, report_.captured_at);
  if (!staging.ok()) {
    toasts_.Show(absl::StrCat(tr("UI friction report not started: "),
                              staging.status().message()),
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
    ImGui::OpenPopup(kPopupId);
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
  if (!ImGui::BeginPopupModal(kPopupId, nullptr,
                              ImGuiWindowFlags_AlwaysAutoResize |
                                  ImGuiWindowFlags_NoSavedSettings)) {
    // Closed from outside (another popup replaced it): keep nothing behind.
    if (state_ == State::kOpen) {
      Cancel();
    }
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

void UiFrictionReporter::Send() {
  report_.note = note_buffer_.data();
  auto saved = CommitUiFrictionReport(staging_dir_, root_, report_);
  if (!saved.ok()) {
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
