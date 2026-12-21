#include "app/testing/ui_snapshot_tests.h"

#if defined(YAZE_ENABLE_IMGUI_TEST_ENGINE) && YAZE_ENABLE_IMGUI_TEST_ENGINE

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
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
#include "app/editor/dungeon/dungeon_canvas_transform.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/editor.h"
#include "app/editor/editor_manager.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/usage_preview.h"
#include "app/editor/layout/layout_presets.h"
#include "app/editor/menu/right_drawer_manager.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/session_types.h"
#include "app/editor/system/session/project_workflow_status.h"
#include "app/gui/animation/animator.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "app/service/screenshot_utils.h"
#include "app/testing/ui_snapshot_plan.h"
#include "core/expanded_overworld_terrain_document.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/macro.h"
#include "util/ui_thread_queue.h"
#include "zelda3/overworld/tile_brush.h"

#if __has_include("imgui_test_engine/imgui_te_context.h")
#include "imgui_test_engine/imgui_te_context.h"
#include "imgui_test_engine/imgui_te_engine.h"
#else
#include "imgui_te_context.h"
#include "imgui_te_engine.h"
#endif

namespace yaze::editor {
// Observe the rendered selector separately from its model. Reading the cached
// snapshot avoids refreshing a stale order and hiding a missed invalidation.
class Tile16SelectorSnapshotPeer {
 public:
  static void ReadStampPage(const OverworldEditor& ow, nlohmann::json& state) {
    const auto& page = ow.scratch_workspace_.current();
    state["page_id"] = page.id;
    state["page_name"] = page.name;
    state["source_map"] = page.source_map;
    state["locked"] = page.lock_preview_map;
  }
  static void Read(const OverworldEditor& ow, nlohmann::json& state) {
    const auto& usage = ow.tile16_usage_snapshot_;
    const auto& gate = usage.allocation_gate;
    state["bank"] = ow.tile16_bound_world_bank_;
    state["selected"] = ow.current_tile16_;
    state["filter"] = Tile16UsageFilterLabel(ow.tile16_usage_filter_);
    state["ready"] = usage.ready();
    state["world"] = usage.current_world;
    state["map"] = usage.current_map_id;
    state["restricted"] = gate.restricted;
    state["gaps"] = Tile16AllocationGateText(usage);
    if (ow.blockset_selector_ && ow.blockset_selector_->has_display_order())
      state["display"] = ow.blockset_selector_->display_order();
    if (!usage.ready() || !gate.restricted)
      return;
    state["candidate_ids"] =
        FilterTile16DisplayOrder(usage, Tile16UsageFilter::kAbyssCandidates, {})
            .order;
    state["clone_available"] =
        FindFirstUnusedTile16(usage, ow.current_tile16_).has_value();
    auto& reasons = state["excluded"];
    for (int id = 0; id < usage.tile_count; ++id) {
      const auto block = gate.blocked.find(id);
      const char* reason = nullptr;
      if (usage.protected_ids.contains(id))
        reason = "pin";
      else if (usage.map_counts[id])
        reason = "placement";
      else if (usage.asm_hit[id])
        reason = "event or ASM";
      else if (block != gate.blocked.end())
        reason = Tile16AllocationSourceLabel(block->second);
      else if (!gate.inherited.contains(id))
        reason = "definition";
      if (reason)
        reasons[reason].push_back(id);
    }
  }
};
}  // namespace yaze::editor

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

// A private plan can sample an existing Graphics source before painting.
// Only the first (baseline) image is requested here. Subsequent entries are
// the unmodified images returned to the UI by its own refresh path. Keep
// comparisons out of the paint loop, and never write a sheet or a project.
struct GraphicsSamples {
  using Image = editor::usage_preview::PreviewImage;
  using Clock = std::chrono::steady_clock;
  struct Frame {
    int number;
    bool held;
    int64_t time_us;
    std::vector<uint8_t> sheet;
    Image image;
  };
  Clock::time_point start;
  std::vector<Frame> frames;
  std::vector<Frame> presented_changes;
  int dropped = 0;

