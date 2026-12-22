#include "app/editor/core/bring_in_view.h"

#include <algorithm>
#include <array>
#include <string>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"

namespace yaze::editor {
namespace {

constexpr double kRefreshSeconds = 0.5;

struct StateText {
  const char* icon;
  const char* label;
  const char* help;
  ImVec4 color;
};

StateText Describe(BringInState state) {
  switch (state) {
    case BringInState::kReady:
      return {ICON_MD_CALL_MERGE, tr("Ready"),
              tr("Nothing of yours is in the way."), gui::GetInfoColor()};
    case BringInState::kConflict:
      return {ICON_MD_WARNING, tr("Choose"),
              tr("You both changed the same part. Pick Mine or Theirs below."),
              gui::GetWarningColor()};
    case BringInState::kBroughtIn:
      return {ICON_MD_CHECK, tr("In"), tr("Yours has these changes."),
              gui::GetSuccessColor()};
    case BringInState::kKeptMine:
      return {ICON_MD_PERSON, tr("Kept mine"),
              tr("You turned these changes down."), gui::GetDisabledColor()};
    case BringInState::kUnsupported:
      return {ICON_MD_BLOCK, tr("Can't bring in"), "", gui::GetDisabledColor()};
  }
  return {};
}

StateText Describe(BringInState state, bool versions) {
  if (versions && state == BringInState::kReady) {
    return {ICON_MD_HISTORY, tr("Different"),
            tr("This version differs from the open one."), gui::GetInfoColor()};
  }
  if (versions && state == BringInState::kBroughtIn) {
    return {ICON_MD_CHECK, tr("Open now"), tr("The open one has this content."),
            gui::GetSuccessColor()};
  }
  return Describe(state);
}

void Tooltip(const std::string& text) {
  if (!text.empty() &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled |
                           ImGuiHoveredFlags_DelayShort)) {
    ImGui::SetTooltip("%s", text.c_str());
  }
}

std::string Names(const std::vector<BringInModel::Part>& parts) {
  return absl::StrJoin(parts, ", ", [](std::string* out, const auto& part) {
    out->append(part.name);
  });
}

}  // namespace

void BringInView::Draw(BringInModel& model) {
  if (model.can_edit() && ImGui::GetTime() >= next_refresh_) {
    model.Refresh();
    next_refresh_ = ImGui::GetTime() + kRefreshSeconds;
    // Undo took some of it back, so the message no longer holds.
    if (!failed_ && model.count(BringInState::kBroughtIn) != message_count_)
      message_.clear();
  }
  if (model.count() == 0) {
    const auto words = model.words();
    gui::EmptyStateOptions empty;
    empty.icon = ICON_MD_CHECK;
    empty.title = words.none;
    empty.detail = words.none_help;
    empty.compact = true;
    gui::DrawEmptyState(empty);
    return;
  }
  if (!model.contains(selected_))
    selected_ = -1;

  if (!model.words().versions)
    DrawActions(model);
  const auto parts = selected_ >= 0 ? model.parts(selected_)
                                    : std::vector<BringInModel::Part>();
  const float row = ImGui::GetFrameHeightWithSpacing();
  const float detail =
      selected_ >= 0 ? row * static_cast<float>(parts.size() + 2) : row;
  DrawList(model,
           std::max(row * 4.0f, ImGui::GetContentRegionAvail().y - detail));
  DrawParts(model, parts);
}

void BringInView::DrawActions(BringInModel& model) {
  const int ready = model.count(BringInState::kReady);
  const int conflicts = model.count(BringInState::kConflict);
  {
    gui::DisabledScope disabled(!model.can_edit() || ready == 0);
    const auto label =
        absl::StrFormat("%s %s (%d)###BringInReady", ICON_MD_CALL_MERGE,
                        tr("Bring in ready"), ready);
    if (gui::PrimaryButton(label.c_str())) {
      const auto result = model.BringInAll();
      failed_ = !result.status.ok();
      message_ = absl::StrFormat("%s: %d. %s", model.words().brought_in,
                                 result.brought_in,
                                 tr("Undo takes them back one at a time."));
      if (failed_)
        message_ += " " + std::string(result.status.message());
      message_count_ = model.count(BringInState::kBroughtIn);
    }
  }
  Tooltip(!model.can_edit() ? tr("Return to the project this was opened from.")
          : ready == 0
              ? tr("Nothing is ready. Those marked Choose need a pick first.")
              : tr("Adds everything marked Ready to your open project. Your "
                   "other edits stay. Nothing is saved until File > Save."));
  if (conflicts > 0) {
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    gui::ColoredText(
        absl::StrFormat("%d %s", conflicts, tr("to choose")).c_str(),
        gui::GetWarningColor());
  }
  if (!model.has_base()) {
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", tr("No common start"));
    Tooltip(
        tr("Yaze does not have the version both copies started from, so it "
           "asks about every difference."));
  }
}

