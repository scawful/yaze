#include "app/editor/shell/windows/proposal_inbox_panel.h"

#include <algorithm>
#include <system_error>

#include "absl/strings/match.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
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
  return state == State::kApplied || state == State::kLanded ||
         state == State::kDismissed;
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
    case State::kLanded:
      return "Landed";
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
  const std::string latest_rom_sha =
      actions_.active_rom_sha256 ? actions_.active_rom_sha256() : std::string{};
  const bool rom_sha_changed = latest_rom_sha != active_rom_sha256_;
  if (rom_sha_changed) {
    active_rom_sha256_ = latest_rom_sha;
  }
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
    row_health_.clear();
    pending_count_ = 0;
    stamp_.reset();
    decision_stamp_.reset();
    decisions_.clear();
    decision_error_.clear();
    force = true;
  }
  force |= refresh_requested_;
  refresh_requested_ = false;
  if (directory_.empty())
    return;
  const auto timestamp = [](const std::filesystem::path& file) {
    std::error_code ec;
    auto stamp = std::filesystem::last_write_time(file, ec);
    return ec ? std::nullopt : std::optional{stamp};
  };
  auto stamp = timestamp(core::ProposalQueueFile(directory_));
  if (force || stamp != stamp_ || !load_error_.empty()) {
    stamp_ = stamp;
    Reload();
  } else if (rom_sha_changed) {
    RefreshHealth();
  }
  auto decision_stamp = timestamp(core::ProposalMergeDecisionFile(directory_));
  if (force || decision_stamp != decision_stamp_ || !decision_error_.empty()) {
    decision_stamp_ = decision_stamp;
    auto decisions = core::LoadProposalMergeDecisions(directory_);
    decision_error_ = std::string(decisions.status().message());
    if (decisions.ok())
      decisions_ = *std::move(decisions);
    else
      decisions_.clear();
  }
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
  RefreshHealth();
  load_error_.clear();
}

void ProposalInboxPanel::RefreshHealth() {
  row_health_.clear();
  row_health_.reserve(rows_.size());
  for (const auto& row : rows_) {
    row_health_.push_back(
        core::InspectProposalQueueEntryHealth(row, active_rom_sha256_));
  }
}

core::ProposalQueueEntryHealth ProposalInboxPanel::HealthFor(
    const Entry& row) const {
  if (!rows_.empty() && row_health_.size() == rows_.size()) {
    const Entry* base = rows_.data();
    const Entry* ptr = &row;
    if (ptr >= base && ptr < base + rows_.size()) {
      return row_health_[static_cast<size_t>(ptr - base)];
    }
    for (size_t i = 0; i < rows_.size(); ++i) {
      if (rows_[i].kind == row.kind && rows_[i].id == row.id &&
          rows_[i].revision == row.revision &&
          rows_[i].revision_sha256 == row.revision_sha256) {
        return row_health_[i];
      }
    }
  }
  return core::InspectProposalQueueEntryHealth(row, active_rom_sha256_);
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
  const auto updated =
      core::SetProposalQueueStateForRevision(directory_, row, state);
  action_error_ = std::string(updated.status().message());
  refresh_requested_ = true;
}

const ProposalInboxPanel::Entry* ProposalInboxPanel::ComparisonForDraft(
    const Entry& draft, const std::vector<Entry>& offers) {
  if (draft.kind != "workbench" || draft.baseline_sha256.empty() ||
      draft.candidate_sha256.empty())
    return nullptr;
  if (draft.baseline_sha256 != draft.candidate_sha256)
    return &draft;

  const Entry* match = nullptr;
  for (const auto& offer : offers) {
    if (offer.kind != "private_rom" || InHistory(offer.state) ||
        offer.baseline_sha256.empty() ||
        offer.baseline_sha256 == offer.candidate_sha256 ||
        offer.candidate_sha256 != draft.candidate_sha256)
      continue;
    if (match)
      return nullptr;
    match = &offer;
  }
  return match;
}