  // Sample the authoritative sheet after each present independently of
  // preview requests. This catches a cursor stroke that missed its redraw.
  void Presented(const zelda3::GameData& data, uint16_t id) {
    const auto sheet = data.sheet_store.Sheet(id);
    const auto& previous = presented_changes.empty()
                               ? frames.front().sheet
                               : presented_changes.back().sheet;
    if (std::equal(previous.begin(), previous.end(), sheet.begin(),
                   sheet.end()))
      return;
    if (presented_changes.size() >= 32 || sheet.size() != previous.size()) {
      ++dropped;
      return;
    }
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        Clock::now() - start)
                        .count();
    presented_changes.push_back({ImGui::GetFrameCount(),
                                 ImGui::GetIO().MouseDown[0],
                                 us,
                                 {sheet.begin(), sheet.end()},
                                 {}});
  }

  void Add(const zelda3::GameData& data, uint16_t id, const Image& image) {
    const auto sheet = data.sheet_store.Sheet(id);
    if (frames.size() >= 32 || image.format != Image::Format::kIndexed ||
        image.width != 512 || image.height != 512 ||
        image.pixels.size() != 512u * 512u || sheet.size() != 4096) {
      ++dropped;
      return;
    }
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        Clock::now() - start)
                        .count();
    frames.push_back({ImGui::GetFrameCount(),
                      ImGui::GetIO().MouseDown[0],
                      us,
                      {sheet.begin(), sheet.end()},
                      image});
  }

  void Report(json& result) const {
    if (frames.empty())
      return;
    result["graphics_dropped"] = dropped;
    result["graphics_preview"] = json::array();
    result["graphics_source"] = json::array();
    for (const auto& change : presented_changes) {
      const auto match =
          std::find_if(frames.begin() + 1, frames.end(), [&](const Frame& f) {
            return f.number == change.number && f.sheet == change.sheet;
          });
      result["graphics_source"].push_back(
          {{"frame", change.number},
           {"held", change.held},
           {"time_us", change.time_us},
           {"rendered_same_frame", match != frames.end()}});
    }
    const auto& base = frames.front();
    for (size_t i = 1; i < frames.size(); ++i) {
      const auto& f = frames[i];
      json change = {{"frame", f.number},
                     {"held", f.held},
                     {"time_us", f.time_us},
                     {"sheet_pixels", json::array()},
                     {"map_pixels", json::array()}};
      for (size_t p = 0; p < base.sheet.size(); ++p) {
        if (f.sheet[p] != base.sheet[p])
          change["sheet_pixels"].push_back(
              {p % 128, p / 128, base.sheet[p], f.sheet[p]});
      }
      size_t changed = 0;
      for (int x = 0; x < 512; ++x) {
        for (int y = 0; y < 512; ++y) {
          const size_t p = y * 512 + x;
          const auto a = base.image.colors[base.image.pixels[p]];
          const auto b = f.image.colors[f.image.pixels[p]];
          if (a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a)
            continue;
          if (changed++ < 1024)
            change["map_pixels"].push_back({x, y});
        }
      }
      change["map_count"] = changed;
      result["graphics_preview"].push_back(std::move(change));
    }
  }
};

// Ignore stale registrations after panel switches. ImGui confirms visibility
// and supplies the full item rectangle, including its clipped portion.
absl::Status FindVisibleWidget(ImGuiTestContext* ctx, const std::string& label,
                               ImGuiTestItemInfo* match, json* record) {
  const auto normalized = gui::WidgetIdRegistry::NormalizeLabel(label);
  for (const auto& [path, info] :
       gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
    if (!info.enabled || info.label != normalized || !info.imgui_id)
      continue;
    const auto item = ctx->ItemInfo(info.imgui_id, ImGuiTestOpFlags_NoError);
    if (!item.ID || !item.Window || item.RectClipped.GetWidth() <= 0 ||
        item.RectClipped.GetHeight() <= 0)
      continue;
    if (match->ID && match->ID != item.ID)
      return absl::FailedPreconditionError("Ambiguous widget: " + label);
    *match = item;
    (*record)["widget"] = path;
  }
  if (!match->ID)
    return absl::NotFoundError("No visible widget: " + label);
  return absl::OkStatus();
}

