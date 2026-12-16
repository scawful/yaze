#include "app/editor/sprite/sprite_editor.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <exception>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/editor/agent/review_board.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"
#include "zelda3/playtest/gameplay_regression.h"

namespace yaze::editor {
namespace {

using zelda3::playtest::GameplayCheck;
using zelda3::playtest::GameplayReport;

// The task owns its paths and CPU results only. Discarding a future on a ROM
// change or a new selection neither waits for disk I/O nor lets the old job
// post back to an editor that may have been destroyed.
template <typename Read>
auto ReadInBackground(Read read) {
  std::packaged_task<decltype(read())()> task(std::move(read));
  auto result = task.get_future();
  std::thread(std::move(task)).detach();
  return result;
}

template <typename T>
bool Ready(const std::future<T>& future) {
  return future.valid() &&
         future.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

using FrameData = absl::StatusOr<ReviewBoardImage>;
FrameData ReadFrame(const std::string& path) {
  if (path.empty())
    return ReviewBoardImage{};
  return LoadPlanReferencePng(path);
}

struct FramePreview {
  std::unique_ptr<gfx::Bitmap> bitmap;
  std::string error;

  ~FramePreview() { Clear(); }

  void Clear() {
    if (bitmap)
      gfx::Arena::Get().RetireBitmap(*bitmap);
    bitmap.reset();
    error.clear();
  }

  void Upload(const FrameData& frame) {
    if (!frame.ok()) {
      error = std::string(frame.status().message());
      return;
    }
    if (!frame->rgba)
      return;
    bitmap = std::make_unique<gfx::Bitmap>();
    bitmap->Create(frame->width, frame->height, 32, *frame->rgba);
    if (!bitmap->is_active()) {
      Clear();
      error = tr("Unable to prepare the recorded image.");
      return;
    }
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, bitmap.get());
  }
};

void DrawFirstDifferences(const GameplayCheck& check) {
  std::string line;
  auto add = [&line](const char* label, int frame) {
    if (frame < 0)
      return;
    if (!line.empty())
      line += "   ·   ";
    line += absl::StrFormat("%s %d", label, frame);
  };
  add(tr("Scene"), check.first_scene);
  add(tr("Tick"), check.first_tick);
  add(tr("Actor"), check.first_actor);
  add(tr("Camera"), check.first_camera);
  add(tr("Player"), check.first_player);
  add("OAM", check.first_oam);
  add(tr("Pixels"), check.first_pixels);
  add("HP", check.first_hp);
  if (!line.empty()) {
    ImGui::TextDisabled("%s", tr("First differences by frame"));
    ImGui::TextWrapped("%s", line.c_str());
  }
}

}  // namespace

struct SpriteEditor::GameplayReview {
  const Rom* rom = nullptr;  // Identity only, never accessed by a worker.
  std::string project_file;
  size_t session = 0;
  std::string suite;
  std::string error;
  std::future<absl::StatusOr<GameplayReport>> pending;
  GameplayReport report;
  int selected = -1;
  int preview = -1;
  bool reset_scroll = false;
  int zoom = 0;
  std::array<FramePreview, 2> frames;
  std::future<std::array<FrameData, 2>> loading;
  std::pair<int, int> loading_for{-1, -1};

  void ClearFrames() {
    for (auto& frame : frames)
      frame.Clear();
  }

  void Reset() {
    ClearFrames();
    selected = preview = -1;
    report = {};
    pending = {};
    loading = {};
    error.clear();
  }

  void LoadSelection() {
    const auto& check = report.checks[selected];
    const auto* pair = preview < 0 ? nullptr : &check.previews[preview];
    const auto& before = pair ? pair->baseline_image : check.baseline_image;
    const auto& after = pair ? pair->image : check.image;
    if (before.empty() && after.empty())
      return;
    loading_for = {selected, preview};
    try {
      loading = ReadInBackground([before, after] {
        return std::array{ReadFrame(before), ReadFrame(after)};
      });
    } catch (const std::exception& e) {
      frames[0].error = e.what();
    }
  }

  void SelectPreview(int index) {
    ClearFrames();
    preview = index;
    // Keep only one decode in flight while navigating a long results list.
    if (!loading.valid())
      LoadSelection();
  }