void BringInView::DrawList(BringInModel& model, float height) {
  constexpr ImGuiTableFlags kFlags =
      ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
      ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable;
  if (!ImGui::BeginTable("##bring_in_list", 3, kFlags, ImVec2(0, height)))
    return;
  ImGui::TableSetupColumn(model.words().column,
                          ImGuiTableColumnFlags_WidthStretch, 5);
  ImGui::TableSetupColumn(tr("Changed"), ImGuiTableColumnFlags_WidthStretch, 2);
  ImGui::TableSetupColumn(tr("Status"), ImGuiTableColumnFlags_WidthFixed,
                          gui::ScaledPx(120.0f));
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableHeadersRow();
  ImGuiListClipper clip;
  clip.Begin(model.count());
  while (clip.Step()) {
    for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
      const int id = model.id(i);
      gui::IdScope scope(id);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      const auto name = model.name(id) + "###entry";
      if (ImGui::Selectable(name.c_str(), selected_ == id,
                            ImGuiSelectableFlags_SpanAllColumns)) {
        selected_ = id;
        if (model.can_edit())
          model.Show(id);
      }
      Tooltip(model.name(id));
      ImGui::TableNextColumn();
      const auto changed = Names(model.parts(id));
      ImGui::TextUnformatted(changed.c_str());
      Tooltip(changed);
      ImGui::TableNextColumn();
      const auto text = Describe(model.state(id), model.words().versions);
      gui::ColoredText(absl::StrFormat("%s %s", text.icon, text.label).c_str(),
                       text.color);
      const auto reason = model.reason(id);
      Tooltip(reason.empty() ? text.help : reason);
    }
  }
  ImGui::EndTable();
}

void BringInView::DrawParts(BringInModel& model,
                            const std::vector<BringInModel::Part>& parts) {
  const auto words = model.words();
  if (selected_ < 0) {
    if (message_.empty()) {
      ImGui::TextDisabled("%s", words.select);
      return;
    }
  } else if (parts.empty()) {
    ImGui::TextWrapped("%s", model.reason(selected_).c_str());
  } else if (ImGui::BeginTable("##bring_in_parts", 3,
                               ImGuiTableFlags_SizingFixedFit)) {
    ImGui::TableSetupColumn("part");
    ImGui::TableSetupColumn("choice");
    ImGui::TableSetupColumn("change", ImGuiTableColumnFlags_WidthStretch);
    for (const auto& part : parts) {
      const auto reason = part.blocked ? model.reason(selected_) : "";
      gui::IdScope id(part.index);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(part.name);
      ImGui::TableNextColumn();
      if (part.state == BringInPartState::kBroughtIn) {
        ImGui::AlignTextToFramePadding();
        gui::ColoredText(ICON_MD_CHECK, gui::GetSuccessColor());
        Tooltip(tr("Yours already matches."));
        ImGui::TableNextColumn();
        continue;
      }
      const bool theirs =
          !part.blocked && (part.choice == BringInPartChoice::kTheirs ||
                            (part.choice == BringInPartChoice::kDefault &&
                             part.state == BringInPartState::kTheirs));
      const bool mine = part.blocked || part.choice == BringInPartChoice::kMine;
      {
        gui::DisabledScope disabled(part.blocked || !model.can_edit());
        if (gui::ToggleButton(words.versions ? tr("Now") : tr("Mine"), mine))
          model.Choose(selected_, part.index, BringInPartChoice::kMine);
        Tooltip(part.blocked ? reason : tr("Keep this part as you have it."));
        ImGui::SameLine();
        if (gui::ToggleButton(words.versions ? tr("Then") : tr("Theirs"),
                              theirs))
          model.Choose(selected_, part.index, BringInPartChoice::kTheirs);
        Tooltip(part.blocked     ? reason
                : words.versions ? tr("Put this part back.")
                                 : tr("Use their version of this part."));
      }
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      if (part.state == BringInPartState::kConflict && !words.versions) {
        gui::ColoredText(ICON_MD_WARNING, gui::GetWarningColor());
        Tooltip(model.has_base() ? tr("You both changed this.")
                                 : tr("The two copies differ here."));
        ImGui::SameLine();
      }
      ImGui::TextUnformatted(model.change(selected_, part.index).c_str());
      Tooltip(words.versions ? tr("Now -> then") : tr("Yours -> theirs"));
    }
    ImGui::EndTable();
  }

  if (!parts.empty()) {
    const auto state = model.state(selected_);
    gui::DisabledScope disabled(!model.can_edit() ||
                                state != BringInState::kReady);
    if (ImGui::Button(words.bring_in)) {
      const auto status = model.BringIn(selected_);
      failed_ = !status.ok();
      message_ =
          failed_ ? std::string(status.message())
                  : absl::StrFormat(
                        "%s: %s", model.name(selected_),
                        words.versions ? tr("Restored. Undo takes it back.")
                                       : tr("Brought in. Undo takes it back."));
      message_count_ = model.count(BringInState::kBroughtIn);
    }
    Tooltip(state == BringInState::kConflict
                ? tr("Pick Mine or Theirs for each marked part first.")
                : Describe(state, words.versions).help);
    ImGui::SameLine();
  }
  if (!message_.empty()) {
    ImGui::AlignTextToFramePadding();
    gui::StyleColorGuard color(
        ImGuiCol_Text, failed_ ? gui::GetErrorColor()
                               : ImGui::GetStyleColorVec4(ImGuiCol_Text));
    ImGui::TextWrapped("%s", message_.c_str());
  } else {
    ImGui::NewLine();
  }
}

}  // namespace yaze::editor
