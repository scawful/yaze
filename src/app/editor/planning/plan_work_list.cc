#include "app/editor/planning/plan_work_list.h"

#include <algorithm>
#include <system_error>

#include "app/gui/core/icons.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"

namespace yaze::editor {
namespace fs = std::filesystem;

void PlanWorkList::Refresh(const std::string& plan_path, double now,
                           bool force) {
  if (plan_path_ != plan_path) {
    *this = PlanWorkList{};
    plan_path_ = plan_path;
    force = true;
  }
  if (plan_path.empty() || (!force && now < refresh_at_))
    return;
  refresh_at_ = now + 3;
  auto path = PlanWorkSnapshot::PathForPlan(plan_path);
  std::error_code ec;
  if (!fs::is_regular_file(fs::symlink_status(path, ec))) {
    snapshot_ = {};
    error_.clear();
    mtime_ = {};
    selected_.clear();
    return;
  }
  const auto updated = fs::last_write_time(path, ec);
  if (!ec && !force && updated == mtime_ && !snapshot_.as_of.empty())
    return;
  snapshot_ = {};
  auto result = PlanWorkSnapshot::Load(plan_path);
  if (!result.ok()) {
    error_ = std::string(result.status().message());
    return;
  }
  snapshot_ = std::move(*result);
  mtime_ = updated;
  error_.clear();
  copied_until_ = 0;
}

std::string PlanWorkList::Draw(const std::string& plan_path,
                               std::string_view saved) {
  const double now = ImGui::GetTime();
  Refresh(plan_path, now);
  if (!error_.empty()) {
    ImGui::PushTextWrapPos(0.f);
    gui::ColoredText(error_.c_str(), gui::GetWarningColor());
    ImGui::PopTextWrapPos();
    return {};
  }
  if (snapshot_.items.empty())
    return {};
  std::string jump;
  const float em = ImGui::GetFontSize();
  const auto& style = ImGui::GetStyle();
  const float button = ImGui::GetFrameHeight();
  ImGui::SeparatorText("Project work");
  ImGui::SetNextItemWidth(std::max(
      1.f, ImGui::GetContentRegionAvail().x - button - style.ItemSpacing.x));
  ImGui::InputTextWithHint("##work-search", "Find a level, owner or room",
                           &filter_);
  ImGui::SameLine();
  if (gui::CenteredIconButton(ICON_MD_REFRESH "##ReloadWork", button))
    Refresh(plan_path, now, true);
  ImGui::SetItemTooltip("Reload the project work report");
  if (snapshot_.items.empty())
    return {};
  ImGui::TextDisabled("%s", snapshot_.as_of.c_str());
  if (!snapshot_.MatchesSave(saved)) {
    ImGui::PushTextWrapPos(0.f);
    gui::ColoredText("Save mismatch or unknown. Recheck before merging.",
                     gui::GetWarningColor());
    ImGui::PopTextWrapPos();
  }
  const PlanWorkItem* focus = nullptr;
  size_t count = 0;
  for (const auto& item : snapshot_.items) {
    if (!item.Matches(filter_))
      continue;
    if (!focus || item.id == selected_)
      focus = &item;
    ++count;
  }
  if (!focus) {
    ImGui::TextDisabled("No matching work");
    return {};
  }
  if (count > 1 &&
      ImGui::BeginListBox("##work-areas",
                          ImVec2(-1, ImGui::GetTextLineHeightWithSpacing() *
                                             std::min<size_t>(count, 6) +
                                         style.FramePadding.y * 2))) {
    const float tag =
        ImGui::CalcTextSize("Blocked").x + style.ItemInnerSpacing.x * 2;
    for (const auto& item : snapshot_.items) {
      if (!item.Matches(filter_))
        continue;
      ImGui::PushID(item.id.c_str());
      const auto pos = ImGui::GetCursorScreenPos();
      const float width = ImGui::GetContentRegionAvail().x;
      if (ImGui::Selectable("##area", focus == &item)) {
        selected_ = item.id;
        focus = &item;
        copied_until_ = 0;
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s\n%s", item.title.c_str(), item.owner.c_str());
      auto* draw = ImGui::GetWindowDrawList();
      draw->AddText(pos, ImGui::GetColorU32(ImGuiCol_TextDisabled),
                    item.state.c_str());
      draw->PushClipRect({pos.x + tag, pos.y},
                         {pos.x + std::max(tag, width), pos.y + em}, true);
      draw->AddText({pos.x + tag, pos.y}, ImGui::GetColorU32(ImGuiCol_Text),
                    item.title.c_str());
      draw->PopClipRect();
      ImGui::PopID();
    }
    ImGui::EndListBox();
  }
  if (selected_ != focus->id) {
    selected_ = focus->id;
    copied_until_ = 0;
  }
  ImGui::TextWrapped("%s", focus->title.c_str());
  ImGui::PushTextWrapPos(0.f);
  if (count == 1)
    ImGui::TextDisabled("%s · %s", focus->state.c_str(), focus->owner.c_str());
  else
    ImGui::TextDisabled("%s", focus->owner.c_str());
  ImGui::PopTextWrapPos();
  bool first = true;
  for (const auto& target : focus->targets) {
    const auto label = core::PlanWorkTargetLabel(target);
    if (!first && ImGui::GetContentRegionAvail().x +
                          ImGui::GetCursorScreenPos().x -
                          ImGui::GetItemRectMax().x >
                      ImGui::CalcTextSize(label.c_str()).x +
                          2 * style.FramePadding.x + style.ItemSpacing.x)
      ImGui::SameLine();
    if (ImGui::SmallButton(label.c_str()))
      jump = target;
    ImGui::SetItemTooltip(
        "Open the current project here. No changes are applied.");
    first = false;
  }
  ImGui::TextWrapped("%s", focus->change.c_str());
  ImGui::Spacing();
  ImGui::TextDisabled("In Yaze");
  ImGui::TextWrapped("%s", focus->edit.c_str());
  ImGui::Spacing();
  ImGui::TextDisabled("Last check");
  ImGui::TextWrapped("%s", focus->proof.c_str());
  ImGui::Spacing();
  ImGui::TextDisabled("Next");
  ImGui::TextWrapped("%s", focus->next.c_str());
  if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy request")) {
    ImGui::SetClipboardText(snapshot_.Brief(*focus).c_str());
    copied_until_ = now + 2.0;
  }
  ImGui::SetItemTooltip(
      "Copy this task, checks and cleanup steps. Nothing is sent.");
  if (copied_until_ > now) {
    ImGui::SameLine();
    ImGui::TextDisabled("Copied");
  }
  if (ImGui::TreeNode("Checks and cleanup")) {
    ImGui::TextWrapped("%s", focus->check.c_str());
    ImGui::TextWrapped("%s", focus->cleanup.c_str());
    ImGui::TreePop();
  }
  ImGui::Spacing();
  return jump;
}

}  // namespace yaze::editor
