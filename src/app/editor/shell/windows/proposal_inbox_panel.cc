#include "app/editor/shell/windows/proposal_inbox_panel.h"

#include <algorithm>
#include <system_error>

#include "absl/strings/match.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/file_util.h"

namespace yaze::editor {
namespace {
using State = core::ProposalQueueState;

bool InHistory(State state) {
  return state == State::kApplied || state == State::kDismissed;
}

const char* StateLabel(State state) {
  switch (state) {
    case State::kQueued:
      return "New";
    case State::kInReview:
      return "In review";
    case State::kLater:
      return "Later";
    case State::kApplied:
      return "Applied";
    case State::kDismissed:
      return "Dismissed";
  }
  return "";
}

const char* KindLabel(std::string_view kind) {
  if (kind == "workbench")
    return "Workbench draft";
  if (kind == "actor")
    return "Actor";
  if (kind == "dungeon")
    return "Dungeon";
  if (kind == "overworld")
    return "Overworld";
  return "Private ROM";
}

void NextAction(const char* label) {
  const auto& style = ImGui::GetStyle();
  const float width = ImGui::CalcTextSize(label).x + 2 * style.FramePadding.x;
  const auto right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + width <= right)
    ImGui::SameLine();
}
}  // namespace

void ProposalInboxPanel::Poll(const project::YazeProject* project, bool force) {
  const auto now = std::chrono::steady_clock::now();
  const bool project_changed =
      project ? project_path_ != project->filepath : !project_path_.empty();
  if (!force && !project_changed && !refresh_requested_ && now < next_check_)
    return;
  next_check_ = now + std::chrono::seconds(5);
  const auto dir = project ? core::ProposalQueueDirectory(*project)
                           : std::filesystem::path{};
  if (project_changed || directory_ != dir) {
    project_path_ = project ? project->filepath : "";
    directory_ = dir;
    selected_kind_.clear();
    selected_id_.clear();
    action_error_.clear();
    load_error_.clear();
    search_.clear();
    history_ = false;
    rows_.clear();
    pending_count_ = 0;
    stamp_.reset();
    force = true;
  }
  force |= refresh_requested_;
  refresh_requested_ = false;
  if (directory_.empty())
    return;
  std::error_code ec;
  const auto mtime =
      std::filesystem::last_write_time(core::ProposalQueueFile(directory_), ec);
  const std::optional stamp = ec ? std::nullopt : std::optional{mtime};
  if (!force && stamp == stamp_ && load_error_.empty())
    return;
  stamp_ = stamp;
  Reload();
}

void ProposalInboxPanel::Reload() {
  auto result = core::LoadProposalQueue(directory_);
  if (!result.ok()) {
    load_error_ = std::string(result.status().message());
    return;
  }
  rows_ = *std::move(result);
  std::stable_sort(rows_.begin(), rows_.end(),
                   [](const Entry& a, const Entry& b) {
                     return a.updated_at > b.updated_at;
                   });
  pending_count_ =
      std::count_if(rows_.begin(), rows_.end(), [](const Entry& row) {
        return row.state == State::kQueued || row.state == State::kLater;
      });
  load_error_.clear();
}

void ProposalInboxPanel::ChangeState(const Entry& row, State state) {
  const auto updated = core::SetProposalQueueState(directory_, row.kind, row.id,
                                                   state, row.revision_sha256);
  action_error_ = std::string(updated.status().message());
  refresh_requested_ = true;
}

void ProposalInboxPanel::RunAction(const Entry& entry, Action action) {
  // Opening a Workbench draft can switch projects synchronously.
  const auto owner = directory_;
  auto latest = core::LoadProposalQueue(owner);
  if (!latest.ok()) {
    action_error_ = std::string(latest.status().message());
    return;
  }
  const auto current = std::find_if(
      latest->begin(), latest->end(),
      [&](const Entry& e) { return e.kind == entry.kind && e.id == entry.id; });
  if (current == latest->end() ||
      current->revision_sha256 != entry.revision_sha256 ||
      current->state != entry.state) {
    action_error_ = "This proposal changed. Review the updated entry.";
    refresh_requested_ = true;
    return;
  }
  if (action == Action::kLater || action == Action::kDismiss ||
      action == Action::kRestore) {
    ChangeState(entry, action == Action::kLater     ? State::kLater
                       : action == Action::kDismiss ? State::kDismissed
                                                    : State::kQueued);
    return;
  }
  if (action == Action::kApply && entry.state != State::kInReview) {
    action_error_ = "Open this revision to review its changes first.";
    return;
  }
  auto status = core::VerifyProposalQueueEntry(entry);
  if (status.ok()) {
    status = action == Action::kCompare ? actions_.diff(entry)
             : action == Action::kApply ? actions_.apply(entry)
                                        : actions_.open(entry);
  }
  if (status.ok() && !InHistory(entry.state)) {
    status = core::SetProposalQueueState(
                 owner, entry.kind, entry.id,
                 action == Action::kApply ? State::kApplied : State::kInReview,
                 entry.revision_sha256)
                 .status();
  }
  action_error_ = std::string(status.message());
  refresh_requested_ = true;
}

