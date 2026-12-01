#include "app/testing/ui_snapshot_tests.h"

#if defined(YAZE_ENABLE_IMGUI_TEST_ENGINE) && YAZE_ENABLE_IMGUI_TEST_ENGINE

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <string>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/application.h"
#include "app/controller.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/editor.h"
#include "app/editor/editor_manager.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/layout/layout_presets.h"
#include "app/editor/menu/right_drawer_manager.h"
#include "app/gui/animation/animator.h"
#include "app/gui/core/theme_manager.h"
#include "app/service/screenshot_utils.h"
#include "app/testing/ui_snapshot_plan.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/macro.h"
#include "util/ui_thread_queue.h"

#if __has_include("imgui_test_engine/imgui_te_context.h")
#include "imgui_test_engine/imgui_te_context.h"
#include "imgui_test_engine/imgui_te_engine.h"
#else
#include "imgui_te_context.h"
#include "imgui_te_engine.h"
#endif

namespace yaze::test {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using DrawerType = editor::RightDrawerManager::DrawerType;

DrawerType DrawerFor(const std::string& name) {
  if (name == "settings")
    return DrawerType::kSettings;
  if (name == "project")
    return DrawerType::kProject;
  if (name == "help")
    return DrawerType::kHelp;
  if (name == "notifications")
    return DrawerType::kNotifications;
  if (name == "properties")
    return DrawerType::kProperties;
  if (name == "proposals")
    return DrawerType::kProposals;
  if (name == "agent")
    return DrawerType::kAgentChat;
  return DrawerType::kNone;
}

bool WriteJson(const fs::path& path, const json& value) {
  const fs::path pending = path.string() + ".tmp";
  {
    std::ofstream stream(pending, std::ios::binary | std::ios::trunc);
    stream << value.dump(2) << '\n';
    if (!stream.good())
      return false;
  }
  std::error_code error;
  fs::rename(pending, path, error);
  return !error;
}

std::string EditorName(editor::EditorManager* manager) {
  const editor::Editor* current = manager->GetCurrentEditor();
  if (current == nullptr)
    return "";
  const auto index = static_cast<size_t>(current->type());
  return index < editor::kEditorNames.size() ? editor::kEditorNames[index] : "";
}

bool UiIdle(editor::EditorManager* manager) {
  const auto state = manager->GetUiSyncStateSnapshot();
  return state.pending_editor_actions == 0 &&
         state.pending_layout_actions == 0 && !state.layout_rebuild_pending;
}

// Waits the plan's settle frames, then up to 300 more for queued editor and
// layout work to drain, so captures show a finished frame.
void Settle(ImGuiTestContext* ctx, editor::EditorManager* manager, int frames) {
  ctx->Yield(std::max(frames, 1));
  for (int i = 0; i < 300 && !UiIdle(manager); ++i)
    ctx->Yield(1);
}

// Test functions run on the test engine's coroutine thread, while the main
// thread waits for them to yield. AppKit window calls must run on the main
// thread, and style or editor changes belong between frames, so post the
// change to the UI thread queue and yield until the next Drain() has run it.
// (Blocking in RunOnUiThread() here would deadlock against that wait.)
absl::Status OnUiThread(ImGuiTestContext* ctx, std::function<void()> task) {
  auto done = std::make_shared<std::atomic<bool>>(false);
  if (!util::UiThreadQueue::Get().Post([task = std::move(task), done] {
        task();
        done->store(true);
      })) {
    return absl::CancelledError("UI thread queue is shut down");
  }
  for (int frame = 0; frame < 600 && !done->load(); ++frame)
    ctx->Yield(1);
  return done->load()
             ? absl::OkStatus()
             : absl::DeadlineExceededError("UI thread task did not run");
}

// Captures must not catch a drawer or panel mid-slide, so this run uses
// Reduced Motion. Only the animator changes; the saved preference (and the
// Settings checkbox in the captures) stays as it was. Call on the UI thread.
void UseReducedMotion() {
  auto& animator = gui::GetAnimator();
  animator.SetMotionPreferences(true, animator.motion_profile());
}

// The right drawer slides open over several frames; wait until its window
// keeps the same size for a few frames so a crop shows the settled panel.
void WaitForDrawerSize(ImGuiTestContext* ctx) {
  ImVec2 last(-1.0f, -1.0f);
  int stable = 0;
  for (int frame = 0; frame < 240 && stable < 4; ++frame) {
    ctx->Yield(1);
    const ImGuiWindow* window = ImGui::FindWindowByName("##RightPanel");
    const ImVec2 size =
        window != nullptr && window->Active ? window->Size : ImVec2(0.0f, 0.0f);
    stable = size.x == last.x && size.y == last.y ? stable + 1 : 0;
    last = size;
  }
}

absl::Status WaitReady(ImGuiTestContext* ctx, editor::EditorManager* manager,
                       int timeout_ms) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    const Rom* rom = manager->GetCurrentRom();
    if (rom != nullptr && rom->is_loaded() &&
        !manager->has_pending_project_open_attention() && UiIdle(manager)) {
      return absl::OkStatus();
    }
    ctx->Yield(1);
  }
  return absl::DeadlineExceededError(
      "Project ROM did not finish loading before the timeout");
}

