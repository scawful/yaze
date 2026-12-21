#include "app/editor/shell/windows/proposal_inbox_panel.h"

#include <algorithm>
#include <system_error>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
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

bool IsHistoryGroup(core::ReviewGroup group) {
  return group == core::ReviewGroup::kLanded ||
         group == core::ReviewGroup::kSentBack ||
         group == core::ReviewGroup::kArchived;
}

constexpr core::ReviewGroup kGroupOrder[] = {
    core::ReviewGroup::kWaiting, core::ReviewGroup::kLater,
    core::ReviewGroup::kLanded, core::ReviewGroup::kSentBack,
    core::ReviewGroup::kArchived};

std::string RowKind(const core::ReviewRow& row) {
  return row.local ? row.local->kind : std::string("board");
}

std::string RowId(const core::ReviewRow& row) {
  return row.local ? row.local->id : (row.board ? row.board->id : "");
}

std::string RowTitle(const core::ReviewRow& row) {
  if (row.board && !row.board->title.empty())
    return row.board->title;
  return row.local ? row.local->title : RowId(row);
}

bool BoardApproved(const core::BoardReviewItem& item) {
  return item.state == "decided" && (item.verdict_status == "approve" ||
                                     item.verdict_status == "looks_good" ||
                                     item.verdict_status == "canon_approval");
}

core::BoardDecisionPrecondition PreconditionFor(
    const core::BoardReviewItem& item) {
  return {item.updated_at, item.board_sha256, item.candidate_sha256,
          /*require_explicit_answers=*/true};
}