  void Select(int row) {
    if (row == selected)
      return;
    selected = row;
    reset_scroll = true;
    // Open the service's default frame. A change to OAM or an actor can
    // coincide with the first visible change, so prefer Pixels in a tie.
    const auto& check = report.checks[row];
    int initial = -1;
    for (int i = 0; i < static_cast<int>(check.previews.size()); ++i) {
      const auto& pair = check.previews[i];
      if (pair.image == check.image &&
          pair.baseline_image == check.baseline_image &&
          (initial < 0 || pair.label == "Pixels"))
        initial = i;
    }
    SelectPreview(initial);
  }

  void Poll() {
    if (Ready(pending)) {
      try {
        auto result = pending.get();
        if (!result.ok()) {
          error = std::string(result.status().message());
          return;
        }
        report = std::move(*result);
        if (report.checks.empty()) {
          error = tr("The suite contains no checks.");
          return;
        }
        int focus = 0;
        for (int i = 0; i < static_cast<int>(report.checks.size()); ++i) {
          if (report.checks[i].status == "fail") {
            focus = i;
            break;
          }
          if (report.checks[i].status == "incomplete" &&
              report.checks[focus].status == "pass")
            focus = i;
        }
        Select(focus);
      } catch (const std::exception& e) {
        error = e.what();
      }
    }
    if (Ready(loading)) {
      const bool current = loading_for == std::pair{selected, preview};
      try {
        const auto data = loading.get();
        if (current) {
          for (size_t i = 0; i < frames.size(); ++i)
            frames[i].Upload(data[i]);
        }
      } catch (const std::exception& e) {
        if (current)
          frames[0].error = e.what();
      }
      if (!current)
        LoadSelection();
    }
  }