absl::StatusOr<ScreenshotArtifact> Capture(ImGuiTestContext* ctx,
                                           Controller* controller,
                                           const fs::path& path,
                                           const std::string& window) {
  auto result =
      std::make_shared<std::optional<absl::StatusOr<ScreenshotArtifact>>>();
  controller->RequestScreenshot(
      {.preferred_path = path.string(),
       .window_title = window,
       .format = ScreenshotFormat::kPng,
       .reveal_to_user = false,
       .callback = [result](absl::StatusOr<ScreenshotArtifact> image) {
         *result = std::move(image);
       }});
  for (int frame = 0; frame < 600 && !result->has_value(); ++frame)
    ctx->Yield(1);
  if (!result->has_value()) {
    return absl::DeadlineExceededError("Screenshot was not taken");
  }
  return std::move(result->value());
}

absl::Status RunStep(ImGuiTestContext* ctx, const UiSnapshotPlan& plan,
                     const UiSnapshotStep& step, Controller* controller,
                     editor::EditorManager* manager, json* record) {
  auto& themes = gui::ThemeManager::Get();
  using Kind = UiSnapshotStep::Kind;
  switch (step.kind) {
    case Kind::kWaitReady:
      return WaitReady(ctx, manager, step.timeout_ms);
    case Kind::kWaitFrames:
      ctx->Yield(step.frames);
      return absl::OkStatus();
    case Kind::kWindowSize: {
      auto* window = controller->window_backend();
      if (window == nullptr) {
        return absl::FailedPreconditionError("No window backend");
      }
      RETURN_IF_ERROR(OnUiThread(
          ctx, [window, &step] { window->SetSize(step.width, step.height); }));
      Settle(ctx, manager, plan.settle_frames);
      int width = 0;
      int height = 0;
      RETURN_IF_ERROR(OnUiThread(ctx, [window, &width, &height] {
        window->GetSize(&width, &height);
      }));
      (*record)["window"] = {width, height};
      return absl::OkStatus();
    }
    case Kind::kTheme: {
      const auto names = themes.GetAvailableThemes();
      if (std::find(names.begin(), names.end(), step.name) == names.end()) {
        return absl::NotFoundError("Unknown theme \"" + step.name + "\"");
      }
      RETURN_IF_ERROR(OnUiThread(ctx, [&themes, &step] {
        if (themes.IsPreviewActive())
          themes.EndPreview();
        themes.ApplyTheme(step.name);
      }));
      Settle(ctx, manager, plan.settle_frames);
      (*record)["theme"] = themes.GetCurrentThemeName();
      return themes.GetCurrentThemeName() == step.name
                 ? absl::OkStatus()
                 : absl::InternalError("Theme did not apply");
    }
    case Kind::kInterfaceScale:
      // Settings > Appearance applies the scale between frames the same way.
      RETURN_IF_ERROR(OnUiThread(
          ctx, [&themes, &step] { themes.SetInterfaceScale(step.value); }));
      Settle(ctx, manager, plan.settle_frames);
      (*record)["interface_scale"] = themes.GetInterfaceScale();
      return absl::OkStatus();
    case Kind::kEditor:
      RETURN_IF_ERROR(OnUiThread(ctx, [manager, &step] {
        UseReducedMotion();
        manager->OpenEditorAndPanelsFromFlags(step.name, "");
      }));
      Settle(ctx, manager, plan.settle_frames);
      (*record)["editor"] = EditorName(manager);
      return EditorName(manager) == step.name
                 ? absl::OkStatus()
                 : absl::NotFoundError("Editor \"" + step.name +
                                       "\" did not open");
    case Kind::kDrawer: {
      auto* drawers = manager->right_drawer_manager();
      if (drawers == nullptr) {
        return absl::FailedPreconditionError("No right drawer manager");
      }
      RETURN_IF_ERROR(OnUiThread(ctx, [drawers, &step] {
        UseReducedMotion();
        if (step.name == "none") {
          drawers->CloseDrawer();
        } else {
          drawers->OpenDrawer(DrawerFor(step.name));
        }
      }));
      Settle(ctx, manager, plan.settle_frames);
      WaitForDrawerSize(ctx);
      return absl::OkStatus();
    }
    case Kind::kStatusBar:
      // In memory only: the scratch session's settings are never saved here.
      RETURN_IF_ERROR(OnUiThread(ctx, [manager, &step] {
        manager->user_settings().prefs().show_status_bar = step.show;
        manager->status_bar()->SetEnabled(step.show);
      }));
      Settle(ctx, manager, plan.settle_frames);
      return absl::OkStatus();
    case Kind::kClick:
      // A failed ItemClick stops every later test-context call; check first.
      if (!ctx->ItemExists(step.ref.c_str())) {
        return absl::NotFoundError("No item \"" + step.ref + "\"");
      }
      ctx->ItemClick(step.ref.c_str());
      Settle(ctx, manager, plan.settle_frames);
      return ctx->IsError() ? absl::InternalError("Click failed")
                            : absl::OkStatus();
    case Kind::kPanel: {
      RETURN_IF_ERROR(OnUiThread(ctx, [manager, &step] {
        UseReducedMotion();
        manager->OpenEditorAndPanelsFromFlags("", step.panel);
      }));
      Settle(ctx, manager, plan.settle_frames);
      bool is_open = false;
      RETURN_IF_ERROR(OnUiThread(ctx, [manager, &step, &is_open] {
        const size_t session = manager->GetCurrentSessionId();
        is_open = manager->window_manager().IsWindowOpen(session, step.panel);
      }));
      (*record)["panel"] = step.panel;
      return is_open ? absl::OkStatus()
                     : absl::NotFoundError("Panel \"" + step.panel +
                                           "\" did not open");
    }
    case Kind::kLayoutPreset: {
      editor::PanelLayoutPreset preset;
      if (!editor::LayoutPresets::TryGetNamedPreset(step.name, &preset)) {
        return absl::NotFoundError("Unknown layout preset \"" + step.name +
                                   "\"");
      }
      RETURN_IF_ERROR(OnUiThread(ctx, [manager, &step] {
        UseReducedMotion();
        manager->ApplyLayoutPreset(step.name);
      }));
      Settle(ctx, manager, plan.settle_frames);
      (*record)["layout_preset"] = step.name;
      (*record)["editor"] = EditorName(manager);
      return absl::OkStatus();
    }
    case Kind::kSheet: {
      bool has_graphics = false;
      RETURN_IF_ERROR(OnUiThread(ctx, [manager, &step, &has_graphics] {
        auto* editors = manager->GetCurrentEditorSet();
        auto* graphics = editors ? editors->GetEditorAs<editor::GraphicsEditor>(
                                       editor::EditorType::kGraphics)
                                 : nullptr;
        if (graphics != nullptr) {
          has_graphics = true;
          graphics->SelectSheet(static_cast<uint16_t>(step.sheet));
        }
      }));
      if (!has_graphics) {
        return absl::FailedPreconditionError(
            "\"sheet\" needs the Graphics editor; add an editor step first");
      }
      Settle(ctx, manager, plan.settle_frames);
      int current_sheet = -1;
      RETURN_IF_ERROR(OnUiThread(ctx, [manager, &current_sheet] {
        auto* editors = manager->GetCurrentEditorSet();
        auto* graphics = editors ? editors->GetEditorAs<editor::GraphicsEditor>(
                                       editor::EditorType::kGraphics)
                                 : nullptr;
        if (graphics != nullptr) {
          current_sheet = graphics->state().current_sheet_id;
        }
      }));
      (*record)["sheet"] = current_sheet;
      return current_sheet == step.sheet
                 ? absl::OkStatus()
                 : absl::NotFoundError(absl::StrFormat(
                       "Sheet 0x%02X did not select", step.sheet));
    }
    case Kind::kRoom: {
      if (step.placement >= 0) {
        json result;
        RETURN_IF_ERROR(OnUiThread(ctx, [manager, &step, &result] {
          json request = {{"command", "dungeon.pattern"},
                          {"action", "select"},
                          {"room", step.room},
                          {"door", step.door},
                          {"index", step.placement}};
          if (!step.native_review.empty())
            request["native_review"] = step.native_review;
          if (step.regular_entrance >= -1)
            request["regular_entrance"] = step.regular_entrance;
          result = json::parse(manager->ExecuteEditorControl(request.dump()));
        }));
        if (result.value("status", std::string{}) != "ok")
          return absl::FailedPreconditionError(
              result.value("error", std::string("Selection failed")));
        (*record)["pattern"] = result.at("pattern");
        Settle(ctx, manager, plan.settle_frames);
        return absl::OkStatus();
      }
      bool has_dungeon = false;
      RETURN_IF_ERROR(OnUiThread(ctx, [manager, &step, &has_dungeon] {
        auto* editors = manager->GetCurrentEditorSet();
        auto* dungeon = editors ? editors->GetEditorAs<editor::DungeonEditorV2>(
                                      editor::EditorType::kDungeon)
                                : nullptr;
        if (dungeon != nullptr) {
          has_dungeon = true;
          dungeon->SelectWorkspaceRoom(step.room);
          dungeon->FocusRoom(step.room);
        }
      }));
      if (!has_dungeon) {
        return absl::FailedPreconditionError(
            "\"room\" needs the Dungeon editor; add an editor step first");
      }
      Settle(ctx, manager, plan.settle_frames);
      int current_room = -1;
      RETURN_IF_ERROR(OnUiThread(ctx, [manager, &current_room] {
        auto* editors = manager->GetCurrentEditorSet();
        auto* dungeon = editors ? editors->GetEditorAs<editor::DungeonEditorV2>(
                                      editor::EditorType::kDungeon)
                                : nullptr;
        if (dungeon != nullptr) {
          current_room = dungeon->current_room_id();
        }
      }));
      (*record)["room"] = current_room;
      return current_room == step.room
                 ? absl::OkStatus()
                 : absl::NotFoundError(
                       absl::StrFormat("Room 0x%03X did not open", step.room));
    }
    case Kind::kCapture: {
      const fs::path path = plan.output_dir / (step.name + ".png");
      auto artifact = Capture(ctx, controller, path, step.window);
      if (!artifact.ok())
        return artifact.status();
      (*record)["file"] = artifact->file_path;
      (*record)["width"] = artifact->width;
      (*record)["height"] = artifact->height;
      (*record)["bytes"] = artifact->file_size_bytes;
      (*record)["theme"] = themes.GetCurrentThemeName();
      (*record)["interface_scale"] = themes.GetInterfaceScale();
      (*record)["editor"] = EditorName(manager);
      if (!step.window.empty())
        (*record)["window"] = step.window;
      return absl::OkStatus();
    }
  }
  return absl::InvalidArgumentError("Unknown step");
}