void ProposalInboxPanel::DrawAddRom() {
  if (ImGui::SmallButton("Add private ROM…")) {
    baseline_ = actions_.baseline();
    candidate_.clear();
    add_error_.clear();
    add_owner_ = directory_;
    ImGui::OpenPopup("Add private ROM");
  }
  if (!ImGui::BeginPopupModal("Add private ROM", nullptr,
                              ImGuiWindowFlags_AlwaysAutoResize))
    return;
  if (directory_ != add_owner_) {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  const auto choose = [](const char* label, std::string& path) {
    ImGui::PushID(label);
    ImGui::TextUnformatted(label);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 23);
    ImGui::InputTextWithHint("##rom", "Choose a ROM file…", &path);
    ImGui::SameLine();
    if (ImGui::Button("Browse…")) {
      auto file = util::FileDialogWrapper::ShowOpenFileDialog(
          util::MakeRomFileDialogOptions());
      if (!file.empty())
        path = std::move(file);
    }
    ImGui::PopID();
  };
  choose("Baseline ROM", baseline_);
  choose("Private ROM", candidate_);
  if (!add_error_.empty())
    ImGui::TextWrapped("%s", add_error_.c_str());
  ImGui::BeginDisabled(baseline_.empty() || candidate_.empty());
  if (ImGui::Button("Add to inbox")) {
    auto result =
        core::OfferPrivateRomToQueue(add_owner_, baseline_, candidate_);
    if (result.ok()) {
      history_ = false;
      search_.clear();
      selected_kind_ = result->kind;
      selected_id_ = result->id;
      refresh_requested_ = true;
      ImGui::CloseCurrentPopup();
    } else {
      add_error_ = std::string(result.status().message());
    }
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button("Cancel"))
    ImGui::CloseCurrentPopup();
  ImGui::EndPopup();
}

void ProposalInboxPanel::DrawRow(const Entry& row) {
  ImGui::PushID(row.kind.c_str());
  ImGui::PushID(row.id.c_str());
  const bool selected = row.kind == selected_kind_ && row.id == selected_id_;
  ImGui::TextDisabled("%s  ·  %s", KindLabel(row.kind), StateLabel(row.state));
  ImGui::PushTextWrapPos(0);
  if (ImGui::Selectable(row.title.c_str(), selected,
                        ImGuiSelectableFlags_AllowDoubleClick)) {
    selected_kind_ = row.kind;
    selected_id_ = row.id;
    action_error_.clear();
    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
      requested_ = {row, Action::kOpen};
  }
  ImGui::PopTextWrapPos();
  if (selected) {
    if (!row.summary.empty())
      ImGui::TextWrapped("%s", row.summary.c_str());
    if (!row.target.empty())
      ImGui::TextWrapped("%s", row.target.c_str());
    std::string source = row.author;
    for (const auto& field : {row.branch, row.updated_at}) {
      if (field.empty())
        continue;
      if (!source.empty())
        source += "  ·  ";
      source += field;
    }
    if (!source.empty())
      ImGui::TextWrapped("%s", source.c_str());
    if (ImGui::Button("Open"))
      requested_ = {row, Action::kOpen};
    if (row.kind == "workbench" && !row.baseline_rom_path.empty() &&
        !row.candidate_rom_path.empty()) {
      NextAction("Compare ROMs");
      if (ImGui::Button("Compare ROMs"))
        requested_ = {row, Action::kCompare};
    }
    if (row.state == State::kInReview && actions_.can_apply(row)) {
      NextAction("Apply");
      if (ImGui::Button("Apply"))
        requested_ = {row, Action::kApply};
    }
    if (!InHistory(row.state)) {
      if (row.state != State::kLater) {
        NextAction("Keep for later");
        if (ImGui::Button("Keep for later"))
          requested_ = {row, Action::kLater};
      }
      NextAction("Dismiss");
      if (ImGui::Button("Dismiss"))
        requested_ = {row, Action::kDismiss};
    } else if (row.state == State::kDismissed) {
      NextAction("Restore");
      if (ImGui::Button("Restore"))
        requested_ = {row, Action::kRestore};
    }
  }
  ImGui::Separator();
  ImGui::PopID();
  ImGui::PopID();
}

void ProposalInboxPanel::Draw(bool*) {
  if (directory_.empty()) {
    ImGui::TextWrapped("Open a project to see its proposals.");
    return;
  }
  if (ImGui::BeginTabBar("##proposal-queue-tabs")) {
    if (ImGui::BeginTabItem("Inbox")) {
      history_ = false;
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("History")) {
      history_ = true;
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##proposal-search", "Find a proposal…", &search_);
  DrawAddRom();
  if (!load_error_.empty())
    ImGui::TextWrapped("%s", load_error_.c_str());
  if (!action_error_.empty())
    ImGui::TextWrapped("%s", action_error_.c_str());
  ImGui::Separator();
  size_t count = 0;
  for (const auto& row : rows_) {
    if (InHistory(row.state) != history_)
      continue;
    if (!search_.empty() && !absl::StrContainsIgnoreCase(row.title, search_) &&
        !absl::StrContainsIgnoreCase(row.author, search_) &&
        !absl::StrContainsIgnoreCase(row.target, search_) &&
        !absl::StrContainsIgnoreCase(row.branch, search_) &&
        !absl::StrContainsIgnoreCase(KindLabel(row.kind), search_))
      continue;
    ++count;
    if (selected_id_.empty()) {
      selected_kind_ = row.kind;
      selected_id_ = row.id;
    }
    DrawRow(row);
  }
  if (!count && load_error_.empty()) {
    ImGui::TextDisabled("%s", !search_.empty() ? "No matches."
                              : history_       ? "No past proposals."
                                               : "No proposals waiting.");
  }
  if (requested_) {
    auto action = std::move(*requested_);
    requested_.reset();
    RunAction(action.first, action.second);
  }
}
}  // namespace yaze::editor