absl::Status RunStep(ImGuiTestContext* ctx, const UiSnapshotPlan& plan,
                     const UiSnapshotStep& step, Controller* controller,
                     editor::EditorManager* manager, json* record,
                     const std::shared_ptr<GraphicsSamples>& samples) {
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
      if (step.ref.rfind("type:", 0) == 0) {
        const auto text = step.ref.substr(5);
        if (text.empty() || text.size() > 60 ||
            text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQ"
                                   "RSTUVWXYZ0123456789 -") !=
                std::string::npos)
          return absl::InvalidArgumentError("Expected a short plain name");
        ctx->KeyChars(text.c_str());
        Settle(ctx, manager, plan.settle_frames);
        return ctx->IsError() ? absl::InternalError("Text input failed")
                              : absl::OkStatus();
      }
      // Locate a real button by its displayed label even when the editor uses
      // icon prefixes, child windows and dynamic ID scopes. Never reveal a
      // hidden panel or invoke its handler directly.
      if (step.ref.starts_with("panel:")) {
        const auto slash = step.ref.find('/');
        if (slash == std::string::npos || slash == 6 ||
            slash + 1 == step.ref.size())
          return absl::InvalidArgumentError(
              "Use panel:window.id/Visible label");
        const auto panel = step.ref.substr(6, slash - 6);
        const auto label = step.ref.substr(slash + 1);
        ImGuiID parent = 0;
        RETURN_IF_ERROR(OnUiThread(ctx, [&] {
          auto& workspace = manager->window_manager();
          const auto session = manager->GetCurrentSessionId();
          if (!workspace.IsWindowOpen(session, panel))
            return;
          const auto name = workspace.GetWorkspaceWindowName(session, panel);
          const auto* window = ImGui::FindWindowByName(name.c_str());
          if (window && (window->Active || window->WasActive) &&
              !window->Hidden && !window->Collapsed &&
              (!window->DockIsActive || window->DockTabIsVisible))
            parent = window->ID;
        }));
        if (!parent)
          return absl::NotFoundError("No visible panel " + panel);
        ImGuiTestItemList items;
        ctx->GatherItems(&items, parent);
        ImGuiID match = 0;
        for (const auto& item : items) {
          const auto visible =
              gui::WidgetIdRegistry::NormalizeLabel(item.DebugLabel);
          if (visible != label && !visible.ends_with(" " + label))
            continue;
          if (!item.ID || item.RectClipped.GetWidth() <= 0 ||
              item.RectClipped.GetHeight() <= 0 ||
              (item.ItemFlags & ImGuiItemFlags_Disabled))
            continue;
          if (match && match != item.ID)
            return absl::FailedPreconditionError("Ambiguous " + step.ref);
          match = item.ID;
          (*record)["widget"] = visible;
        }
        if (!match)
          return absl::NotFoundError("No visible " + step.ref);
        ctx->ItemClick(match);
        Settle(ctx, manager, plan.settle_frames);
        (*record)["editor"] = EditorName(manager);
        return ctx->IsError() ? absl::InternalError("Panel click failed")
                              : absl::OkStatus();
      }
      // Registered labels survive dynamic window names and ImGui PushID
      // scopes. Recheck the actual item this frame before sending input.
      if (step.ref.starts_with("widget:")) {
        ImGuiTestItemInfo match;
        RETURN_IF_ERROR(
            FindVisibleWidget(ctx, step.ref.substr(7), &match, record));
        if (step.ref == "widget:Build Project") {
          using State = editor::ProjectWorkflowState;
          const auto status =
              editor::ContentRegistry::Context::build_workflow_status;
          const auto session = manager->GetCurrentSessionId();
          const std::string descriptor = manager->GetCurrentProject()->filepath;
          if (descriptor.empty() || status().state == State::kRunning)
            return absl::FailedPreconditionError(
                "Expected an idle project before Build");
          // The drawer callback queues synchronously. ItemClick may yield
          // past a fast terminal result. Observe the owner's attempt, not
          // just the transient presentation state.
          using Json = nlohmann::json;
          auto observe = [&](const char* key) -> absl::Status {
            auto reply = std::make_shared<std::string>();
            RETURN_IF_ERROR(OnUiThread(ctx, [manager, reply] {
              *reply = manager->ExecuteEditorControl(R"({"command":"status"})");
            }));
            const auto response = Json::parse(*reply, nullptr, false);
            if (!response.is_object() || response.value("status", "") != "ok" ||
                !response.contains("state"))
              return absl::FailedPreconditionError(
                  "No editor status for Build");
            const auto& state = response.at("state");
            if (!state.contains("build_attempt") ||
                !state.contains("workflow") ||
                !state.at("workflow").contains("build"))
              return absl::FailedPreconditionError("No Build status available");
            const auto& job = state.at("build_attempt");
            (*record)[key] = job;
            (*record)["build_workflow"] = state.at("workflow").at("build");
            if (state.at("session_id") != session ||
                state.at("project_path") != descriptor ||
                (!job.is_null() && (job.at("session_id") != session ||
                                    job.at("project_path") != descriptor)))
              return absl::FailedPreconditionError(
                  "Project changed during Build");
            return absl::OkStatus();
          };
          RETURN_IF_ERROR(observe("attempt_before"));
          const auto before = record->at("attempt_before");
          if (!before.is_null() && before.at("state") == "running")
            return absl::FailedPreconditionError("Build already active");
          const auto previous =
              before.is_null()
                  ? 0ULL
                  : before.at("attempt_id").get<unsigned long long>();
          (*record)["build_descriptor"] = descriptor;
          (*record)["build_started"] = false;
          ctx->ItemClick(match.ID);
          if (ctx->IsError())
            return absl::InternalError("Build button click failed");
          const auto deadline =
              std::chrono::steady_clock::now() + std::chrono::minutes(8);
          unsigned long long started = 0;
          for (;;) {
            RETURN_IF_ERROR(observe("attempt_after"));
            const auto& job = record->at("attempt_after");
            const auto& presentation = record->at("build_workflow");
            if (job.is_null() ||
                job.at("attempt_id").get<unsigned long long>() <= previous)
              return absl::FailedPreconditionError(
                  "No fresh Build attempt: " +
                  presentation.value("summary", "") + " " +
                  presentation.value("detail", ""));
            const auto id = job.at("attempt_id").get<unsigned long long>();
            if (started && id != started)
              return absl::FailedPreconditionError("Build attempt replaced");
            started = id;
            (*record)["build_started"] = true;
            const auto phase = job.at("state").get<std::string>();
            if (phase != "running") {
              (*record)["build_finished"] = phase;
              if (phase != "success" || presentation.at("state") != "success" ||
                  job.value("output_path", "").empty() ||
                  job.value("output_sha256", "").size() != 64)
                return absl::FailedPreconditionError(
                    "Build not verified: " + job.value("detail", "") + " " +
                    presentation.value("detail", ""));
              break;
            }
            if (std::chrono::steady_clock::now() >= deadline)
              return absl::DeadlineExceededError("Build still running");
            ctx->Yield(5);
            if (ctx->IsError())
              return absl::InternalError("Build wait interrupted");
          }
        } else {
          ctx->ItemClick(match.ID);
        }
        Settle(ctx, manager, plan.settle_frames);
        return ctx->IsError() ? absl::InternalError("Widget click failed")
                              : absl::OkStatus();
      }
      // A failed ItemClick stops every later test-context call; check first.
      if (!ctx->ItemExists(step.ref.c_str())) {
        return absl::NotFoundError("No item \"" + step.ref + "\"");
      }
      ctx->ItemClick(step.ref.c_str());
      Settle(ctx, manager, plan.settle_frames);
      return ctx->IsError() ? absl::InternalError("Click failed")
                            : absl::OkStatus();
    case Kind::kPointer: {
      auto* viewport = ImGui::GetMainViewport();
      ImVec2 target(viewport->Pos.x + step.x, viewport->Pos.y + step.y);
      if (step.source) {
        ImGuiTestItemInfo canvas;
        RETURN_IF_ERROR(
            FindVisibleWidget(ctx, "Focused source tile", &canvas, record));
        const auto size = canvas.RectFull.GetSize();
        target = canvas.RectFull.Min + ImVec2((step.x + 0.5f) * size.x / 8,
                                              (step.y + 0.5f) * size.y / 8);
        if (!canvas.RectClipped.Contains(target))
          return absl::FailedPreconditionError(
              "Focused source pixel is clipped");
        (*record)["source_pixel"] = {step.x, step.y};
      }
      auto inspect_map = [&](const char* field) {
        auto* editors = manager->GetCurrentEditorSet();
        auto* ow = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                 editor::EditorType::kOverworld)
                           : nullptr;
        if (!ow || !ow->overworld().is_loaded())
          return;
        const auto value =
            ow->ReadLiveMapCell(step.map, step.x / 16, step.y / 16);
        if (value.ok())
          (*record)[field] = *value;
      };
      if (step.map >= 0) {
        bool visible = false;
        RETURN_IF_ERROR(OnUiThread(ctx, [&] {
          auto* editors = manager->GetCurrentEditorSet();
          auto* ow = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                   editor::EditorType::kOverworld)
                             : nullptr;
          if (!ow || EditorName(manager) != "Overworld" || ow->IsSplitView() ||
              step.map >= ow->DisplayedMapCount())
            return;
          const auto layout = ow->GetCanvasLayout();
          const ImVec2 local =
              layout.MapOrigin(step.map) + ImVec2(step.x, step.y);
          if (layout.MapAt(local, ow->current_world(),
                           ow->DisplayedMapCount()) != step.map)
            return;
          const auto& canvas = ow->ow_map_canvas();
          const auto p = canvas.zero_point();
          target = p + canvas.scrolling() + local * canvas.global_scale();
          visible = ImRect(p, p + canvas.canvas_size() * canvas.global_scale())
                        .Contains(target);
          (*record)["map"] = step.map;
          (*record)["map_pixel"] = {step.x, step.y};
          (*record)["zoom"] = canvas.global_scale();
          inspect_map("tile16_before");
        }));
        if (!visible || !record->contains("tile16_before"))
          return absl::FailedPreconditionError(
              "Map pixel is not on the active canvas");
      }
      const bool cover_probe =
          step.room >= 0 &&
          std::any_of(plan.steps.begin(), plan.steps.end(), [&](const auto& s) {
            if (s.kind != UiSnapshotStep::Kind::kCapture)
              return false;
            return s.name == "cover-before" ||
                   (step.room == 0x38 && s.name == "cover-cold-start") ||
                   ((step.room == 0x88 || step.room == 0x99) &&
                    s.name == "cover-dock-initial");
          });
      if (step.room >= 0) {
        bool visible = false;
        RETURN_IF_ERROR(OnUiThread(ctx, [&] {
          auto* editors = manager->GetCurrentEditorSet();
          auto* dungeon = editors
                              ? editors->GetEditorAs<editor::DungeonEditorV2>(
                                    editor::EditorType::kDungeon)
                              : nullptr;
          if (!dungeon || EditorName(manager) != "Dungeon" ||
              dungeon->current_room_id() != step.room)
            return;
          auto* viewer = dungeon->GetViewerForRoom(step.room);
          if (!viewer || viewer->current_room_id() != step.room)
            return;
          const auto& canvas = viewer->canvas();
          const auto p = canvas.zero_point();
          // canvas_size is unscaled. Both the target and the clip rectangle
          // must be in screen coordinates, including at fit-to-room zoom.
          const auto size = canvas.canvas_size() * canvas.global_scale();
          editor::DungeonCanvasTransform transform(p, canvas.scrolling(),
                                                   canvas.global_scale());
          target = transform.RoomPixelsToScreen({float(step.x), float(step.y)});
          if (cover_probe) {
            // ImGui truncates the mouse to logical pixels. Target the first
            // integer inside the requested texel and verify the inverse.
            target = ImVec2(std::ceil(target.x), std::ceil(target.y));
            const auto [x, y] = transform.ScreenToRoomPixelCoordinates(target);
            if (x != step.x || y != step.y)
              return;
          }
          visible = target.x >= p.x && target.x < p.x + size.x &&
                    target.y >= p.y && target.y < p.y + size.y;
          (*record)["room"] = step.room;
          (*record)["room_pixel"] = {step.x, step.y};
          if (cover_probe) {
            const auto origin = transform.room_origin_screen();
            (*record)["room_origin"] = {origin.x, origin.y};
          }
          (*record)["zoom"] = transform.scale();
        }));
        if (!visible)
          return absl::FailedPreconditionError(
              "Requested room pixel is outside the active dungeon canvas");
      }
      if (!ImRect(viewport->Pos, viewport->Pos + viewport->Size)
               .Contains(target))
        return absl::InvalidArgumentError("Pointer is outside the application");
      (*record)["screen_pixel"] = {target.x, target.y};
      ctx->MouseSetViewportID(viewport->ID);
      ctx->MouseMoveToPos(target);
      if (cover_probe) {
        bool hit = false;
        RETURN_IF_ERROR(OnUiThread(ctx, [&] {
          const auto actual = ImGui::GetMousePos();
          (*record)["actual_pointer"] = {actual.x, actual.y};
          if (actual.x != target.x || actual.y != target.y)
            return;
          auto* editors = manager->GetCurrentEditorSet();
          auto* dungeon = editors
                              ? editors->GetEditorAs<editor::DungeonEditorV2>(
                                    editor::EditorType::kDungeon)
                              : nullptr;
          if (!dungeon || EditorName(manager) != "Dungeon" ||
              dungeon->current_room_id() != step.room)
            return;
          auto* viewer = dungeon->GetViewerForRoom(step.room);
          if (!viewer || viewer->current_room_id() != step.room)
            return;
          const auto& canvas = viewer->canvas();
          const float zoom = canvas.global_scale();
          if (!std::isfinite(zoom) || zoom <= 0.0f)
            return;
          editor::DungeonCanvasTransform current(canvas.zero_point(),
                                                 canvas.scrolling(), zoom);
          const auto [x, y] = current.ScreenToRoomPixelCoordinates(actual);
          (*record)["actual_room_pixel"] = {x, y};
          hit = x == step.x && y == step.y;
        }));
        if (!hit)
          return absl::FailedPreconditionError(
              "Pointer no longer hits the requested room pixel");
      }
      // Ordinary map clicks are inspection-only. A stamp must hit an
      // unobscured canvas with the verified evaluator still armed.
      if (step.name == "verified_stamp") {
        Settle(ctx, manager, 2);
        bool ready = false;
        RETURN_IF_ERROR(OnUiThread(ctx, [&] {
          auto* editors = manager->GetCurrentEditorSet();
          auto* ow = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                   editor::EditorType::kOverworld)
                             : nullptr;
          if (!ow || EditorName(manager) != "Overworld" || ow->IsSplitView() ||
              ow->current_map_id() != step.map ||
              !ow->verified_formation_active() || !ow->tile_painting() ||
              !ow->ow_map_canvas().IsMouseHovering())
            return;
          const auto& canvas = ow->ow_map_canvas();
          const ImVec2 pixel = ow->GetCanvasLayout().MapOrigin(step.map) +
                               ImVec2(step.x, step.y);
          const auto projected = canvas.zero_point() + canvas.scrolling() +
                                 pixel * canvas.global_scale();
          const auto mouse = ImGui::GetMousePos();
          ready = std::abs(mouse.x - projected.x) < 1.1f &&
                  std::abs(mouse.y - projected.y) < 1.1f &&
                  !ow->tile_painting()->verified_last_headline().empty();
          (*record)["preview"] = ow->tile_painting()->verified_last_headline();
        }));
        if (!ready)
          return absl::FailedPreconditionError(
              "Verified stamp preview unavailable");
        ctx->MouseClick();
      }
      if (step.name == "click")
        ctx->MouseClick();
      if (step.name == "double_click")
        ctx->MouseDoubleClick(0);
      if (step.name == "wheel_up")
        ctx->MouseWheelY(1.f);
      if (step.name == "wheel_down")
        ctx->MouseWheelY(-1.f);
      if (step.name == "right_click")
        ctx->MouseClick(ImGuiMouseButton_Right);
      if (step.name == "down")
        ctx->MouseDown();
      if (step.name == "up")
        ctx->MouseUp();
      Settle(ctx, manager, plan.settle_frames);
      if (step.map >= 0) {
        RETURN_IF_ERROR(OnUiThread(ctx, [&] { inspect_map("tile16_after"); }));
        if (!record->contains("tile16_after") ||
            (step.name != "verified_stamp" &&
             record->at("tile16_before") != record->at("tile16_after")))
          return absl::FailedPreconditionError(
              "Map inspection changed the tile");
      }
      return ctx->IsError() ? absl::InternalError("Pointer input failed")
                            : absl::OkStatus();
    }
    case Kind::kShortcut: {
      if (step.name == "escape")
        ctx->KeyPress(ImGuiKey_Escape);
      else if (step.name == "space_down")
        ctx->KeyDown(ImGuiKey_Space);
      else if (step.name == "space_up")
        ctx->KeyUp(ImGuiKey_Space);
      else {
        const ImGuiKeyChord key = step.name == "save" ? ImGuiKey_S : ImGuiKey_Z;
        ctx->KeyPress(ImGuiMod_Ctrl | key |
                      (step.name == "redo" ? ImGuiMod_Shift : 0));
      }
      Settle(ctx, manager, plan.settle_frames);
      // Delivery is all this step proves. Check the next capture or readback.
      return ctx->IsError() ? absl::InternalError("Shortcut delivery failed")
                            : absl::OkStatus();
    }
    case Kind::kPanel: {
      RETURN_IF_ERROR(OnUiThread(ctx, [manager, &step] {
        UseReducedMotion();
        auto& workspace = manager->window_manager();
        const auto session = manager->GetCurrentSessionId();
        if (step.floating)
          workspace.PopOutWindow(session, step.panel);
        else
          manager->OpenEditorAndPanelsFromFlags("", step.panel);
        if (step.pinned && workspace.IsWindowOpen(session, step.panel))
          workspace.SetWindowPinned(session, step.panel, true);
      }));
      Settle(ctx, manager, plan.settle_frames);
      bool is_open = false;
      RETURN_IF_ERROR(OnUiThread(ctx, [manager, &step, &is_open, record] {
        const size_t session = manager->GetCurrentSessionId();
        auto& workspace = manager->window_manager();
        is_open = workspace.IsWindowOpen(session, step.panel);
        const auto name = workspace.GetWorkspaceWindowName(session, step.panel);
        const auto* window = ImGui::FindWindowByName(name.c_str());
        const bool floating = window && (window->Active || window->WasActive) &&
                              !window->Collapsed && !window->DockIsActive;
        const bool pinned = workspace.IsWindowPinned(session, step.panel);
        (*record)["floating"] = floating;
        (*record)["pinned"] = pinned;
        is_open &= (!step.floating || floating) && (!step.pinned || pinned);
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
    case Kind::kGraphicsBaseline: {
      absl::Status status = absl::FailedPreconditionError(
          "Open an editable, indexed map source through Edit Graphics first.");
      RETURN_IF_ERROR(OnUiThread(ctx, [&] {
        auto* editors = manager->GetCurrentEditorSet();
        auto* graphics = editors ? editors->GetGraphicsEditor() : nullptr;
        if (!graphics)
          return;
        auto& state = graphics->mutable_state();
        const auto* target = state.SourceTarget();
        if (!target || target->is_4bpp_preview || !state.game_data ||
            !state.source_context->render_preview)
          return;
        auto& source = *state.source_context;
        const auto id = target->sheet_id;
        const auto* owner = source.owner;
        auto render = source.render_preview;
        const auto image = render();
        if (!image.ok()) {
          status = image.status();
          return;
        }
        samples->Add(*owner, id, *image);
        if (samples->frames.empty())
          return;
        (*record)["sheet"] = id;
        (*record)["sheet_tile"] = target->tile_index;
        (*record)["target"] = source.selected_target;
        (*record)["pencil"] = state.current_tool == editor::PixelTool::kPencil;
        (*record)["color"] = state.current_color_index;
        (*record)["brush_size"] = state.brush_size;
        (*record)["dirty"] = state.modified_sheets.contains(id);
        for (const auto& cell : source.pattern_cells)
          (*record)["cells"].push_back(
              {cell.x, cell.y, cell.target, cell.hflip, cell.vflip});
        std::weak_ptr<GraphicsSamples> sink = samples;
        UiPreviewTiming::OnPresentedFrame([sink, manager, owner, id] {
          auto* set = manager->GetCurrentEditorSet();
          auto* graphics = set ? set->GetGraphicsEditor() : nullptr;
          if (!graphics || graphics->state().game_data != owner)
            return;
          if (auto active = sink.lock())
            active->Presented(*owner, id);
        });
        source.render_preview = [sink, owner, id, render = std::move(render)] {
          auto image = render();
          if (auto active = sink.lock(); active && image.ok())
            active->Add(*owner, id, *image);
          return image;
        };
        status = absl::OkStatus();
      }));
      return status;
    }
    case Kind::kTile16: {
      bool requested = false;
      auto active_overworld = [&]() -> editor::OverworldEditor* {
        auto* editors = manager->GetCurrentEditorSet();
        auto* ow = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                 editor::EditorType::kOverworld)
                           : nullptr;
        if (!ow || EditorName(manager) != "Overworld" ||
            !ow->overworld().is_loaded() ||
            step.tile16 >= ow->EditableTile16Count())
          return nullptr;
        return ow;
      };
      RETURN_IF_ERROR(OnUiThread(ctx, [&] {
        if (auto* ow = active_overworld()) {
          ow->RequestTile16Selection(step.tile16);
          requested = true;
        }
      }));
      if (!requested)
        return absl::FailedPreconditionError(
            "Select a loaded, editable Overworld tile");
      Settle(ctx, manager, plan.settle_frames);
      bool selected = false;
      RETURN_IF_ERROR(OnUiThread(ctx, [&] {
        auto* ow = active_overworld();
        if (!ow || ow->current_tile16_id() != step.tile16 ||
            ow->tile16_editor().current_tile16() != step.tile16)
          return;
        auto& editor = ow->tile16_editor();
        editor.set_active_quadrant(step.quadrant - 1);
        (*record)["map"] = ow->current_map_id();
        (*record)["tile16"] = editor.current_tile16();
        (*record)["quadrant"] = editor.active_quadrant() + 1;
        selected = editor.active_quadrant() + 1 == step.quadrant;
      }));
      if (!selected)
        return absl::FailedPreconditionError(
            "Tile16 selection is unavailable or blocked by pending edits");
      Settle(ctx, manager, plan.settle_frames);
      return absl::OkStatus();
    }
    case Kind::kMap: {
      bool selected = false;
      RETURN_IF_ERROR(OnUiThread(ctx, [&] {
        auto* editors = manager->GetCurrentEditorSet();
        auto* ow = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                 editor::EditorType::kOverworld)
                           : nullptr;
        if (!ow || !ow->overworld().is_loaded() ||
            EditorName(manager) != "Overworld" ||
            step.map >= ow->DisplayedMapCount())
          return;
        if (step.x >= 0) {
          using Layout = editor::OverworldCanvasLayout;
          ow->LocateOverworldTile(step.map,
                                  Layout::GridX(step.map) * 32 + step.x,
                                  Layout::GridY(step.map) * 32 + step.y);
        } else {
          ow->JumpToMap(step.map);
        }
        selected = ow->current_map_id() == step.map;
        (*record)["map"] = ow->current_map_id();
      }));
      Settle(ctx, manager, plan.settle_frames);
      return selected ? absl::OkStatus()
                      : absl::NotFoundError("Select a loaded Overworld map");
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
      if (step.name.starts_with("cover-") && EditorName(manager) == "Dungeon") {
        RETURN_IF_ERROR(OnUiThread(ctx, [&] {
          auto* editors = manager->GetCurrentEditorSet();
          auto* dungeon = editors
                              ? editors->GetEditorAs<editor::DungeonEditorV2>(
                                    editor::EditorType::kDungeon)
                              : nullptr;
          if (!dungeon)
            return;
          const int id = dungeon->current_room_id();
          auto* viewer = dungeon->GetViewerForRoom(id);
          if (!viewer || viewer->current_room_id() != id || !viewer->rooms())
            return;
          const auto* room = viewer->rooms()->GetIfLoaded(id);
          if (!room)
            return;
          const auto& canvas = viewer->canvas();
          const auto* vp = ImGui::GetMainViewport();
          const auto origin =
              canvas.zero_point() + canvas.scrolling() - vp->Pos;
          auto& state = (*record)["cover"];
          state["room"] = id;
          state["origin"] = {origin.x, origin.y};
          state["viewport"] = {vp->Size.x, vp->Size.y};
          state["zoom"] = canvas.global_scale();
          state["build"] = viewer->mechanic_collision().build_sha();
          state["revision"] = room->composite_source_revision();
          for (const auto& s : room->GetSprites())
            state["sprites"].push_back(
                {s.id(), s.x(), s.y(), s.subtype(), s.layer(), s.key_drop()});
          if (id == 0x38 && step.name.starts_with("cover-sluice-")) {
            const auto& input = viewer->object_interaction();
            auto& probe = state["sluice"];
            probe["select"] = input.mode_manager().GetMode() ==
                              editor::InteractionMode::Select;
            probe["selected"] = input.GetSelectedObjectIndices();
            probe["replace"] = input.IsReplaceArmed();
            probe["objects"] = nlohmann::json::array();
            for (const auto& obj : room->GetTileObjects()) {
              probe["objects"].push_back({obj.id_, obj.x(), obj.y(), obj.size_,
                                          obj.GetLayerValue(),
                                          obj.is_expanded_});
            }
            const auto& fill = room->water_fill_zone();
            probe["mask"] = fill.sram_bit_mask;
            probe["wet"] = nlohmann::json::array();
            for (size_t i = 0; i < fill.tiles.size(); ++i)
              if (fill.tiles[i])
                probe["wet"].push_back(i);
            const auto& collision = room->custom_collision();
            probe["overrides"] = nlohmann::json::array();
            for (size_t i = 0; i < collision.tiles.size(); ++i)
              if (collision.HasOverride(i))
                probe["overrides"].push_back({i, collision.tiles[i]});
          }
          if (step.name.starts_with("cover-dock-")) {
            const Rom* active = manager->GetCurrentRom();
            if (!active || !active->is_loaded() || active != room->rom())
              return;
            state["session"] = manager->GetCurrentSessionId();
            state["descriptor"] = manager->GetCurrentProject()->filepath;
            state["editable"] = active->filename();
            // Hash only the opening and publication boundaries. No file I/O.
            if (step.name == "cover-dock-initial" ||
                step.name == "cover-dock-saved" ||
                step.name == "cover-dock-built")
              state["editable_sha256"] =
                  editor::ComputeRomFileBytesSha256(*active);
            const auto& collision = room->custom_collision();
            state["overrides"] = nlohmann::json::array();
            for (size_t i = 0; i < collision.tiles.size(); ++i) {
              if (collision.HasOverride(i))
                state["overrides"].push_back({i, collision.tiles[i]});
            }
            const auto& ride = viewer->minecart_ride_state();
            const auto& interaction = viewer->object_interaction();
            if (interaction.HasEntitySelection()) {
              const auto selected = interaction.GetSelectedEntity();
              if (selected.type == editor::EntityType::Sprite)
                state["selected_sprite"] = selected.index;
            }
            state["moving"] = ride.move_return_dock_mode;
            state["departure"] = ride.move_dock_stop_tile;
            state["move_error"] = ride.status_is_error;
            state["move_status"] = ride.status_message;
            state["cleared"] = nlohmann::json::array();
            for (const auto& [key, value] : ride.preview_rubble_states) {
              if (value == zelda3::RubbleSimState::kCleared)
                state["cleared"].push_back({key.first, key.second});
            }
            if (ride.active_trace) {
              const auto& trace = *ride.active_trace;
              if (trace.blocking_rubble) {
                const auto& rock = *trace.blocking_rubble;
                state["blocker"] = {rock.room_id, rock.object_index,
                                    rock.tile_x, rock.tile_y};
              }
              state["end"] = {trace.end_room_id, trace.end_tile_x,
                              trace.end_tile_y, trace.end_floor};
              state["steps"] = trace.steps.size();
              state["ride_cells"] = nlohmann::json::array();
              for (const auto& cell : trace.steps)
                state["ride_cells"].push_back(
                    {cell.room_id, cell.tile_x, cell.tile_y, cell.floor});
            }
          }
        }));
      }
      if (EditorName(manager) == "Overworld") {
        RETURN_IF_ERROR(OnUiThread(ctx, [&] {
          auto* editors = manager->GetCurrentEditorSet();
          auto* ow = editors ? editors->GetEditorAs<editor::OverworldEditor>(
                                   editor::EditorType::kOverworld)
                             : nullptr;
          if (!ow || !ow->overworld().is_loaded())
            return;
          const int map = ow->current_map_id();
          auto& state = (*record)["overworld"];
          state["map"] = map;
          // Record the evaluator separately from the brush. Identical Tile16
          // payloads can also be armed as manual stamps.
          if (step.name.starts_with("formation-")) {
            const auto* paint = ow->tile_painting();
            const bool armed = ow->verified_formation_active();
            auto& guard = state["formation"];
            editor::Tile16SelectorSnapshotPeer::ReadStampPage(*ow, guard);
            guard["selection_id"] = paint ? paint->selection_id() : 0;
            guard["active"] = armed;
            if (armed && paint) {
              guard["preview"] = paint->verified_last_headline();
              guard["denial"] = paint->verified_last_denial();
            }
          }
          if (step.name.starts_with("w1-"))
            editor::Tile16SelectorSnapshotPeer::Read(*ow, state["selector"]);
          if (const auto* brush = ow->selection_brush()) {
            state["brush"] = {{"width", brush->width},
                              {"height", brush->height},
                              {"tiles", brush->tile_ids}};
          }
          // Compare the entire active page on press, release, undo and redo.
          // Do not substitute the saved ROM for an unreadable draft.
          std::vector<uint16_t> cells;
          cells.reserve(32 * 32);
          const auto* terrain = ow->IsProjectTerrainMap(map)
                                    ? ow->lyra_canvas_.document()
                                    : nullptr;
          state["project_terrain"] = terrain != nullptr;
          for (int y = 0; y < 32; ++y) {
            for (int x = 0; x < 32; ++x) {
              const auto value = terrain
                                     ? terrain->tile((map - 0xA0) % 8 * 32 + x,
                                                     (map - 0xA0) / 8 * 32 + y)
                                     : ow->ReadLiveMapCell(map, x, y);
              if (!value.ok()) {
                state["unavailable"] = std::string(value.status().message());
                return;
              }
              cells.push_back(*value);
            }
          }
          state["tiles"] = std::move(cells);
        }));
      }
      // Read the selection independently of the pixel timing probe, which
      // stays bound to its original sheet even after a navigation gesture.
      if (EditorName(manager) == "Graphics") {
        RETURN_IF_ERROR(OnUiThread(ctx, [&] {
          auto* editors = manager->GetCurrentEditorSet();
          auto* graphics = editors ? editors->GetGraphicsEditor() : nullptr;
          if (!graphics)
            return;
          auto& state = graphics->mutable_state();
          const auto* target = state.SourceTarget();
          if (!target || !state.source_context)
            return;
          const auto& source = *state.source_context;
          const auto& palette = source.palette_nav;
          (*record)["graphics_focus"] = {
              {"selection", source.nav_summary},
              {"target", source.selected_target},
              {"sheet", target->sheet_id},
              {"tile", target->tile_index},
              {"tool", static_cast<int>(state.current_tool)},
              {"color", state.current_color_index},
              {"brush_size", state.brush_size},
              {"sheet_dirty", state.modified_sheets.contains(target->sheet_id)},
              {"palette_available", palette.available},
              {"saved_row", palette.saved},
              {"shown_row", palette.shown},
              {"preview", palette.dirty},
              {"scope", palette.scope}};
        }));
      }
      auto& workspace = manager->window_manager();
      const auto session = manager->GetCurrentSessionId();
      for (const auto& id : workspace.GetVisibleWindowIds(session)) {
        const auto name = workspace.GetWorkspaceWindowName(session, id);
        const auto* window = ImGui::FindWindowByName(name.c_str());
        const bool drawn = window && (window->Active || window->WasActive) &&
                           !window->Hidden && !window->Collapsed &&
                           (!window->DockIsActive || window->DockTabIsVisible);
        auto& info = (*record)["panels"][id];
        info["drawn"] = drawn;
        info["pinned"] = workspace.IsWindowPinned(session, id);
        if (drawn) {
          info["floating"] = !window->DockIsActive;
          info["bounds"] = {window->Pos.x, window->Pos.y, window->Size.x,
                            window->Size.y};
        }
      }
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
    if (keep_going)
      keep_going = every_step_ok =
          OnUiThread(ctx, [] { UiPreviewTiming::Start(); }).ok();
    const auto plan_start = std::chrono::steady_clock::now();
    const auto graphics = std::make_shared<GraphicsSamples>();
    graphics->start = plan_start;
    for (size_t i = 0; keep_going && i < plan->steps.size(); ++i) {
      const auto& step = plan->steps[i];
      json record = {{"index", i}, {"do", step.action}};
      if (!step.name.empty())
        record["name"] = step.name;
      const auto started = std::chrono::steady_clock::now();
      record["start_us"] =
          std::chrono::duration_cast<std::chrono::microseconds>(started -
                                                                plan_start)
              .count();
      record["frame_begin"] = ctx->UiContext->FrameCount;
      const absl::Status status =
          RunStep(ctx, *plan, step, controller, manager, &record, graphics);
      record["frame_end"] = ctx->UiContext->FrameCount;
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
    auto timings = std::make_shared<UiPreviewTiming::Results>();
    if (OnUiThread(ctx, [timings] {
          *timings = UiPreviewTiming::Stop();
        }).ok()) {
      result["preview_skipped"] = timings->skipped;
      for (const auto& sample : timings->samples)
        result["preview_present"].push_back(
            {{"surface", sample.surface},
             {"choice", sample.choice},
             {"elapsed_us", sample.elapsed_us}});
    }
    graphics->Report(result);
    result["ok"] = every_step_ok;
  }
  WriteJson(result_path, result);

  if (manager != nullptr) {
    manager->Quit();
    // Only explicit Save steps persist. Drop uncommitted scratch changes.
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
