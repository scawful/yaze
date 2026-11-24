#include "app/editor/shell/windows/proposal_inbox_panel.h"

#include <algorithm>
#include <system_error>

#include "absl/strings/match.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/widgets/themed_widgets.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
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

const char* KindIcon(std::string_view kind) {
  if (kind == "workbench")
    return ICON_MD_LAYERS;
  if (kind == "actor")
    return ICON_MD_PERSON;
  if (kind == "dungeon")
    return ICON_MD_GRID_VIEW;
  if (kind == "overworld")
    return ICON_MD_MAP;
  return ICON_MD_MEMORY;
}

const char* OpenLabel(std::string_view kind) {
  if (kind == "workbench")
    return "Open draft";
  if (kind == "actor")
    return "Review actor";
  if (kind == "private_rom")
    return "Compare ROMs";
  return kind == "dungeon" ? "Open room overlay" : "Review map";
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
    preview_.Clear();
    project_path_ = project ? project->filepath : "";
    directory_ = dir;
    selected_kind_.clear();
    selected_id_.clear();
    action_error_.clear();
    load_error_.clear();
    search_.clear();
    history_ = false;
    requested_history_.reset();
    reveal_selection_ = false;
    waiting_for_dock_ = false;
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

absl::Status ProposalInboxPanel::SelectRevision(const Entry& entry) {
  if (!load_error_.empty())
    return absl::FailedPreconditionError(load_error_);
  for (const auto& row : rows_) {
    if (row.kind == entry.kind && row.id == entry.id &&
        row.revision == entry.revision &&
        row.revision_sha256 == entry.revision_sha256) {
      selected_kind_ = row.kind;
      selected_id_ = row.id;
      search_.clear();
      action_error_.clear();
      history_ = InHistory(row.state);
      requested_history_ = history_;
      reveal_selection_ = true;
      return absl::OkStatus();
    }
  }
  return absl::FailedPreconditionError(
      "The proposal changed while opening the link.");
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

bool ProposalInboxPanel::MatchesFilter(const Entry& row) const {
  return InHistory(row.state) == history_ &&
         (search_.empty() || absl::StrContainsIgnoreCase(row.title, search_) ||
          absl::StrContainsIgnoreCase(row.author, search_) ||
          absl::StrContainsIgnoreCase(row.target, search_) ||
          absl::StrContainsIgnoreCase(row.branch, search_) ||
          absl::StrContainsIgnoreCase(row.id, search_) ||
          absl::StrContainsIgnoreCase(row.summary, search_) ||
          absl::StrContainsIgnoreCase(KindLabel(row.kind), search_));
}

void ProposalInboxPanel::DrawRow(const Entry& row) {
  ImGui::PushID(row.kind.c_str());
  ImGui::PushID(row.id.c_str());
  const float line = ImGui::GetTextLineHeight();
  const auto pos = ImGui::GetCursorScreenPos();
  const float width = ImGui::GetContentRegionAvail().x;
  const bool selected = row.kind == selected_kind_ && row.id == selected_id_;
  if (ImGui::Selectable("##row", selected,
                        ImGuiSelectableFlags_AllowDoubleClick,
                        ImVec2(width, 3.05f * line))) {
    selected_kind_ = row.kind;
    selected_id_ = row.id;
    action_error_.clear();
    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
      requested_ = {row, Action::kOpen};
  }

  auto* draw = ImGui::GetWindowDrawList();
  const auto subdued = ImGui::GetColorU32(ImGuiCol_TextDisabled);
  const auto accent = ImGui::GetColorU32(ImGuiCol_CheckMark);
  if (selected)
    draw->AddRectFilled(ImVec2(pos.x, pos.y + 2),
                        ImVec2(pos.x + 3, pos.y + 3.05f * line - 2), accent);
  const float thumb = 2.45f * line;
  const ImVec2 cell(pos.x + .5f * line, pos.y + .3f * line);
  if (!preview_.DrawThumbnail(row, directory_, cell, thumb)) {
    draw->AddText(ImVec2(cell.x + .65f * line, cell.y + .65f * line),
                  selected ? accent : subdued, KindIcon(row.kind));
  }
  const float x = cell.x + thumb + .65f * line;
  const float right = pos.x + width - ImGui::GetStyle().FramePadding.x;
  ImGui::RenderTextEllipsis(draw, ImVec2(x, pos.y + line * .38f),
                            ImVec2(right, pos.y + line * 1.5f), right,
                            row.title.c_str(), nullptr, nullptr);
  std::string meta = KindLabel(row.kind);
  if (!row.target.empty())
    meta += "  ·  " + row.target;
  else if (!row.author.empty())
    meta += "  ·  " + row.author;
  if (row.state != State::kQueued)
    meta += std::string("  ·  ") + StateLabel(row.state);
  gui::StyleColorGuard metadata_color(
      ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
  ImGui::RenderTextEllipsis(draw, ImVec2(x, pos.y + line * 1.6f),
                            ImVec2(right, pos.y + line * 2.8f), right,
                            meta.c_str(), nullptr, nullptr);
  ImGui::PopID();
  ImGui::PopID();
}

void ProposalInboxPanel::DrawDetails(const Entry& row) {
  ImGui::PushID(row.kind.c_str());
  ImGui::PushID(row.id.c_str());
  const bool can_apply =
      row.state == State::kInReview && actions_.can_apply(row);
  const float action_width =
      (can_apply ? ImGui::CalcTextSize("Apply").x +
                       ImGui::GetStyle().FramePadding.x * 3
                 : 0.0f) +
      ImGui::CalcTextSize(OpenLabel(row.kind)).x + ImGui::GetFontSize() * 5;
  const bool header_columns = ImGui::GetContentRegionAvail().x >=
                                  action_width + 23.0f * ImGui::GetFontSize() &&
                              ImGui::BeginTable("##detail-heading", 2);
  if (header_columns) {
    ImGui::TableSetupColumn("Title", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed,
                            action_width);
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
  }
  ImGui::TextDisabled(
      "%s  ·  %s",
      row.target.empty() ? KindLabel(row.kind) : row.target.c_str(),
      StateLabel(row.state));
  {
    gui::FontScope heading(nullptr, ImGui::GetStyle().FontSizeBase * 1.3f);
    ImGui::TextWrapped("%s", row.title.c_str());
  }
  if (header_columns)
    ImGui::TableSetColumnIndex(1);
  else
    ImGui::Spacing();
  if (gui::PrimaryButton(OpenLabel(row.kind)))
    requested_ = {row, Action::kOpen};
  if (can_apply) {
    ImGui::SameLine();
    if (ImGui::Button("Apply"))
      requested_ = {row, Action::kApply};
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_MORE_HORIZ "##actions"))
    ImGui::OpenPopup("actions");
  ImGui::SetItemTooltip("More actions");
  if (ImGui::BeginPopup("actions")) {
    if (row.kind == "workbench" && !row.baseline_rom_path.empty() &&
        !row.candidate_rom_path.empty() && ImGui::MenuItem("Compare ROMs"))
      requested_ = {row, Action::kCompare};
    if (!InHistory(row.state)) {
      if (row.state != State::kLater && ImGui::MenuItem("Keep for later"))
        requested_ = {row, Action::kLater};
      if (ImGui::MenuItem("Dismiss"))
        requested_ = {row, Action::kDismiss};
    } else if (row.state == State::kDismissed && ImGui::MenuItem("Restore")) {
      requested_ = {row, Action::kRestore};
    }
    ImGui::EndPopup();
  }
  if (header_columns)
    ImGui::EndTable();
  ImGui::Spacing();
  preview_.Draw(row, directory_);
  ImGui::Spacing();
  if (!row.summary.empty() && row.summary != row.title)
    ImGui::TextWrapped("%s", row.summary.c_str());
  ImGui::Spacing();
  if (!row.author.empty() || !row.branch.empty() || !row.updated_at.empty()) {
    ImGui::Spacing();
    if (ImGui::TreeNode("Source")) {
      if (!row.author.empty())
        ImGui::TextWrapped("%s", row.author.c_str());
      if (!row.branch.empty())
        ImGui::TextWrapped("%s", row.branch.c_str());
      if (!row.updated_at.empty())
        ImGui::TextWrapped("%s", row.updated_at.c_str());
      ImGui::TreePop();
    }
  }
  ImGui::PopID();
  ImGui::PopID();
}

void ProposalInboxPanel::Draw(bool*) {
  if (directory_.empty()) {
    ImGui::TextWrapped("Open a project to see its proposals.");
    return;
  }
  if (ImGui::BeginTabBar("##proposal-queue-tabs")) {
    for (const bool history : {false, true}) {
      const auto flags = requested_history_ == history
                             ? ImGuiTabItemFlags_SetSelected
                             : ImGuiTabItemFlags_None;
      if (ImGui::BeginTabItem(history ? "History" : "Inbox", nullptr, flags)) {
        if (!requested_history_ || *requested_history_ == history) {
          history_ = history;
          requested_history_.reset();
        }
        ImGui::EndTabItem();
      }
    }
    ImGui::EndTabBar();
  }
  const float add_width = ImGui::CalcTextSize("Add private ROM…").x +
                          ImGui::GetStyle().FramePadding.x * 2;
  ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x -
                                              add_width -
                                              ImGui::GetStyle().ItemSpacing.x));
  ImGui::InputTextWithHint("##proposal-search", "Find a proposal…", &search_);
  ImGui::SameLine();
  DrawAddRom();
  if (!load_error_.empty())
    ImGui::TextWrapped("%s", load_error_.c_str());
  if (!action_error_.empty())
    ImGui::TextWrapped("%s", action_error_.c_str());
  ImGui::Spacing();

  std::vector<const Entry*> visible;
  for (const auto& row : rows_)
    if (MatchesFilter(row))
      visible.push_back(&row);
  if (visible.empty()) {
    ImGui::TextDisabled("%s", !search_.empty() ? "No matching proposals."
                              : history_       ? "No past proposals."
                                               : "No proposals waiting.");
    return;
  }
  auto selected =
      std::find_if(visible.begin(), visible.end(), [this](const Entry* e) {
        return e->kind == selected_kind_ && e->id == selected_id_;
      });
  if (selected == visible.end()) {
    selected_kind_ = visible.front()->kind;
    selected_id_ = visible.front()->id;
  }
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float em = ImGui::GetFontSize();
  const bool wide = avail.x >= 42 * em;
  const ImVec2 list_size =
      wide ? ImVec2(std::clamp(avail.x * .35f, 17.0f * em, 26.0f * em), 0)
           : ImVec2(0, std::min(avail.y * .36f, 12.0f * em));
  if (ImGui::BeginChild("##proposal-list", list_size,
                        ImGuiChildFlags_Borders)) {
    ImGuiListClipper clip;
    clip.Begin(static_cast<int>(visible.size()));
    if (reveal_selection_ && selected != visible.end())
      clip.IncludeItemByIndex(static_cast<int>(selected - visible.begin()));
    while (clip.Step()) {
      for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
        DrawRow(*visible[i]);
        if (reveal_selection_ && selected != visible.end() &&
            *selected == visible[i]) {
          ImGui::SetScrollHereY(0.5f);
          reveal_selection_ = false;
        }
      }
    }
  }
  ImGui::EndChild();
  if (wide)
    ImGui::SameLine();
  {
    gui::StyleVarGuard detail_padding(ImGuiStyleVar_WindowPadding,
                                      ImVec2(em, .8f * em));
    if (ImGui::BeginChild("##proposal-detail", ImVec2(0, 0),
                          ImGuiChildFlags_Borders)) {
      for (const Entry* row : visible) {
        if (row->kind == selected_kind_ && row->id == selected_id_) {
          DrawDetails(*row);
          break;
        }
      }
    }
    ImGui::EndChild();
  }
  if (requested_) {
    auto action = std::move(*requested_);
    requested_.reset();
    RunAction(action.first, action.second);
  }
}
}  // namespace yaze::editor