void RunPlan(ImGuiTestContext* ctx, const fs::path& plan_path) {
  ctx->EngineIO->ConfigWatchdogWarning = 600.0f;
  ctx->EngineIO->ConfigWatchdogKillTest = 900.0f;
  // Keep the software mouse cursor out of the captures. The engine turns it
  // on when a test starts and restores IO when the test ends.
  ImGui::GetIO().MouseDrawCursor = false;
  const fs::path result_path = plan_path.parent_path() / "result.json";
  json result = {{"schema_version", 1},
                 {"plan", plan_path.string()},
                 {"ok", false},
                 {"steps", json::array()}};

  auto* controller = Application::Instance().GetController();
  auto* manager = controller ? controller->editor_manager() : nullptr;
  std::ifstream stream(plan_path, std::ios::binary);
  std::stringstream text;
  text << stream.rdbuf();
  auto plan = ParseUiSnapshotPlan(text.str());
  if (manager == nullptr) {
    result["error"] = "No editor manager";
  } else if (!plan.ok()) {
    result["error"] = std::string(plan.status().message());
  } else {
    std::error_code error;
    fs::create_directories(plan->output_dir, error);
    bool every_step_ok = !error;
    bool keep_going = !error;
    if (error)
      result["error"] = "Cannot create output_dir: " + error.message();
    for (size_t i = 0; keep_going && i < plan->steps.size(); ++i) {
      const auto& step = plan->steps[i];
      json record = {{"index", i}, {"do", step.action}};
      if (!step.name.empty())
        record["name"] = step.name;
      const auto started = std::chrono::steady_clock::now();
      const absl::Status status =
          RunStep(ctx, *plan, step, controller, manager, &record);
      record["ms"] = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now() - started)
                         .count();
      record["ok"] = status.ok();
      if (!status.ok()) {
        record["error"] = std::string(status.message());
        every_step_ok = false;
        // A failed capture still lets later surfaces run; any other failure
        // leaves the UI in an unknown state, so stop there.
        keep_going = step.kind == UiSnapshotStep::Kind::kCapture;
      }
      result["steps"].push_back(record);
      WriteJson(result_path, result);  // Partial evidence if a step hangs.
    }
    result["ok"] = every_step_ok;
  }
  WriteJson(result_path, result);

  if (manager != nullptr) {
    manager->Quit();
    // The plan never edits; discard anything a click left pending.
    if (manager->HasPendingUnsavedSessionAction()) {
      manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
    }
  }
}

}  // namespace

void RegisterUiSnapshotTest(ImGuiTestEngine* engine) {
  const char* plan = std::getenv("YAZE_UI_SNAPSHOT_PLAN");
  if (engine == nullptr || plan == nullptr || *plan == '\0') {
    return;
  }
  ImGuiTestEngine_GetIO(engine).ConfigLogToTTY = true;
  ImGuiTestEngine_GetIO(engine).ConfigMouseDrawCursor = false;
  ImGuiTest* test = IM_REGISTER_TEST(engine, "ui_snapshot", "plan");
  test->TestFunc = [](ImGuiTestContext* ctx) {
    RunPlan(ctx, fs::path(std::getenv("YAZE_UI_SNAPSHOT_PLAN")));
  };
  ImGuiTestEngine_QueueTest(engine, test, ImGuiTestRunFlags_RunFromCommandLine);
}

}  // namespace yaze::test

#else  // !YAZE_ENABLE_IMGUI_TEST_ENGINE

namespace yaze::test {
void RegisterUiSnapshotTest(ImGuiTestEngine* /*engine*/) {}
}  // namespace yaze::test

#endif  // YAZE_ENABLE_IMGUI_TEST_ENGINE