void ProposalInboxPanel::RunAction(const Entry& entry, Action action,
                                   const Entry* from_draft) {
  if (action == Action::kApprove || action == Action::kWithdraw) {
    const auto result = core::SetProposalMergeApproval(
        directory_, entry, action == Action::kApprove);
    action_error_ = std::string(result.message());
    refresh_requested_ = true;
    return;
  }
  // Opening a Workbench draft can switch projects synchronously.
  const auto owner = directory_;
  auto latest = core::LoadProposalQueue(owner);
  if (!latest.ok()) {
    action_error_ = std::string(latest.status().message());
    return;
  }
  const auto find_revision = [&](const Entry& wanted) {
    return std::find_if(latest->begin(), latest->end(), [&](const Entry& row) {
      return row.kind == wanted.kind && row.id == wanted.id &&
             row.revision == wanted.revision &&
             row.revision_sha256 == wanted.revision_sha256 &&
             row.state == wanted.state;
    });
  };
  auto current = find_revision(entry);
  if (current == latest->end()) {
    action_error_ = "This proposal changed. Review the updated entry.";
    refresh_requested_ = true;
    return;
  }
  if (from_draft) {
    auto draft = find_revision(*from_draft);
    if (draft == latest->end() ||
        ComparisonForDraft(*draft, *latest) != &*current) {
      action_error_ =
          "The matching ROM offer changed. Review the updated draft.";
      refresh_requested_ = true;
      return;
    }
    const auto verified = core::VerifyProposalQueueEntry(*draft);
    if (!verified.ok()) {
      action_error_ = std::string(verified.message());
      refresh_requested_ = true;
      return;
    }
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
  const auto pre_health =
      core::InspectProposalQueueEntryHealth(*current, active_rom_sha256_);
  if (action == Action::kApply && pre_health.missing_packet) {
    action_error_ = pre_health.detail;
    refresh_requested_ = true;
    return;
  }
  auto status = core::VerifyProposalQueueEntry(entry);
  if (status.ok()) {
    status = action == Action::kCompare ? actions_.diff(entry)
             : action == Action::kApply ? actions_.apply(entry)
                                        : actions_.open(entry);
  }
  if (status.ok() && !InHistory(entry.state)) {
    status = core::SetProposalQueueStateForRevision(
                 owner, entry,
                 action == Action::kApply ? State::kApplied : State::kInReview)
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
  const auto health = HealthFor(row);
  if (ImGui::Selectable("##row", selected,
                        ImGuiSelectableFlags_AllowDoubleClick,
                        ImVec2(width, 3.05f * line))) {
    selected_kind_ = row.kind;
    selected_id_ = row.id;
    action_error_.clear();
    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
      requested_ = {row, Action::kOpen};
  }
  if (!health.detail.empty()) {
    ImGui::SetItemTooltip("%s", health.detail.c_str());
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
  float title_right = right;
  const char* badge_text =
      health.missing_packet ? "Missing" : (health.stale ? "Stale" : nullptr);
  if (badge_text != nullptr) {
    const ImVec2 badge_size = ImGui::CalcTextSize(badge_text);
    const float badge_pad_x = ImGui::GetStyle().FramePadding.x * 0.8f;
    const float badge_w = badge_size.x + badge_pad_x * 2.0f;
    const float badge_h = line + 2.0f;
    const float badge_x = std::max(x + 2.0f * line, right - badge_w);
    const float badge_y = pos.y + line * .32f;
    const ImU32 badge_border = ImGui::ColorConvertFloat4ToU32(
        health.missing_packet ? gui::GetErrorColor() : gui::GetWarningColor());
    const ImU32 badge_bg =
        ImGui::ColorConvertFloat4ToU32(gui::GetSurfaceContainerHighVec4());
    draw->AddRectFilled(ImVec2(badge_x, badge_y),
                        ImVec2(badge_x + badge_w, badge_y + badge_h), badge_bg,
                        4.0f);
    draw->AddRect(ImVec2(badge_x, badge_y),
                  ImVec2(badge_x + badge_w, badge_y + badge_h), badge_border,
                  4.0f);
    draw->AddText(ImVec2(badge_x + badge_pad_x, badge_y + 1.0f), badge_border,
                  badge_text);
    title_right = std::max(x, badge_x - ImGui::GetStyle().ItemSpacing.x);
  }
  ImGui::RenderTextEllipsis(draw, ImVec2(x, pos.y + line * .38f),
                            ImVec2(title_right, pos.y + line * 1.5f),
                            title_right, row.title.c_str(), nullptr, nullptr);
  std::string meta = KindLabel(row.kind);
  if (!row.target.empty())
    meta += "  ·  " + row.target;
  else if (!row.author.empty())
    meta += "  ·  " + row.author;
  const auto* decision = core::FindProposalMergeDecision(decisions_, row);
  if (decision && decision->approved)
    meta += "  ·  Approved for merge";
  else if (row.state != State::kQueued)
    meta += std::string("  ·  ") + StateLabel(row.state);
  if (health.missing_packet && health.stale)
    meta += "  ·  Missing & Stale";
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
  const auto health = HealthFor(row);
  const bool can_apply =
      row.state == State::kInReview && actions_.can_apply(row);
  const bool show_disabled_apply =
      row.state == State::kInReview && health.missing_packet;
  const Entry* comparison = ComparisonForDraft(row, rows_);
  const bool whole_rom = comparison && comparison != &row;
  const char* compare_label =
      whole_rom ? "Compare whole ROM" : "Compare draft ROM";
  const float compare_width = ImGui::CalcTextSize(compare_label).x +
                              2 * ImGui::GetStyle().FramePadding.x;
  const float action_width =
      (comparison ? compare_width + ImGui::GetStyle().ItemSpacing.x : 0.0f) +
      ((can_apply || show_disabled_apply)
           ? ImGui::CalcTextSize("Apply").x +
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
      "%s  ·  Revision %d  ·  %s",
      row.target.empty() ? KindLabel(row.kind) : row.target.c_str(),
      row.revision, StateLabel(row.state));
  if (health.missing_packet) {
    gui::StatusBadge("Missing packet", gui::ButtonType::Error);
  }
  if (health.stale) {
    if (health.missing_packet) {
      ImGui::SameLine();
    }
    gui::StatusBadge("Stale baseline", gui::ButtonType::Warning);
  }
  {
    gui::FontScope heading(nullptr, ImGui::GetStyle().FontSizeBase * 1.3f);
    ImGui::TextWrapped("%s", row.title.c_str());
  }
  if (header_columns)
    ImGui::TableSetColumnIndex(1);
  else
    ImGui::Spacing();
  const float right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const auto same_line_if_fits = [&](float width) {
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <=
        right)
      ImGui::SameLine();
  };
  if (gui::PrimaryButton(OpenLabel(row.kind)))
    requested_ = {row, Action::kOpen};
  if (comparison) {
    same_line_if_fits(compare_width);
    if (ImGui::Button(compare_label))
      requested_ = Request{*comparison, Action::kCompare,
                           whole_rom ? std::optional{row} : std::nullopt};
    if (whole_rom)
      ImGui::SetItemTooltip("Review all ROM changes in %s.",
                            comparison->title.c_str());
  }
  if (show_disabled_apply) {
    same_line_if_fits(ImGui::CalcTextSize("Apply").x +
                      2 * ImGui::GetStyle().FramePadding.x);
    ImGui::BeginDisabled(true);
    ImGui::Button("Apply");
    ImGui::EndDisabled();
    gui::DisabledTooltip(health.detail.c_str());
  } else if (can_apply) {
    same_line_if_fits(ImGui::CalcTextSize("Apply").x +
                      2 * ImGui::GetStyle().FramePadding.x);
    if (ImGui::Button("Apply"))
      requested_ = {row, Action::kApply};
    if (health.stale) {
      ImGui::SetItemTooltip("%s", health.detail.c_str());
    }
  }
  same_line_if_fits(ImGui::CalcTextSize(ICON_MD_MORE_HORIZ).x +
                    2 * ImGui::GetStyle().FramePadding.x);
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
  if (!health.detail.empty()) {
    gui::StyleColorGuard detail_color(
        ImGuiCol_Text,
        health.missing_packet ? gui::GetErrorColor() : gui::GetWarningColor());
    ImGui::TextWrapped("%s", health.detail.c_str());
    ImGui::Spacing();
  }
  if (!action_error_.empty()) {
    gui::StyleColorGuard error_color(ImGuiCol_Text, gui::GetErrorColor());
    ImGui::TextWrapped("%s", action_error_.c_str());
    ImGui::Spacing();
  }
  const auto* decision = core::FindProposalMergeDecision(decisions_, row);
  if (!decision_error_.empty()) {
    ImGui::TextWrapped("Cannot read merge decisions: %s",
                       decision_error_.c_str());
  } else if (decision && decision->approved) {
    ImGui::TextUnformatted("Approved for merge");
    ImGui::SetItemTooltip("Recorded %s", decision->decided_at.c_str());
    same_line_if_fits(ImGui::CalcTextSize("Withdraw approval").x +
                      2 * ImGui::GetStyle().FramePadding.x);
    if (ImGui::SmallButton("Withdraw approval"))
      requested_ = {row, Action::kWithdraw};
  } else if (row.state == State::kInReview) {
    if (ImGui::Button("Approve for merge"))
      requested_ = {row, Action::kApprove};
    ImGui::SetItemTooltip(
        "Record approval for revision %d. Merging is a separate step.",
        row.revision);
  }
  if (row.kind == "workbench" && !row.candidate_sha256.empty() &&
      row.candidate_sha256 == row.baseline_sha256) {
    ImGui::TextWrapped("The offered draft ROM matches its own baseline.");
  }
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
  ImGui::SetNextItemWidth(std::max(ImGui::GetFontSize() * 4.5f,
                                   ImGui::GetContentRegionAvail().x -
                                       add_width -
                                       ImGui::GetStyle().ItemSpacing.x));
  ImGui::InputTextWithHint("##proposal-search", "Find a proposal…", &search_);
  ImGui::SameLine();
  DrawAddRom();
  if (!load_error_.empty()) {
    gui::StyleColorGuard error_color(ImGuiCol_Text, gui::GetErrorColor());
    ImGui::TextWrapped("%s", load_error_.c_str());
  }
  if (!action_error_.empty()) {
    gui::StyleColorGuard error_color(ImGuiCol_Text, gui::GetErrorColor());
    ImGui::TextWrapped("%s", action_error_.c_str());
  }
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
    RunAction(action.entry, action.action,
              action.from_draft ? &*action.from_draft : nullptr);
  }
}
}  // namespace yaze::editor