std::string ShortDigest(const std::string& sha) {
  return sha.size() > 8 ? sha.substr(0, 8) : sha;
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
  if (kind == "board")
    return ICON_MD_INBOX;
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
  const bool board_updated = PollBoardResult();
  const bool project_changed =
      project ? project_path_ != project->filepath : !project_path_.empty();
  if (!force && !project_changed && !refresh_requested_ && !board_updated &&
      now < next_check_)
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
    note_.clear();
    note_owner_.clear();
    history_ = false;
    reveal_selection_ = false;
    waiting_for_dock_ = false;
    rows_.clear();
    review_ = {};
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
  StartBoardFetch(force);
  const auto timestamp = [](const std::filesystem::path& file) {
    std::error_code ec;
    auto stamp = std::filesystem::last_write_time(file, ec);
    return ec ? std::nullopt : std::optional{stamp};
  };
  auto stamp = timestamp(core::ProposalQueueFile(directory_));
  if (force || stamp != stamp_ || !load_error_.empty()) {
    stamp_ = stamp;
    Reload();
  } else if (board_updated) {
    Rebuild();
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

// Collects a finished board fetch. Returns true when the review list changed.
bool ProposalInboxPanel::PollBoardResult() {
  if (!board_fetch_.valid() || board_fetch_.wait_for(std::chrono::seconds(0)) !=
                                   std::future_status::ready)
    return false;
  auto fetched = board_fetch_.get();
  if (fetched.ok()) {
    board_ = *std::move(fetched);
    board_offline_ = false;
    board_error_.clear();
  } else {
    board_.reset();
    board_offline_ = absl::IsUnavailable(fetched.status());
    // An offline board is a state, not an error: no message, no retry spam.
    board_error_ = board_offline_ ? std::string()
                                  : std::string(fetched.status().message());
  }
  return true;
}

void ProposalInboxPanel::StartBoardFetch(bool force) {
  if (!actions_.board_http || board_fetch_.valid())
    return;
  const auto now = std::chrono::steady_clock::now();
  if (!force && !board_refresh_requested_ && now < next_board_fetch_)
    return;
  const std::string url = core::PlanningBoardBaseUrl();
  if (url.empty()) {  // YAZE_PLANNING_BOARD_URL=off
    board_.reset();
    board_offline_ = false;
    return;
  }
  board_refresh_requested_ = false;
  next_board_fetch_ = now + std::chrono::seconds(board_offline_ ? 30 : 10);
  board_fetch_ =
      std::async(std::launch::async, [http = actions_.board_http, url]() {
        return core::FetchBoardReviewList(http, url);
      });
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
  Rebuild();
  load_error_.clear();
}

// Folds the queue and the board into the one review list and its one count.
void ProposalInboxPanel::Rebuild() {
  review_ = core::ReconcileReviewList(rows_, board_ ? &*board_ : nullptr);
  pending_count_ = review_.waiting;
  RefreshHealth();
}

void ProposalInboxPanel::RefreshHealth() {
  row_health_.clear();
  row_health_.reserve(review_.rows.size());
  for (const auto& row : review_.rows) {
    core::ProposalQueueEntryHealth health;
    if (row.local)
      health =
          core::InspectProposalQueueEntryHealth(*row.local, active_rom_sha256_);
    if (row.board && row.board->stale_vs_live && !health.stale) {
      health.stale = true;
      if (health.detail.empty()) {
        health.detail =
            "Stale baseline: the proposal's baseline differs from the live "
            "ROM. Rebase before applying.";
      }
    }
    row_health_.push_back(std::move(health));
  }
}

core::ProposalQueueEntryHealth ProposalInboxPanel::HealthFor(
    const ReviewRow& row) const {
  const ReviewRow* base = review_.rows.data();
  if (!review_.rows.empty() && row_health_.size() == review_.rows.size() &&
      std::less_equal<const ReviewRow*>()(base, &row) &&
      std::less<const ReviewRow*>()(&row, base + review_.rows.size())) {
    return row_health_[static_cast<size_t>(&row - base)];
  }
  return row.local ? core::InspectProposalQueueEntryHealth(*row.local,
                                                           active_rom_sha256_)
                   : core::ProposalQueueEntryHealth{};
}

const ProposalInboxPanel::ReviewRow* ProposalInboxPanel::ReviewRowForLocal(
    const Entry& entry) const {
  for (const auto& row : review_.rows) {
    for (const auto& [kind, id] : row.local_keys) {
      if (kind == entry.kind && id == entry.id)
        return &row;
    }
  }
  return nullptr;
}

bool ProposalInboxPanel::RowIsSelected(const ReviewRow& row) const {
  if (row.local_keys.empty())
    return selected_kind_ == "board" && selected_id_ == RowId(row);
  for (const auto& [kind, id] : row.local_keys) {
    if (kind == selected_kind_ && id == selected_id_)
      return true;
  }
  return false;
}

void ProposalInboxPanel::SelectRow(const ReviewRow& row) {
  selected_kind_ = RowKind(row);
  selected_id_ = RowId(row);
  history_ = IsHistoryGroup(row.group);
  const std::string owner = selected_kind_ + "/" + selected_id_;
  if (owner != note_owner_) {
    if (!note_owner_.empty()) {
      if (note_.empty()) {
        note_drafts_.erase(note_owner_);
      } else {
        note_drafts_[note_owner_] = note_;
      }
    }
    note_owner_ = owner;
    const auto it = note_drafts_.find(owner);
    note_ = it != note_drafts_.end() ? it->second : std::string{};
  }
}

absl::Status ProposalInboxPanel::SelectRevision(const Entry& entry) {
  if (!load_error_.empty())
    return absl::FailedPreconditionError(load_error_);
  for (const auto& row : rows_) {
    if (row.kind == entry.kind && row.id == entry.id &&
        row.revision == entry.revision &&
        row.revision_sha256 == entry.revision_sha256) {
      if (!note_owner_.empty()) {
        if (note_.empty()) {
          note_drafts_.erase(note_owner_);
        } else {
          note_drafts_[note_owner_] = note_;
        }
      }
      selected_kind_ = row.kind;
      selected_id_ = row.id;
      note_owner_ = row.kind + "/" + row.id;
      const auto it = note_drafts_.find(note_owner_);
      note_ = it != note_drafts_.end() ? it->second : std::string{};
      search_.clear();
      action_error_.clear();
      history_ = InHistory(row.state);
      if (const auto* linked = ReviewRowForLocal(row)) {
        history_ = IsHistoryGroup(linked->group);
        group_open_[static_cast<int>(linked->group)] = true;
      }
      reveal_selection_ = true;
      narrow_tab_ = 1;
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
    // One approve: the board's verdict when it is reachable, which also records
    // the merge decision. The local ledger is the offline fallback.
    const auto* linked = ReviewRowForLocal(entry);
    if (linked && linked->board && board_connected()) {
      if (action == Action::kApprove &&
          linked->board->RequiresBoardDecisionForm()) {
        // Never one-click a multi-choice item: the board form records each
        // choice explicitly.
        action_error_ = absl::StrFormat(
            "This item has %d design choice(s). Choose on the planning board "
            "so your choices are recorded explicitly.",
            linked->board->question_count + linked->board->story_beat_count);
        return;
      }
      const auto status = DecideOnBoard(
          linked->board->id,
          action == Action::kApprove ? core::BoardDecision::kApprove
                                     : core::BoardDecision::kReopen,
          "",
          action == Action::kApprove ? PreconditionFor(*linked->board)
                                     : core::BoardDecisionPrecondition{});
      if (!absl::IsUnavailable(status)) {
        action_error_ = std::string(status.message());
        refresh_requested_ = true;
        return;
      }
    }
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

absl::Status ProposalInboxPanel::DecideOnBoard(
    const std::string& item_id, core::BoardDecision decision,
    const std::string& note,
    const core::BoardDecisionPrecondition& precondition) {
  const std::string url = core::PlanningBoardBaseUrl();
  auto status = core::SubmitBoardDecision(actions_.board_http, url, item_id,
                                          decision, note, precondition);
  if (absl::IsUnavailable(status)) {
    // The board went away mid-session: show the local queue alone.
    board_.reset();
    board_offline_ = true;
    Rebuild();
  } else {
    // A refusal (for example a 409 because the item changed) also means the
    // list on screen is out of date.
    if (status.ok()) {
      note_.clear();
      if (!note_owner_.empty()) {
        note_drafts_.erase(note_owner_);
        note_sent_owner_ = note_owner_;
      }
    }
    board_refresh_requested_ = true;
  }
  refresh_requested_ = true;
  return status;
}

absl::Status ProposalInboxPanel::OpenBoardDecisionForm(
    const std::string& item_id) {
  const std::string base = core::PlanningBoardBaseUrl();
  if (base.empty() || item_id.empty())
    return absl::UnavailableError("Planning board is not configured.");
  const std::string url = core::BoardReviewUrl(base, item_id);
  const bool opened =
      actions_.open_url ? actions_.open_url(url) : gui::OpenUrl(url);
  return opened ? absl::OkStatus()
                : absl::UnavailableError("Could not open " + url);
}

void ProposalInboxPanel::RunBoardAction(const Request& request) {
  core::BoardDecision decision = core::BoardDecision::kApprove;
  switch (request.action) {
    case Action::kApprove:
      decision = core::BoardDecision::kApprove;
      break;
    case Action::kSendBack:
      decision = core::BoardDecision::kNeedsChanges;
      break;
    case Action::kLater:
      decision = core::BoardDecision::kLater;
      break;
    case Action::kWithdraw:
      decision = core::BoardDecision::kReopen;
      break;
    case Action::kChooseOnBoard: {
      // Opens the decision form; nothing is posted to /decide.
      const auto opened = OpenBoardDecisionForm(request.board_item_id);
      action_error_ = std::string(opened.message());
      return;
    }
    default:
      action_error_ = "This action is not available for a board item.";
      return;
  }
  const auto status = DecideOnBoard(request.board_item_id, decision,
                                    request.note, request.precondition);
  action_error_ = absl::IsUnavailable(status)
                      ? std::string(
                            "The planning board is offline. Showing the local "
                            "queue; try again when it is back.")
                      : std::string(status.message());
}

void ProposalInboxPanel::DrawAddRom() {
  if (ImGui::SmallButton("Add private ROM…")) {
    baseline_ = actions_.baseline();
    candidate_.clear();
    add_error_.clear();
    add_owner_ = directory_;
    ImGui::OpenPopup("Add private ROM");
  }
  ImGui::SetItemTooltip(
      "Offer a private local ROM diff into this proposal queue");
  if (!ImGui::BeginPopupModal("Add private ROM", nullptr,
                              ImGuiWindowFlags_AlwaysAutoResize))
    return;
  if (directory_ != add_owner_) {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  const auto choose = [](const char* label, std::string& path) {
    gui::IdScope choose_id(label);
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
  };
  choose("Baseline ROM", baseline_);
  choose("Private ROM", candidate_);
  if (!add_error_.empty())
    ImGui::TextWrapped("%s", add_error_.c_str());
  {
    gui::DisabledScope disable_add(baseline_.empty() || candidate_.empty());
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
  }
  ImGui::SameLine();
  if (ImGui::Button("Cancel"))
    ImGui::CloseCurrentPopup();
  ImGui::EndPopup();
}

bool ProposalInboxPanel::MatchesFilter(const ReviewRow& row) const {
  if (search_.empty())
    return true;
  const auto has = [&](const std::string& text) {
    return absl::StrContainsIgnoreCase(text, search_);
  };
  if (has(RowTitle(row)) || has(RowId(row)))
    return true;
  if (row.board && (has(row.board->author) || has(row.board->tldr) ||
                    has(row.board->board_id) || has(row.board->group)))
    return true;
  if (const auto* local = row.local ? &*row.local : nullptr) {
    return has(local->author) || has(local->target) || has(local->branch) ||
           has(local->summary) ||
           absl::StrContainsIgnoreCase(KindLabel(local->kind), search_);
  }
  return false;
}

void ProposalInboxPanel::DrawRow(const ReviewRow& row) {
  const Entry* local = row.local ? &*row.local : nullptr;
  const std::string kind = RowKind(row);
  const std::string id = RowId(row);
  const std::string title = RowTitle(row);
  gui::IdScope row_kind_id(kind.c_str());
  gui::IdScope row_entry_id(id.c_str());
  const float line = ImGui::GetTextLineHeight();
  const auto pos = ImGui::GetCursorScreenPos();
  const float width = ImGui::GetContentRegionAvail().x;
  const bool selected = RowIsSelected(row);
  const auto health = HealthFor(row);
  if (ImGui::Selectable("##row", selected,
                        ImGuiSelectableFlags_AllowDoubleClick,
                        ImVec2(width, 3.05f * line))) {
    SelectRow(row);
    narrow_tab_ = 1;
    action_error_.clear();
    if (local && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
      requested_ = {*local, Action::kOpen};
  }
  if (!health.detail.empty()) {
    ImGui::SetItemTooltip("%s", health.detail.c_str());
  }

  auto* draw = ImGui::GetWindowDrawList();
  const auto subdued =
      ImGui::ColorConvertFloat4ToU32(gui::GetTextSecondaryVec4());
  const auto accent = ImGui::GetColorU32(ImGuiCol_CheckMark);
  if (selected)
    draw->AddRectFilled(ImVec2(pos.x, pos.y + 2),
                        ImVec2(pos.x + 3, pos.y + 3.05f * line - 2), accent);
  const float thumb = 2.45f * line;
  const ImVec2 cell(pos.x + .5f * line, pos.y + .3f * line);
  if (!local || !preview_.DrawThumbnail(*local, directory_, cell, thumb)) {
    draw->AddText(ImVec2(cell.x + .65f * line, cell.y + .65f * line),
                  selected ? accent : subdued, KindIcon(kind));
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
                            title_right, title.c_str(), nullptr, nullptr);
  std::string meta = local ? KindLabel(local->kind) : "Board review";
  if (local && !local->target.empty())
    meta += "  ·  " + local->target;
  else if (row.board && !row.board->author.empty())
    meta += "  ·  " + row.board->author;
  else if (local && !local->author.empty())
    meta += "  ·  " + local->author;
  const auto* decision =
      local ? core::FindProposalMergeDecision(decisions_, *local) : nullptr;
  if ((decision && decision->approved) ||
      (row.board && BoardApproved(*row.board)))
    meta += "  ·  Accepted";
  else if (local && local->state != State::kQueued)
    meta += std::string("  ·  ") + StateLabel(local->state);
  else if (!local)
    meta += std::string("  ·  ") + core::ReviewGroupName(row.group);
  if (row.board && row.board->needs_re_review)
    meta += "  ·  Needs re-review";
  if (health.missing_packet && health.stale)
    meta += "  ·  Missing & Stale";
  {
    gui::TextRoleScope caption_role(gui::TextRole::kCaption);
    gui::StyleColorGuard metadata_color(ImGuiCol_Text,
                                        gui::GetTextSecondaryVec4());
    ImGui::RenderTextEllipsis(draw, ImVec2(x, pos.y + line * 1.6f),
                              ImVec2(right, pos.y + line * 2.8f), right,
                              meta.c_str(), nullptr, nullptr);
  }
}

void ProposalInboxPanel::DrawChanges(const ReviewRow& row) {
  const Entry* local = row.local ? &*row.local : nullptr;
  const auto* board = row.board ? &*row.board : nullptr;
  if (board && !board->tldr.empty())
    ImGui::TextWrapped("%s", board->tldr.c_str());
  if (board && !board->ask.empty()) {
    {
      gui::TextRoleScope caption_role(gui::TextRole::kCaption);
      gui::TextMutedUnformatted("Ask");
    }
    ImGui::SameLine();
    ImGui::TextWrapped("%s", board->ask.c_str());
  }
  if (board && board->RequiresBoardDecisionForm()) {
    gui::StyleColorGuard choice_color(ImGuiCol_Text, gui::GetWarningColor());
    ImGui::TextWrapped(
        "%d design choice(s) to answer on the planning board before this can "
        "be accepted.",
        board->question_count + board->story_beat_count);
  }
  if (board) {
    std::string version;
    const auto add = [&](const std::string& piece) {
      version += (version.empty() ? "" : "  ·  ") + piece;
    };
    if (board->board_revision > 0)
      add(absl::StrFormat("Board revision %d", board->board_revision));
    if (!board->board_sha256.empty())
      add("Board " + ShortDigest(board->board_sha256));
    if (!board->candidate_sha256.empty())
      add("ROM " + ShortDigest(board->candidate_sha256));
    if (!board->updated_at.empty())
      add("Updated " + board->updated_at);
    if (!version.empty()) {
      gui::TextRoleScope caption_role(gui::TextRole::kCaption);
      gui::TextMutedWrapped("%s", version.c_str());
    }
  }
  ImGui::SeparatorText("Changes");
  std::vector<std::pair<std::string, std::string>> changes;
  if (board) {
    for (const auto& change : board->changes)
      changes.emplace_back(change, "");
  }
  if (changes.empty() && local) {
    if (!local->target.empty())
      changes.emplace_back("Target", local->target);
    changes.emplace_back("Revision", std::to_string(local->revision));
    const auto short_sha = [](const std::string& sha) {
      return sha.empty() ? std::string("none") : sha.substr(0, 8);
    };
    if (!local->baseline_sha256.empty() || !local->candidate_sha256.empty())
      changes.emplace_back("ROM", short_sha(local->baseline_sha256) + " → " +
                                      short_sha(local->candidate_sha256));
    if (!local->branch.empty())
      changes.emplace_back("Branch", local->branch);
  }
  if (changes.empty()) {
    gui::TextRoleScope caption_role(gui::TextRole::kCaption);
    gui::TextMutedUnformatted("No change summary was offered.");
  } else if (ImGui::BeginTable("##changes", 2,
                               ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                   ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("What", ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableSetupColumn("Detail", ImGuiTableColumnFlags_WidthStretch, 1.5f);
    ImGui::TableHeadersRow();
    for (const auto& [what, detail] : changes) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextWrapped("%s", what.c_str());
      ImGui::TableSetColumnIndex(1);
      if (what == "ROM" || what == "Branch") {
        gui::TextRoleScope mono_role(gui::TextRole::kMono);
        ImGui::TextWrapped("%s", detail.c_str());
      } else {
        ImGui::TextWrapped("%s", detail.c_str());
      }
    }
    ImGui::EndTable();
  }
  if (row.group == Group::kWaiting || row.group == Group::kLater) {
    const std::string owner = RowKind(row) + "/" + RowId(row);
    if (owner != note_owner_) {
      if (!note_owner_.empty()) {
        if (note_.empty()) {
          note_drafts_.erase(note_owner_);
        } else {
          note_drafts_[note_owner_] = note_;
        }
      }
      note_owner_ = owner;
      const auto it = note_drafts_.find(owner);
      note_ = it != note_drafts_.end() ? it->second : std::string{};
    }
    ImGui::SeparatorText("Note to agent");
    const bool has_note = !absl::StripAsciiWhitespace(note_).empty();
    if (has_note) {
      gui::StatusBadge("Draft (unsent)", gui::ButtonType::Warning,
                       ICON_MD_EDIT_NOTE);
      ImGui::SameLine();
      if (ImGui::SmallButton("Clear##note-clear")) {
        note_.clear();
        note_drafts_.erase(owner);
      }
      ImGui::SetItemTooltip("Clear the unsent note draft for this proposal");
    } else if (note_sent_owner_ == owner) {
      gui::StatusBadge("Sent to board", gui::ButtonType::Success,
                       ICON_MD_CHECK_CIRCLE);
    } else {
      gui::StatusBadge("Empty", gui::ButtonType::Default, ICON_MD_NOTES);
    }
    ImGui::Spacing();
    {
      gui::TextRoleScope caption_role(gui::TextRole::kCaption);
      gui::TextMutedWrapped(
          "Say what to change. Saved as a per-proposal draft until sent back.");
    }
    ImGui::InputTextMultiline(
        "##note-to-agent", &note_,
        ImVec2(-FLT_MIN, 5.0f * ImGui::GetTextLineHeightWithSpacing()));
    if (ImGui::IsItemEdited()) {
      if (note_.empty()) {
        note_drafts_.erase(owner);
      } else {
        note_drafts_[owner] = note_;
        note_sent_owner_.clear();
      }
    }
  }
}

void ProposalInboxPanel::DrawDetails(const ReviewRow& row, bool compact) {
  const Entry* local = row.local ? &*row.local : nullptr;
  const auto* board = row.board ? &*row.board : nullptr;
  if (compact) {
    if (ImGui::SmallButton(ICON_MD_ARROW_BACK " Queue##back-to-queue")) {
      narrow_tab_ = 0;
    }
    ImGui::SetItemTooltip("Return to the proposal queue list");
    ImGui::Separator();
  }
  const std::string kind = RowKind(row);
  const std::string id = RowId(row);
  gui::IdScope detail_kind_id(kind.c_str());
  gui::IdScope detail_entry_id(id.c_str());
  const auto health = HealthFor(row);
  const auto* decision =
      local ? core::FindProposalMergeDecision(decisions_, *local) : nullptr;
  const bool board_route = board_connected() && board;
  const bool board_approved = board && BoardApproved(*board);
  const bool approved = (decision && decision->approved) || board_approved;
  const bool board_open = board_route && (row.group == Group::kWaiting ||
                                          row.group == Group::kLater);
  const bool local_reviewable = local && local->state == State::kInReview;
  const bool can_accept = !approved && (board_open || local_reviewable);
  const bool can_send_back = board_open;
  const bool can_defer = !IsHistoryGroup(row.group) &&
                         row.group != Group::kLater &&
                         (board_open || local != nullptr);
  const bool needs_form = board_open && board->RequiresBoardDecisionForm();
  const char* accept_label = needs_form ? "Choose on board…" : "Accept";
  CellReview review;
  if (local_reviewable && local->kind == "overworld" &&
      !health.missing_packet && actions_.review_cells)
    review = actions_.review_cells(*local);
  const bool can_apply = local_reviewable && !review.blocked &&
                         actions_.can_apply && actions_.can_apply(*local);
  const bool show_disabled_apply =
      local_reviewable && (health.missing_packet || review.blocked);
  const Entry* comparison = local ? ComparisonForDraft(*local, rows_) : nullptr;
  const bool whole_rom = comparison && comparison != local;
  const char* compare_label =
      whole_rom ? "Compare whole ROM" : "Compare draft ROM";
  const auto& style = ImGui::GetStyle();
  const auto button_width = [&](const char* label) {
    return ImGui::CalcTextSize(label).x + 2 * style.FramePadding.x +
           style.ItemSpacing.x;
  };
  const float action_width =
      (can_accept ? button_width(accept_label) : 0.0f) +
      (can_send_back ? button_width("Send back") : 0.0f) +
      (comparison ? button_width(compare_label) : 0.0f) +
      ((can_apply || show_disabled_apply) ? button_width("Apply") : 0.0f) +
      (can_defer ? button_width("Defer") : 0.0f) +
      (local ? button_width(OpenLabel(local->kind)) : 0.0f) +
      ImGui::GetFontSize() * 2;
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
  {
    gui::TextRoleScope caption_role(gui::TextRole::kCaption);
    if (local) {
      gui::TextMuted("%s  ·  Revision %d  ·  %s",
                     local->target.empty() ? KindLabel(local->kind)
                                           : local->target.c_str(),
                     local->revision, StateLabel(local->state));
    } else {
      gui::TextMuted("Board review  ·  %s", core::ReviewGroupName(row.group));
    }
  }
  if (health.missing_packet) {
    gui::StatusBadge("Missing packet", gui::ButtonType::Error, ICON_MD_ERROR);
  }
  if (health.stale) {
    if (health.missing_packet) {
      ImGui::SameLine();
    }
    gui::StatusBadge("Stale baseline", gui::ButtonType::Warning,
                     ICON_MD_WARNING);
  }
  {
    gui::TextRoleScope heading_role(gui::TextRole::kHeading);
    ImGui::TextWrapped("%s", RowTitle(row).c_str());
  }
  if (header_columns)
    ImGui::TableSetColumnIndex(1);
  else
    ImGui::Spacing();
  const float right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  bool first_action = true;
  const auto place = [&](const char* label) {
    if (!first_action && ImGui::GetItemRectMax().x + style.ItemSpacing.x +
                                 ImGui::CalcTextSize(label).x +
                                 2 * style.FramePadding.x <=
                             right)
      ImGui::SameLine();
    first_action = false;
  };
  // Accept is the one approve action: the board verdict when connected.
  if (can_accept) {
    place(accept_label);
    if (gui::PrimaryButton(accept_label)) {
      if (needs_form) {
        requested_ = Request{local ? *local : Entry{}, Action::kChooseOnBoard,
                             std::nullopt, board->id};
      } else if (board_open) {
        requested_ = Request{local ? *local : Entry{},
                             Action::kApprove,
                             std::nullopt,
                             board->id,
                             {},
                             PreconditionFor(*board)};
      } else {
        requested_ = Request{*local, Action::kApprove};
      }
    }
    if (needs_form) {
      ImGui::SetItemTooltip(
          "This item has %d design choice(s). Opens the planning board "
          "decision form so your choices are recorded explicitly.",
          board->question_count + board->story_beat_count);
    } else if (board_open) {
      ImGui::SetItemTooltip(
          "Record your accept on the planning board. Landing is a separate "
          "step.");
    } else {
      ImGui::SetItemTooltip(
          "Record approval for revision %d. Merging is a separate step.",
          local->revision);
    }
  }
  if (can_send_back) {
    place("Send back");
    const bool has_note = !absl::StripAsciiWhitespace(note_).empty();
    {
      gui::DisabledScope disable_send_back(!has_note);
      if (ImGui::Button("Send back")) {
        requested_ = Request{local ? *local : Entry{}, Action::kSendBack,
                             std::nullopt, board->id, note_};
      }
    }
    if (!has_note) {
      gui::DisabledTooltip("Write a note to the agent first.");
    } else {
      ImGui::SetItemTooltip(
          "Send the note below to the planning board and request changes");
    }
  }
  if (local) {
    place(OpenLabel(local->kind));
    if (can_accept ? ImGui::Button(OpenLabel(local->kind))
                   : gui::PrimaryButton(OpenLabel(local->kind)))
      requested_ = {*local, Action::kOpen};
    ImGui::SetItemTooltip("Open and inspect this proposal inside the editor");
  }
  if (comparison) {
    place(compare_label);
    if (ImGui::Button(compare_label))
      requested_ = Request{*comparison, Action::kCompare,
                           whole_rom ? std::optional{*local} : std::nullopt};
    if (whole_rom) {
      ImGui::SetItemTooltip("Review all ROM changes in %s.",
                            comparison->title.c_str());
    } else {
      ImGui::SetItemTooltip("Compare this draft ROM against the live baseline");
    }
  }
  if (show_disabled_apply) {
    place("Apply");
    {
      gui::DisabledScope disable_apply(true);
      ImGui::Button("Apply");
    }
    gui::DisabledTooltip(review.blocked ? review.message.c_str()
                                        : health.detail.c_str());
  } else if (can_apply) {
    place("Apply");
    if (ImGui::Button("Apply"))
      requested_ = {*local, Action::kApply};
    if (health.stale) {
      ImGui::SetItemTooltip("%s", health.detail.c_str());
    } else {
      ImGui::SetItemTooltip(
          "Apply this reviewed revision into the current session");
    }
  }
  if (can_defer) {
    place("Defer");
    if (ImGui::Button("Defer##strip")) {
      if (board_open) {
        requested_ = Request{local ? *local : Entry{}, Action::kLater,
                             std::nullopt, board->id};
      } else {
        requested_ = {*local, Action::kLater};
      }
    }
    ImGui::SetItemTooltip(
        "Keep for later — move this proposal out of the active queue");
  }
  place(ICON_MD_MORE_HORIZ);
  if (ImGui::Button(ICON_MD_MORE_HORIZ "##actions"))
    ImGui::OpenPopup("actions");
  ImGui::SetItemTooltip(
      "More actions (Compare ROMs, Keep for later, Dismiss, Restore)");
  if (ImGui::BeginPopup("actions")) {
    if (local && local->kind == "workbench" &&
        !local->baseline_rom_path.empty() &&
        !local->candidate_rom_path.empty() && ImGui::MenuItem("Compare ROMs"))
      requested_ = {*local, Action::kCompare};
    if (!IsHistoryGroup(row.group)) {
      if (row.group != Group::kLater) {
        // The board is the authority when it is open, even for a linked
        // queue row: it syncs the board and every linked proposal together.
        if (board_open) {
          if (ImGui::MenuItem("Keep for later"))
            requested_ = Request{local ? *local : Entry{}, Action::kLater,
                                 std::nullopt, board->id};
        } else if (local && ImGui::MenuItem("Keep for later")) {
          requested_ = {*local, Action::kLater};
        }
      }
      if (local && ImGui::MenuItem("Dismiss"))
        requested_ = {*local, Action::kDismiss};
    } else if (local && local->state == State::kDismissed &&
               ImGui::MenuItem("Restore")) {
      requested_ = {*local, Action::kRestore};
    }
    ImGui::EndPopup();
  }
  if (header_columns)
    ImGui::EndTable();
  ImGui::Separator();
  if (!review.message.empty()) {
    gui::StyleColorGuard color(ImGuiCol_Text, review.blocked
                                                  ? gui::GetWarningColor()
                                                  : gui::GetSuccessColor());
    ImGui::TextWrapped("%s", review.message.c_str());
  }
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
  if (!decision_error_.empty()) {
    ImGui::TextWrapped("Cannot read merge decisions: %s",
                       decision_error_.c_str());
  } else if (approved) {
    gui::StatusBadge("Accepted", gui::ButtonType::Success,
                     ICON_MD_CHECK_CIRCLE);
    if (decision && decision->approved)
      ImGui::SetItemTooltip("Recorded %s", decision->decided_at.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Withdraw approval")) {
      requested_ = board_route && board_approved
                       ? Request{local ? *local : Entry{}, Action::kWithdraw,
                                 std::nullopt, board->id}
                       : Request{*local, Action::kWithdraw};
    }
    ImGui::SetItemTooltip("Reopen this item so it returns to review");
  }
  if (local && local->kind == "workbench" && !local->candidate_sha256.empty() &&
      local->candidate_sha256 == local->baseline_sha256) {
    ImGui::TextWrapped("The offered draft ROM matches its own baseline.");
  }
  ImGui::Spacing();
  if (local)
    preview_.Draw(*local, directory_);
  ImGui::Spacing();
  if (local && !local->summary.empty() && local->summary != local->title &&
      !(board && board->tldr == local->summary))
    ImGui::TextWrapped("%s", local->summary.c_str());
  ImGui::Spacing();
  DrawChanges(row);
  const std::string author = board && !board->author.empty()
                                 ? board->author
                                 : (local ? local->author : "");
  const std::string updated = board && !board->updated_at.empty()
                                  ? board->updated_at
                                  : (local ? local->updated_at : "");
  const std::string branch = local ? local->branch : "";
  if (!author.empty() || !branch.empty() || !updated.empty()) {
    ImGui::Spacing();
    if (ImGui::TreeNode("Source")) {
      gui::TextRoleScope caption_role(gui::TextRole::kCaption);
      if (!author.empty()) {
        gui::TextMutedUnformatted("Author:");
        ImGui::SameLine();
        ImGui::TextWrapped("%s", author.c_str());
      }
      if (!branch.empty()) {
        gui::TextMutedUnformatted("Branch:");
        ImGui::SameLine();
        gui::TextRoleScope mono_role(gui::TextRole::kMono);
        ImGui::TextWrapped("%s", branch.c_str());
      }
      if (!updated.empty()) {
        gui::TextMutedUnformatted("Updated:");
        ImGui::SameLine();
        gui::TextRoleScope mono_role(gui::TextRole::kMono);
        ImGui::TextWrapped("%s", updated.c_str());
      }
      ImGui::TreePop();
    }
  }
}

void ProposalInboxPanel::DrawBoardStatus() {
  if (actions_.board_http) {
    if (board_) {
      gui::StatusBadge(
          absl::StrFormat("Board synced · %d waiting", pending_count_).c_str(),
          gui::ButtonType::Success, ICON_MD_CLOUD_DONE);
    } else if (board_offline_) {
      gui::StatusBadge(
          absl::StrFormat("Board offline · %d local", pending_count_).c_str(),
          gui::ButtonType::Warning, ICON_MD_CLOUD_OFF);
    } else {
      gui::StatusBadge("Connecting board…", gui::ButtonType::Info,
                       ICON_MD_CLOUD_QUEUE);
    }
  } else {
    gui::StatusBadge(
        absl::StrFormat("Local queue · %d waiting", pending_count_).c_str(),
        gui::ButtonType::Default, ICON_MD_INBOX);
  }
  ImGui::SameLine();
  if (gui::SmallIconButton(ICON_MD_REFRESH "##board-refresh")) {
    refresh_requested_ = true;
    if (actions_.board_http) {
      board_refresh_requested_ = true;
      StartBoardFetch(true);
    }
  }
  ImGui::SetItemTooltip("Refresh proposals and planning board status");
  if (!board_error_.empty()) {
    gui::StyleColorGuard error_color(ImGuiCol_Text, gui::GetErrorColor());
    ImGui::TextWrapped("%s", board_error_.c_str());
  }
}

void ProposalInboxPanel::DrawCompactDrawer(
    const std::function<void()>& on_open_full_inbox) {
  const float line = ImGui::GetTextLineHeight();
  const float pad = ImGui::GetStyle().FramePadding.x;
  ImDrawList* draw = ImGui::GetWindowDrawList();

  // Header: pending badge · board status · Refresh · Open Full Inbox
  {
    const std::string pending_label =
        pending_count_ > 0 ? absl::StrFormat("%d", pending_count_) : "0";
    const ImVec2 badge_size = ImGui::CalcTextSize(pending_label.c_str());
    const float badge_pad = pad * 0.8f;
    const float badge_w = badge_size.x + badge_pad * 2.0f;
    const float badge_h = line + 2.0f;
    const ImVec2 badge_pos = ImGui::GetCursorScreenPos();
    const ImU32 badge_bg = ImGui::ColorConvertFloat4ToU32(
        pending_count_ > 0 ? gui::GetPrimaryVec4()
                           : gui::GetSurfaceContainerHighVec4());
    const ImU32 badge_fg = ImGui::ColorConvertFloat4ToU32(
        pending_count_ > 0 ? gui::GetOnPrimaryVec4()
                           : gui::GetTextSecondaryVec4());
    draw->AddRectFilled(badge_pos,
                        ImVec2(badge_pos.x + badge_w, badge_pos.y + badge_h),
                        badge_bg, 4.0f);
    draw->AddText(ImVec2(badge_pos.x + badge_pad, badge_pos.y + 1.0f), badge_fg,
                  pending_label.c_str());
    ImGui::Dummy(ImVec2(badge_w, badge_h));
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%d proposal(s) waiting", pending_count_);
    }

    ImGui::SameLine();
    if (board_connected()) {
      gui::ColoredText(ICON_MD_CLOUD_DONE " Connected", gui::GetSuccessVec4());
    } else if (actions_.board_http && board_offline_) {
      gui::ColoredText(ICON_MD_CLOUD_OFF " Offline", gui::GetWarningVec4());
    } else {
      gui::ColoredText(ICON_MD_COMPUTER " Local", gui::GetTextSecondaryVec4());
    }

    const float actions_w = ImGui::CalcTextSize(ICON_MD_REFRESH).x +
                            ImGui::CalcTextSize(ICON_MD_OPEN_IN_NEW).x +
                            pad * 4.0f + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SameLine(std::max(
        ImGui::GetCursorPosX(),
        ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - actions_w));
    if (gui::SmallIconButton(ICON_MD_REFRESH "##compact_refresh")) {
      refresh_requested_ = true;
      if (actions_.board_http) {
        StartBoardFetch(true);
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Refresh proposals");
    }
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_OPEN_IN_NEW "##compact_open_full") &&
        on_open_full_inbox) {
      on_open_full_inbox();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Open Full Inbox");
    }
  }

  ImGui::Spacing();
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  ImGui::InputTextWithHint("##compact-proposal-search", "Search proposals…",
                           &search_);

  {
    const float avail = ImGui::GetContentRegionAvail().x;
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float tab_w = std::max(1.0f, (avail - gap) * 0.5f);
    if (ImGui::Selectable("Waiting##compact_filter_waiting",
                          compact_waiting_only_, 0, ImVec2(tab_w, 0))) {
      compact_waiting_only_ = true;
    }
    ImGui::SameLine(0.0f, gap);
    if (ImGui::Selectable("All##compact_filter_all", !compact_waiting_only_, 0,
                          ImVec2(tab_w, 0))) {
      compact_waiting_only_ = false;
    }
  }

  if (project_path_.empty()) {
    gui::EmptyStateOptions opts;
    opts.icon = ICON_MD_FOLDER_OPEN;
    opts.title = "Open a project to inspect proposals";
    opts.detail = "Proposal triage needs an open project.";
    opts.compact = true;
    gui::DrawEmptyState(opts);
    return;
  }

  if (!load_error_.empty()) {
    gui::StyleColorGuard error_color(ImGuiCol_Text, gui::GetErrorColor());
    ImGui::TextWrapped("%s", load_error_.c_str());
  }
  if (!action_error_.empty()) {
    gui::StyleColorGuard error_color(ImGuiCol_Text, gui::GetErrorColor());
    ImGui::TextWrapped("%s", action_error_.c_str());
  }

  std::vector<const ReviewRow*> matching;
  matching.reserve(review_.rows.size());
  for (const auto& row : review_.rows) {
    if (compact_waiting_only_ && row.group != Group::kWaiting) {
      continue;
    }
    if (MatchesFilter(row)) {
      matching.push_back(&row);
    }
  }

  if (matching.empty()) {
    gui::EmptyStateOptions opts;
    opts.icon = ICON_MD_INBOX;
    opts.title =
        !search_.empty()
            ? "No matching proposals"
            : (compact_waiting_only_ ? "No proposals waiting" : "No proposals");
    opts.detail = !search_.empty()
                      ? "Try a different search or switch to All."
                      : "New proposals will appear here for triage.";
    opts.compact = true;
    gui::DrawEmptyState(opts);
    return;
  }

  if (ImGui::BeginChild("##compact-proposal-list", ImVec2(0, 0),
                        ImGuiChildFlags_None,
                        ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
    ImDrawList* list_draw = ImGui::GetWindowDrawList();
    for (const ReviewRow* row_ptr : matching) {
      const ReviewRow& row = *row_ptr;
      const Entry* local = row.local ? &*row.local : nullptr;
      const std::string kind = RowKind(row);
      const std::string id = RowId(row);
      const std::string title = RowTitle(row);
      gui::IdScope compact_kind_id(kind.c_str());
      gui::IdScope compact_entry_id(id.c_str());

      const ImVec2 row_min = ImGui::GetCursorScreenPos();
      const float row_w = ImGui::GetContentRegionAvail().x;
      const float row_h = 2.55f * line + ImGui::GetStyle().ItemSpacing.y;
      list_draw->AddRectFilled(
          row_min, ImVec2(row_min.x + row_w, row_min.y + row_h),
          ImGui::ColorConvertFloat4ToU32(gui::GetSurfaceContainerHighVec4()),
          4.0f);

      const char* badge_text =
          local ? StateLabel(local->state) : core::ReviewGroupName(row.group);
      ImVec4 badge_color = gui::GetTextSecondaryVec4();
      if (row.group == Group::kWaiting ||
          (local && (local->state == State::kQueued ||
                     local->state == State::kInReview))) {
        badge_color = gui::GetPrimaryVec4();
      } else if (row.group == Group::kLater ||
                 (local && local->state == State::kLater)) {
        badge_color = gui::GetWarningVec4();
      } else if (row.group == Group::kLanded ||
                 (local && (local->state == State::kApplied ||
                            local->state == State::kLanded))) {
        badge_color = gui::GetSuccessVec4();
      }

      const ImVec2 badge_sz = ImGui::CalcTextSize(badge_text);
      const float title_y = row_min.y + pad * 0.5f;
      const ImVec2 icon_pos(row_min.x + pad, title_y);
      list_draw->AddText(icon_pos, ImGui::GetColorU32(gui::GetPrimaryVec4()),
                         KindIcon(kind));
      const float icon_w = ImGui::CalcTextSize(KindIcon(kind)).x;
      const float title_x = icon_pos.x + icon_w + pad;
      const float title_right = row_min.x + row_w - pad - badge_sz.x - pad;
      ImGui::RenderTextEllipsis(
          list_draw, ImVec2(title_x, title_y),
          ImVec2(std::max(title_x, title_right), title_y + line), title_right,
          title.c_str(), nullptr, nullptr);
      list_draw->AddText(ImVec2(title_right + pad, title_y),
                         ImGui::GetColorU32(badge_color), badge_text);

      ImGui::SetCursorScreenPos(
          ImVec2(row_min.x + pad, row_min.y + line + pad));
      bool first_btn = true;
      const auto place_btn = [&](const char* label) {
        if (!first_btn) {
          ImGui::SameLine();
        }
        first_btn = false;
        return ImGui::SmallButton(label);
      };

      if (local && actions_.open) {
        if (place_btn("Open##compact_open")) {
          requested_ = {*local, Action::kOpen};
        }
      }
      if (local && actions_.diff) {
        if (place_btn("Diff##compact_diff")) {
          requested_ = {*local, Action::kCompare};
        }
      }
      if (place_btn("Full Inbox##compact_full")) {
        if (local) {
          (void)SelectRevision(*local);
        } else {
          SelectRow(row);
        }
        if (on_open_full_inbox) {
          on_open_full_inbox();
        }
      }

      ImGui::SetCursorScreenPos(ImVec2(
          row_min.x, row_min.y + row_h + ImGui::GetStyle().ItemSpacing.y));
      ImGui::Dummy(ImVec2(row_w, 0.0f));
    }
  }
  ImGui::EndChild();

  if (requested_) {
    auto action = std::move(*requested_);
    requested_.reset();
    if (!action.board_item_id.empty())
      RunBoardAction(action);
    else
      RunAction(action.entry, action.action,
                action.from_draft ? &*action.from_draft : nullptr);
  }
}

void ProposalInboxPanel::Draw(bool*) {
  if (directory_.empty()) {
    gui::TextMutedWrapped("Open a project to see its proposals.");
    return;
  }
  if (actions_.draw_ipad && actions_.draw_ipad())
    return;
  const ImGuiStyle& style = ImGui::GetStyle();
  const float clear_width =
      search_.empty() ? 0.0f : ImGui::GetFrameHeight() + style.ItemSpacing.x;
  const float add_width =
      ImGui::CalcTextSize("Add private ROM…").x + style.FramePadding.x * 2.0f;
  ImGui::SetNextItemWidth(
      std::max(ImGui::GetFontSize() * 4.5f, ImGui::GetContentRegionAvail().x -
                                                clear_width - add_width -
                                                style.ItemSpacing.x));
  ImGui::InputTextWithHint("##proposal-search", "Find a proposal…", &search_);
  if (!search_.empty()) {
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_CLEAR "##clear-search")) {
      search_.clear();
    }
    ImGui::SetItemTooltip("Clear search filter");
  }
  ImGui::SameLine();
  DrawAddRom();
  DrawBoardStatus();
  if (!load_error_.empty()) {
    gui::StyleColorGuard error_color(ImGuiCol_Text, gui::GetErrorColor());
    ImGui::TextWrapped("%s", load_error_.c_str());
  }
  if (!action_error_.empty()) {
    gui::StyleColorGuard error_color(ImGuiCol_Text, gui::GetErrorColor());
    ImGui::TextWrapped("%s", action_error_.c_str());
  }
  ImGui::Spacing();

  // Waiting / Later / Landed / Sent back; Archived only shows in a search.
  struct Line {
    Group group;
    const ReviewRow* row;  // Null for a group header.
    int count;
  };
  const bool searching = !search_.empty();
  std::vector<const ReviewRow*> matching;
  std::vector<Line> lines;
  for (const Group group : kGroupOrder) {
    if (group == Group::kArchived && !searching)
      continue;
    std::vector<const ReviewRow*> members;
    for (const auto& row : review_.rows) {
      if (row.group == group && MatchesFilter(row))
        members.push_back(&row);
    }
    if (members.empty() && group != Group::kWaiting)
      continue;
    lines.push_back({group, nullptr, static_cast<int>(members.size())});
    const bool open = searching || group_open_[static_cast<int>(group)];
    for (const ReviewRow* row : members) {
      matching.push_back(row);
      if (open)
        lines.push_back({group, row, 0});
    }
  }
  if (matching.empty()) {
    gui::TextRoleScope caption_role(gui::TextRole::kCaption);
    gui::TextMutedUnformatted(searching ? "No matching proposals."
                                        : "No proposals waiting.");
    return;
  }
  auto selected = std::find_if(
      matching.begin(), matching.end(),
      [this](const ReviewRow* row) { return RowIsSelected(*row); });
  if (selected == matching.end()) {
    selected = std::find_if(
        matching.begin(), matching.end(),
        [](const ReviewRow* row) { return row->group == Group::kWaiting; });
    if (selected == matching.end())
      selected = matching.begin();
    SelectRow(**selected);
  }
  const ReviewRow* selected_row = *selected;
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float em = ImGui::GetFontSize();
  const bool wide = gui::LayoutHelpers::ShouldUseSplitLayout(avail.x, em);
  const auto draw_list = [&](const ImVec2& list_size) {
    gui::StyleVarGuard list_rounding(ImGuiStyleVar_ChildRounding,
                                     style.FrameRounding);
    gui::StyleColorGuard list_bg(ImGuiCol_ChildBg,
                                 gui::GetSurfaceContainerVec4());
    if (ImGui::BeginChild("##proposal-list", list_size,
                          ImGuiChildFlags_Borders)) {
      const float line_height = ImGui::GetTextLineHeight();
      const float row_height = 3.05f * line_height;
      ImGuiListClipper clip;
      clip.Begin(static_cast<int>(lines.size()),
                 row_height + style.ItemSpacing.y);
      int selected_line = -1;
      for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].row == selected_row)
          selected_line = static_cast<int>(i);
      }
      if (reveal_selection_ && selected_line >= 0)
        clip.IncludeItemByIndex(selected_line);
      while (clip.Step()) {
        for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
          const Line& entry = lines[static_cast<size_t>(i)];
          if (entry.row) {
            DrawRow(*entry.row);
            if (reveal_selection_ && i == selected_line) {
              ImGui::SetScrollHereY(0.5f);
              reveal_selection_ = false;
            }
            continue;
          }
          const int index = static_cast<int>(entry.group);
          const bool open = searching || group_open_[index];
          gui::IdScope group_id(index + 1);
          const auto pos = ImGui::GetCursorScreenPos();
          if (ImGui::Selectable(
                  "##group", false, 0,
                  ImVec2(ImGui::GetContentRegionAvail().x, row_height)) &&
              !searching)
            group_open_[index] = !group_open_[index];
          const std::string label = absl::StrFormat(
              "%s  %s (%d)", open ? ICON_MD_EXPAND_MORE : ICON_MD_CHEVRON_RIGHT,
              core::ReviewGroupName(entry.group), entry.count);
          ImGui::GetWindowDrawList()->AddText(
              ImVec2(pos.x + .5f * line_height,
                     pos.y + .5f * (row_height - line_height)),
              ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
        }
      }
    }
    ImGui::EndChild();
  };
  const auto draw_detail = [&](bool compact) {
    gui::StyleVarGuard detail_rounding(ImGuiStyleVar_ChildRounding,
                                       style.FrameRounding);
    gui::StyleVarGuard detail_padding(ImGuiStyleVar_WindowPadding,
                                      ImVec2(em, .8f * em));
    gui::StyleColorGuard detail_bg(ImGuiCol_ChildBg,
                                   gui::GetSurfaceContainerVec4());
    if (ImGui::BeginChild("##proposal-detail", ImVec2(0, 0),
                          ImGuiChildFlags_Borders)) {
      DrawDetails(*selected_row, compact);
    }
    ImGui::EndChild();
  };
  if (wide) {
    const float list_width =
        gui::LayoutHelpers::ComputeMasterPaneWidth(avail.x, em);
    draw_list(ImVec2(list_width, 0));
    ImGui::SameLine();
    draw_detail(/*compact=*/false);
  } else {
    const std::string queue_tab = absl::StrFormat(
        "Queue (%d)##narrow-queue", static_cast<int>(matching.size()));
    if (gui::ToggleButton(queue_tab.c_str(), narrow_tab_ == 0)) {
      narrow_tab_ = 0;
    }
    ImGui::SetItemTooltip("Browse grouped proposals");
    ImGui::SameLine();
    if (gui::ToggleButton("Review##narrow-review", narrow_tab_ == 1)) {
      narrow_tab_ = 1;
    }
    ImGui::SetItemTooltip("Inspect and act on the selected proposal");
    ImGui::Spacing();
    if (narrow_tab_ == 0) {
      draw_list(ImVec2(0, 0));
    } else {
      draw_detail(/*compact=*/true);
    }
  }
  if (requested_) {
    auto action = std::move(*requested_);
    requested_.reset();
    if (!action.board_item_id.empty())
      RunBoardAction(action);
    else
      RunAction(action.entry, action.action,
                action.from_draft ? &*action.from_draft : nullptr);
  }
}
}  // namespace yaze::editor