  void DrawControls() {
    const bool busy = pending.valid();
    {
      gui::DisabledScope disabled(busy);
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::InputTextWithHint("##suite",
                                   tr("Path to a gameplay suite JSON"), &suite))
        Reset();
      gui::AutoRegisterLastItem("input", "gameplay_suite_path");
      if (!suite.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("%s", suite.c_str());
      if (ImGui::Button(tr("Browse..."))) {
        const auto path = util::FileDialogWrapper::ShowOpenFileDialog(
            {{{"Gameplay checks", "json"}}});
        if (!path.empty()) {
          Reset();
          suite = path;
        }
      }
      if (!project_file.empty()) {
        ImGui::SameLine();
        if (ImGui::Button(tr("Project suite"))) {
          Reset();
          suite = zelda3::playtest::ProjectGameplaySuite(project_file);
          if (suite.empty())
            error =
                tr("No .workspace/yaze/gameplay-checks.json was found in this "
                   "project.");
        }
      }
      ImGui::SameLine();
      gui::DisabledScope empty_path(suite.empty());
      if (ImGui::Button(tr("Run checks"))) {
        Reset();
        try {
          pending = ReadInBackground([path = suite] {
            return zelda3::playtest::CheckGameplaySuite(path);
          });
        } catch (const std::exception& e) {
          error = e.what();
        }
      }
      gui::AutoRegisterLastItem("button", "run_gameplay_checks");
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Close")))
      ImGui::CloseCurrentPopup();

    ImGui::Separator();
    if (pending.valid()) {
      ImGui::TextWrapped("%s", tr("Checking recordings… You can close this "
                                  "view and return while checks run."));
    } else if (!error.empty()) {
      gui::TextWrapScope wrap;
      ImGui::TextColored(gui::GetErrorColor(), "%s", error.c_str());
      if (ImGui::SmallButton(tr("Copy error")))
        ImGui::SetClipboardText(error.c_str());
      gui::AutoRegisterLastItem("button", "gameplay_check_error");
    } else if (report.checks.empty()) {
      ImGui::TextWrapped(
          "%s", tr("Choose a suite and run it to check sprite arrivals, "
                   "recorded poses and changes to earlier gameplay."));
    }
  }

  void DrawResults() {
    const int count = static_cast<int>(report.checks.size());
    int passed = 0;
    int failed = 0;
    for (const auto& check : report.checks) {
      passed += check.status == "pass";
      failed += check.status == "fail";
    }
    ImGui::Text("%d passed   ·   %d failed   ·   %d incomplete", passed, failed,
                count - passed - failed);
    const float height =
        (std::min(count, 5) + 1) *
            (ImGui::GetTextLineHeight() + 2 * ImGui::GetStyle().CellPadding.y) +
        4;
    if (!ImGui::BeginTable("##checks", 3,
                           ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                               ImGuiTableFlags_BordersInnerV,
                           ImVec2(0, height)))
      return;
    const float em = ImGui::GetFontSize();
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("Result"), ImGuiTableColumnFlags_WidthFixed,
                            6.0f * em);
    ImGui::TableSetupColumn(tr("Check"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("First frame"), ImGuiTableColumnFlags_WidthFixed,
                            6.0f * em);
    ImGui::TableHeadersRow();
    for (int i = 0; i < count; ++i) {
      gui::IdScope id(i);
      const auto& check = report.checks[i];
      ImGui::TableNextRow();
      if (i == selected)
        ImGui::TableSetBgColor(
            ImGuiTableBgTarget_RowBg1,
            ImGui::GetColorU32(ImGuiCol_HeaderActive, 0.55f));
      ImGui::TableNextColumn();
      {
        const gui::StyleColorGuard color(
            ImGuiCol_Text, check.status == "pass"   ? gui::GetSuccessColor()
                           : check.status == "fail" ? gui::GetErrorColor()
                                                    : gui::GetWarningColor());
        if (ImGui::Selectable(check.status.c_str(), i == selected,
                              ImGuiSelectableFlags_SpanAllColumns |
                                  ImGuiSelectableFlags_NoAutoClosePopups))
          Select(i);
        gui::AutoRegisterLastItem("selectable",
                                  absl::StrFormat("gameplay_check_%d", i),
                                  check.name + " · " + check.status);
      }
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(check.name.c_str());
      ImGui::TableNextColumn();
      if (check.first_frame >= 0)
        ImGui::Text("%d", check.first_frame);
      else
        ImGui::TextDisabled("—");
      if (i == selected && reset_scroll)
        ImGui::SetScrollHereY();
    }
    ImGui::EndTable();
  }

  void DrawPreviewChoices(const GameplayCheck& check) {
    if (check.previews.empty()) {
      DrawFirstDifferences(check);
      return;
    }
    ImGui::TextDisabled("%s",
                        tr("First differences by frame · select to compare"));
    const auto& style = ImGui::GetStyle();
    const float right =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    for (int i = 0; i < static_cast<int>(check.previews.size()); ++i) {
      const auto& pair = check.previews[i];
      const auto label = absl::StrFormat("%s %d", pair.label, pair.frame);
      const float width = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x +
                          ImGui::CalcTextSize(label.c_str()).x;
      if (i > 0 &&
          ImGui::GetItemRectMax().x + style.ItemSpacing.x + width <= right)
        ImGui::SameLine();
      if (ImGui::RadioButton(label.c_str(), i == preview) && i != preview)
        SelectPreview(i);
      gui::AutoRegisterLastItem("radio", "gameplay_preview_" + pair.label,
                                label);
    }
  }

  void DrawFrames(const GameplayCheck& check) {
    if (loading.valid()) {
      ImGui::TextDisabled("%s", tr("Loading frames…"));
      return;
    }
    const bool no_pair =
        preview < 0 ? check.image.empty() && check.baseline_image.empty()
                    : check.previews[preview].image.empty() &&
                          check.previews[preview].baseline_image.empty();
    if (no_pair) {
      ImGui::TextDisabled(
          "%s", tr("No paired frame was recorded for this observation."));
      return;
    }
    int width = 0;
    int height = 0;
    for (const auto& frame : frames) {
      if (!frame.error.empty()) {
        gui::TextWrapScope wrap;
        ImGui::TextColored(gui::GetWarningColor(), "%s", frame.error.c_str());
      }
      if (frame.bitmap) {
        width += frame.bitmap->width();
        height = std::max(height, static_cast<int>(frame.bitmap->height()));
      }
    }
    if (!width || !height)
      return;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
    const char* scales[] = {tr("Fit"), "1x", "2x", "3x"};
    ImGui::Combo(tr("Image scale"), &zoom, scales, IM_ARRAYSIZE(scales));
    const ImVec2 room = ImGui::GetContentRegionAvail();
    const float fit_x = (room.x - ImGui::GetStyle().ItemSpacing.x) / width;
    const float fit_y =
        (room.y - ImGui::GetTextLineHeightWithSpacing()) / height;
    const float fit = std::max(0.1f, std::min(fit_x, std::max(1.f, fit_y)));
    const float scale =
        zoom ? zoom : (fit < 1.0f ? fit : std::min(3.0f, std::floor(fit)));
    for (size_t i = 0; i < frames.size(); ++i) {
      const auto& bitmap = frames[i].bitmap;
      if (!bitmap)
        continue;
      if (i == 1 && frames.front().bitmap)
        ImGui::SameLine();
      ImGui::BeginGroup();
      const auto& hash = i ? check.run_sha256 : check.baseline_sha256;
      const bool visit =
          check.kind == "arrival" && !check.baseline_image.empty();
      const char* label = visit ? (i ? tr("Return") : tr("Arrival"))
                                : (i ? tr("Run") : tr("Baseline"));
      ImGui::TextDisabled("%s   %.12s", label, hash.c_str());
      if (bitmap->texture())
        ImGui::Image((ImTextureID)(intptr_t)bitmap->texture(),
                     ImVec2(bitmap->width() * scale, bitmap->height() * scale));
      else
        ImGui::TextDisabled("%s", tr("Preparing image…"));
      ImGui::EndGroup();
    }
  }

  void Draw() {
    Poll();
    ImGui::TextWrapped(
        "%s", tr("Results apply to the recorded cartridges. After a build, "
                 "capture the same inputs again and update the suite."));
    DrawControls();
    if (selected < 0)
      return;
    DrawResults();
    const auto& check = report.checks[selected];
    if (reset_scroll) {
      ImGui::SetNextWindowScroll(ImVec2(0, 0));
      reset_scroll = false;
    }
    if (ImGui::BeginChild("##evidence", ImVec2(0, 0), ImGuiChildFlags_None,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      ImGui::TextWrapped("%s", check.name.c_str());
      ImGui::TextDisabled("%s   ·   %d frames checked", check.kind.c_str(),
                          check.frames_checked);
      if (check.kind == "timeline") {
        ImGui::TextWrapped("%s", tr("Timing and movement only. Use a control "
                                    "check to compare pixels and OAM."));
      }
      if (preview >= 0 && check.status != "incomplete") {
        ImGui::TextWrapped("%s", check.previews[preview].detail.c_str());
      } else {
        ImGui::TextWrapped("%s", check.summary.c_str());
      }
      DrawPreviewChoices(check);
      if (ImGui::TreeNode(tr("Details and cartridge hashes"))) {
        for (const auto& line : check.details)
          ImGui::TextWrapped("%s", line.c_str());
        if (!check.baseline_sha256.empty())
          ImGui::TextWrapped("Baseline   %s", check.baseline_sha256.c_str());
        if (!check.run_sha256.empty())
          ImGui::TextWrapped("Run   %s", check.run_sha256.c_str());
        ImGui::TreePop();
      }
      DrawFrames(check);
    }
    ImGui::EndChild();
  }
};

void SpriteEditor::DrawGameplayChecks() {
  const char* title = tr("Gameplay checks###sprite_gameplay_review");
  if (ImGui::Button(tr("Gameplay checks")))
    ImGui::OpenPopup(title);
  gui::AutoRegisterLastItem("button", "sprite_gameplay_checks");
  const auto* active = project();
  if (gameplay_review_ &&
      (gameplay_review_->rom != rom_ ||
       gameplay_review_->session != dependencies_.session_id ||
       (active ? gameplay_review_->project_file != active->filepath
               : !gameplay_review_->project_file.empty()))) {
    gameplay_review_.reset();
  }
  if (!ImGui::IsPopupOpen(title)) {
    if (gameplay_review_ && gameplay_review_->pending.valid()) {
      ImGui::SameLine();
      ImGui::TextDisabled("%s", Ready(gameplay_review_->pending)
                                    ? tr("Review ready")
                                    : tr("Checking…"));
    }
    return;
  }
  if (!gameplay_review_) {
    gameplay_review_ = std::make_shared<GameplayReview>();
    gameplay_review_->rom = rom_;
    if (active)
      gameplay_review_->project_file = active->filepath;
    gameplay_review_->session = dependencies_.session_id;
    gameplay_review_->suite =
        zelda3::playtest::ProjectGameplaySuite(gameplay_review_->project_file);
  }
  const auto* viewport = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Appearing,
                          ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(
      ImVec2(std::min(1180.0f, viewport->WorkSize.x * 0.95f),
             std::min(1080.0f, viewport->WorkSize.y * 0.95f)),
      ImGuiCond_Appearing);
  bool open = true;
  if (ImGui::BeginPopupModal(title, &open)) {
    {
      gui::IdScope project_scope(gameplay_review_->project_file.c_str());
      gameplay_review_->Draw();
    }
    ImGui::EndPopup();
  }
}

}  // namespace yaze::editor
