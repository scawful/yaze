#include "app/editor/agent/ui/window/agent_desk_panel.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "app/editor/agent/review_board.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "rom/rom.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

constexpr auto kAutoPollInterval = std::chrono::seconds(2);

absl::StatusOr<std::string> ReadTextFile(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return absl::NotFoundError(absl::StrFormat("Cannot open %s", path));
  }
  std::ostringstream buffer;
  buffer << input.rdbuf();
  if (!input.good() && !input.eof()) {
    return absl::InternalError(absl::StrFormat("Failed reading %s", path));
  }
  return buffer.str();
}

void HashCombine(uint64_t* seed, uint64_t value) {
  *seed ^= value + 0x9e3779b97f4a7c15ULL + (*seed << 6) + (*seed >> 2);
}

void HashDirectoryMtimes(const fs::path& dir, uint64_t* seed) {
  if (dir.empty()) {
    return;
  }
  std::error_code ec;
  if (!fs::exists(dir, ec) || ec) {
    return;
  }
  auto dir_mtime = fs::last_write_time(dir, ec);
  if (!ec) {
    HashCombine(seed,
                static_cast<uint64_t>(dir_mtime.time_since_epoch().count()));
  }
  if (!fs::is_directory(dir, ec) || ec) {
    return;
  }
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (ec) {
      break;
    }
    std::error_code entry_ec;
    auto mtime = entry.last_write_time(entry_ec);
    if (!entry_ec) {
      HashCombine(seed,
                  static_cast<uint64_t>(mtime.time_since_epoch().count()));
    }
    if (entry.is_directory(entry_ec) && !entry_ec) {
      for (const auto& child : fs::directory_iterator(entry.path(), entry_ec)) {
        if (entry_ec) {
          break;
        }
        std::error_code child_ec;
        auto child_mtime = child.last_write_time(child_ec);
        if (!child_ec) {
          HashCombine(seed, static_cast<uint64_t>(
                                child_mtime.time_since_epoch().count()));
        }
      }
    }
  }
}

void HashFileMtime(const std::string& path, uint64_t* seed) {
  if (path.empty()) {
    return;
  }
  std::error_code ec;
  auto mtime = fs::last_write_time(path, ec);
  if (!ec) {
    HashCombine(seed, static_cast<uint64_t>(mtime.time_since_epoch().count()));
  }
}

const char* KindBadgeLabel(core::UnifiedProposalKind kind) {
  switch (kind) {
    case core::UnifiedProposalKind::kReviewBoard:
      return "Review";
    case core::UnifiedProposalKind::kActor:
      return "Character";
    case core::UnifiedProposalKind::kLiveOverworld:
      return "Overworld";
    case core::UnifiedProposalKind::kLandingRequest:
      return "Landing";
    case core::UnifiedProposalKind::kPlanAgentUpdate:
      return "Plan";
  }
  return "Item";
}

ImVec4 KindBadgeColor(core::UnifiedProposalKind kind) {
  switch (kind) {
    case core::UnifiedProposalKind::kReviewBoard:
      return gui::GetInfoColor();
    case core::UnifiedProposalKind::kActor:
    case core::UnifiedProposalKind::kLiveOverworld:
      return gui::GetSuccessColor();
    case core::UnifiedProposalKind::kLandingRequest:
      return gui::GetWarningColor();
    case core::UnifiedProposalKind::kPlanAgentUpdate:
      return gui::GetModifiedColor();
  }
  return gui::GetDisabledColor();
}

ImVec4 PriorityColor(const std::string& priority) {
  if (priority == "high" || priority == "urgent") {
    return gui::GetErrorColor();
  }
  if (priority == "low") {
    return gui::GetDisabledColor();
  }
  return gui::GetInfoColor();
}

std::string ShortHash(std::string_view hash) {
  if (hash.size() <= 12) {
    return std::string(hash);
  }
  return std::string(hash.substr(0, 12));
}

bool ContainsCaseInsensitive(std::string_view haystack,
                             std::string_view needle) {
  if (needle.empty()) {
    return true;
  }
  return absl::StrContainsIgnoreCase(haystack, needle);
}

bool MatchesFilter(const core::UnifiedProposalEntry& entry,
                   AgentInboxFilter filter) {
  switch (filter) {
    case AgentInboxFilter::kWaitingOnYou:
      return entry.waiting_on_user;
    case AgentInboxFilter::kReviewBoards:
      return entry.kind == core::UnifiedProposalKind::kReviewBoard;
    case AgentInboxFilter::kLiveProposals:
      return entry.kind == core::UnifiedProposalKind::kLiveOverworld ||
             entry.kind == core::UnifiedProposalKind::kActor;
    case AgentInboxFilter::kLandingRequests:
      return entry.kind == core::UnifiedProposalKind::kLandingRequest;
    case AgentInboxFilter::kPlanUpdates:
      return entry.kind == core::UnifiedProposalKind::kPlanAgentUpdate;
    case AgentInboxFilter::kAll:
      return true;
  }
  return true;
}

void DrawProposalTrustBanner(const TrustCalibrationCue& cue) {
  const char* icon = ICON_MD_HELP_OUTLINE;
  ImVec4 color = gui::GetDisabledColor();
  switch (cue.state) {
    case TrustVerificationState::kVerified:
      icon = ICON_MD_VERIFIED;
      color = gui::GetSuccessColor();
      break;
    case TrustVerificationState::kWarning:
      icon = ICON_MD_WARNING;
      color = gui::GetWarningColor();
      break;
    case TrustVerificationState::kUnverified:
      icon = ICON_MD_HELP_OUTLINE;
      color = gui::GetDisabledColor();
      break;
  }
  {
    gui::StyleColorGuard guard(ImGuiCol_Text, color);
    ImGui::Text("%s [%s]", icon, cue.badge_label.c_str());
  }
  if (!cue.provenance_summary.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("%s", cue.provenance_summary.c_str());
  }
  if (!cue.diff_summary.empty()) {
    ImGui::TextDisabled("%s %s", ICON_MD_COMPARE_ARROWS,
                        cue.diff_summary.c_str());
  }
}

}  // namespace

AgentInboxCounts CountAgentInboxEntries(
    const std::vector<core::UnifiedProposalEntry>& entries) {
  AgentInboxCounts counts;
  counts.total = static_cast<int>(entries.size());
  for (const auto& entry : entries) {
    if (entry.waiting_on_user) {
      ++counts.waiting;
    }
    switch (entry.kind) {
      case core::UnifiedProposalKind::kReviewBoard:
        ++counts.review_boards;
        break;
      case core::UnifiedProposalKind::kActor:
      case core::UnifiedProposalKind::kLiveOverworld:
        ++counts.live_proposals;
        break;
      case core::UnifiedProposalKind::kLandingRequest:
        ++counts.landing_requests;
        break;
      case core::UnifiedProposalKind::kPlanAgentUpdate:
        ++counts.plan_updates;
        break;
    }
  }
  return counts;
}

std::vector<int> FilterAgentInboxEntries(
    const std::vector<core::UnifiedProposalEntry>& entries,
    AgentInboxFilter filter, std::string_view query) {
  const std::string_view trimmed = absl::StripAsciiWhitespace(query);
  std::vector<int> out;
  out.reserve(entries.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    const auto& entry = entries[i];
    if (!MatchesFilter(entry, filter)) {
      continue;
    }
    if (!trimmed.empty() && !ContainsCaseInsensitive(entry.id, trimmed) &&
        !ContainsCaseInsensitive(entry.title, trimmed) &&
        !ContainsCaseInsensitive(entry.summary, trimmed) &&
        !ContainsCaseInsensitive(entry.author, trimmed) &&
        !ContainsCaseInsensitive(entry.target, trimmed)) {
      continue;
    }
    out.push_back(static_cast<int>(i));
  }
  return out;
}

LandingHashCheck CompareLandingBaseHash(std::string_view expected_base_sha256,
                                        std::string_view current_rom_sha256) {
  const std::string expected =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(expected_base_sha256));
  if (expected.empty()) {
    return LandingHashCheck::kMissingBaseHash;
  }
  const std::string current =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(current_rom_sha256));
  if (current.empty()) {
    return LandingHashCheck::kNoRomLoaded;
  }
  return expected == current ? LandingHashCheck::kMatch
                             : LandingHashCheck::kMismatch;
}

TrustCalibrationCue EvaluateProposalTrust(
    const core::UnifiedProposalEntry& entry,
    const core::ReviewBoardSummary* board,
    std::optional<LandingHashCheck> hash_check,
    std::optional<bool> plan_cas_match, size_t diff_change_count) {
  TrustCalibrationCue cue;
  switch (entry.kind) {
    case core::UnifiedProposalKind::kLandingRequest:
      if (hash_check.has_value()) {
        switch (*hash_check) {
          case LandingHashCheck::kMatch:
            cue.state = TrustVerificationState::kVerified;
            cue.badge_label = "Hash Verified";
            break;
          case LandingHashCheck::kMismatch:
            cue.state = TrustVerificationState::kWarning;
            cue.badge_label = "Hash Mismatch";
            break;
          case LandingHashCheck::kMissingBaseHash:
            cue.state = TrustVerificationState::kWarning;
            cue.badge_label = "Missing Base Hash";
            break;
          case LandingHashCheck::kNoRomLoaded:
            cue.state = TrustVerificationState::kUnverified;
            cue.badge_label = "Unverified (No ROM)";
            break;
        }
      } else {
        cue.state = TrustVerificationState::kUnverified;
        cue.badge_label = "Unverified";
      }
      break;
    case core::UnifiedProposalKind::kPlanAgentUpdate:
      if (plan_cas_match.has_value()) {
        if (*plan_cas_match) {
          cue.state = TrustVerificationState::kVerified;
          cue.badge_label = "CAS Verified";
        } else {
          cue.state = TrustVerificationState::kWarning;
          cue.badge_label = "CAS Hash Differs";
        }
      } else {
        cue.state = TrustVerificationState::kUnverified;
        cue.badge_label = "Unverified";
      }
      break;
    case core::UnifiedProposalKind::kReviewBoard:
      if (!entry.status.empty() && entry.status != "current") {
        cue.state = TrustVerificationState::kWarning;
        cue.badge_label = "Stale / Superseded";
      } else {
        cue.state = TrustVerificationState::kUnverified;
        cue.badge_label = "Awaiting Sign-Off";
      }
      break;
    case core::UnifiedProposalKind::kLiveOverworld:
    case core::UnifiedProposalKind::kActor:
      cue.state = TrustVerificationState::kUnverified;
      cue.badge_label = "Unverified Proposal";
      break;
  }

  std::vector<std::string> provenance_parts;
  if (!entry.author.empty()) {
    provenance_parts.push_back("@" + entry.author);
  }
  if (!entry.status.empty()) {
    provenance_parts.push_back("status: " + entry.status);
  }
  if (!entry.packet_path.empty()) {
    provenance_parts.push_back(fs::path(entry.packet_path).filename().string());
  }
  cue.provenance_summary = absl::StrJoin(provenance_parts, " · ");

  std::vector<std::string> diff_parts;
  if (!entry.target.empty()) {
    diff_parts.push_back(entry.target);
  }
  if (diff_change_count > 0) {
    diff_parts.push_back(
        absl::StrFormat("%zu %s", diff_change_count,
                        diff_change_count == 1 ? "change" : "changes"));
  }
  if (board != nullptr && board->question_count > 0) {
    diff_parts.push_back(
        absl::StrFormat("%d %s", board->question_count,
                        board->question_count == 1 ? "question" : "questions"));
  }
  cue.diff_summary = absl::StrJoin(diff_parts, " · ");
  return cue;
}

absl::StatusOr<core::PlanAgentFileResult> ApplyPlanAgentUpdatePacket(
    const std::string& plan_path, const std::string& packet_path,
    bool dry_run) {
  if (plan_path.empty()) {
    return absl::FailedPreconditionError(
        "Project has no linked plan file to update");
  }
  auto text_or = ReadTextFile(packet_path);
  if (!text_or.ok()) {
    return text_or.status();
  }
  auto update_or = core::PlanAgentUpdate::Parse(*text_or);
  if (!update_or.ok()) {
    return update_or.status();
  }
  return core::ApplyPlanAgentUpdateToFile(plan_path, *update_or, dry_run);
}

void AgentDeskView::SetProjectContext(project::YazeProject* project) {
  const std::string new_path = project ? project->filepath : "";
  const std::string new_raw_boards =
      project ? project->planning.review_boards_dir : "";
  const std::string new_raw_proposals =
      project ? project->planning.proposals_dir : "";
  const std::string new_raw_proposal_folder =
      project ? project->workspace_folders.proposal_folder : "";
  if (has_cached_project_context_ && project_ == project &&
      new_path == cached_project_path_ &&
      new_raw_boards == cached_raw_boards_dir_ &&
      new_raw_proposals == cached_raw_proposals_dir_ &&
      new_raw_proposal_folder == cached_raw_proposal_folder_) {
    return;
  }
  has_cached_project_context_ = true;
  cached_raw_boards_dir_ = new_raw_boards;
  cached_raw_proposals_dir_ = new_raw_proposals;
  cached_raw_proposal_folder_ = new_raw_proposal_folder;

  const std::string new_boards =
      project ? project->ReviewBoardsDirectoryPath() : "";
  const std::string new_proposals =
      project ? project->ProposalsDirectoryPath() : "";
  const bool changed = (project_ != project) ||
                       (new_path != cached_project_path_) ||
                       (new_boards != cached_boards_dir_) ||
                       (new_proposals != cached_proposals_dir_);
  project_ = project;
  if (changed) {
    cached_project_path_ = new_path;
    cached_boards_dir_ = new_boards;
    cached_proposals_dir_ = new_proposals;
    needs_refresh_ = true;
    InvalidateDetailCaches();
  }
}

void AgentDeskView::SetRomContext(Rom* rom) {
  if (rom_ != rom) {
    rom_ = rom;
    hashed_rom_ptr_ = nullptr;
    cached_rom_sha256_.clear();
  }
}

void AgentDeskView::SetSearchQuery(std::string query) {
  search_query_ = std::move(query);
}

void AgentDeskView::SelectProposalId(const std::string& id) {
  if (selected_id_ == id) {
    return;
  }
  selected_id_ = id;
  selected_packet_path_.clear();
  for (const auto& entry : snapshot_.proposals) {
    if (entry.id == id) {
      selected_packet_path_ = entry.packet_path;
      break;
    }
  }
  plan_apply_status_.clear();
  plan_apply_is_error_ = false;
}

void AgentDeskView::LoadSnapshotForTest(core::PlanningOpsSnapshot snapshot) {
  snapshot_ = std::move(snapshot);
  loaded_once_ = true;
  needs_refresh_ = false;
  last_poll_at_ = std::chrono::steady_clock::now();
  InvalidateDetailCaches();
}

void AgentDeskView::InvalidateDetailCaches() {
  ++snapshot_revision_;
  landing_cache_path_.clear();
  cached_landing_.reset();
  landing_error_.clear();
  plan_update_cache_path_.clear();
  plan_update_cache_plan_sha_.clear();
  cached_plan_update_.reset();
  cached_plan_diff_.reset();
  plan_update_error_.clear();
}

uint64_t AgentDeskView::ComputeDirectorySignature() const {
  uint64_t seed = 0x517cc1b727220a95ULL;
  if (project_ && !project_->filepath.empty()) {
    HashFileMtime(project_->PlanningFilePath(), &seed);
    HashFileMtime(project_->PlanningQueueFilePath(), &seed);
    HashFileMtime(project_->PlanningLocksFilePath(), &seed);
    if (!project_->rom_metadata.editor_lock_file.empty()) {
      HashFileMtime(
          project_->GetAbsolutePath(project_->rom_metadata.editor_lock_file),
          &seed);
    }
    HashDirectoryMtimes(project_->ReviewBoardsDirectoryPath(), &seed);
    HashDirectoryMtimes(project_->ProposalsDirectoryPath(), &seed);
  } else {
    auto default_boards = DefaultReviewBoardsDirectory();
    if (default_boards.ok()) {
      HashDirectoryMtimes(*default_boards, &seed);
    }
  }
  return seed;
}

void AgentDeskView::RefreshNow() {
  last_poll_at_ = std::chrono::steady_clock::now();
  needs_refresh_ = false;
  loaded_once_ = true;
  InvalidateDetailCaches();

  if (project_ && !project_->filepath.empty()) {
    auto loaded = core::LoadPlanningOpsSnapshot(*project_);
    if (loaded.ok()) {
      snapshot_ = std::move(*loaded);
    } else {
      snapshot_ = core::PlanningOpsSnapshot{};
      snapshot_.load_warnings.push_back(std::string(loaded.status().message()));
    }
  } else {
    snapshot_ = core::PlanningOpsSnapshot{};
    auto default_boards = DefaultReviewBoardsDirectory();
    if (default_boards.ok()) {
      snapshot_.review_boards_dir = default_boards->string();
      auto rb_scan = core::ScanReviewBoardSummaries(*default_boards);
      snapshot_.review_boards = std::move(rb_scan.boards);
      auto unified = core::ScanUnifiedProposals(*default_boards, {});
      snapshot_.proposals = std::move(unified.proposals);
      for (auto& err : unified.errors) {
        snapshot_.load_warnings.push_back(std::move(err));
      }
    }
  }
  last_dir_signature_ = ComputeDirectorySignature();

  // Keep selection stable if the item still exists.
  if (!selected_id_.empty()) {
    auto it = std::find_if(
        snapshot_.proposals.begin(), snapshot_.proposals.end(),
        [&](const auto& entry) { return entry.id == selected_id_; });
    if (it == snapshot_.proposals.end()) {
      selected_id_.clear();
      selected_packet_path_.clear();
    } else {
      selected_packet_path_ = it->packet_path;
    }
  }
}

void AgentDeskView::EnsureFreshSnapshot() {
  if (needs_refresh_ || !loaded_once_) {
    RefreshNow();
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - last_poll_at_ < kAutoPollInterval) {
    return;
  }
  last_poll_at_ = now;
  const uint64_t signature = ComputeDirectorySignature();
  if (signature != last_dir_signature_) {
    RefreshNow();
  }
}

std::string AgentDeskView::CurrentRomSha256() {
  if (!rom_ || !rom_->is_loaded() || rom_->data() == nullptr ||
      rom_->size() == 0) {
    hashed_rom_ptr_ = nullptr;
    cached_rom_sha256_.clear();
    return {};
  }
  if (hashed_rom_ptr_ == rom_ && hashed_rom_filename_ == rom_->filename() &&
      hashed_rom_size_ == rom_->size() && hashed_rom_dirty_ == rom_->dirty() &&
      !cached_rom_sha256_.empty()) {
    return cached_rom_sha256_;
  }
  cached_rom_sha256_ = core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(rom_->data()), rom_->size()));
  hashed_rom_ptr_ = rom_;
  hashed_rom_filename_ = rom_->filename();
  hashed_rom_size_ = rom_->size();
  hashed_rom_dirty_ = rom_->dirty();
  return cached_rom_sha256_;
}

const core::ReviewBoardSummary* AgentDeskView::FindReviewBoardSummary(
    const std::string& id) const {
  for (const auto& board : snapshot_.review_boards) {
    if (board.id == id) {
      return &board;
    }
  }
  return nullptr;
}

void AgentDeskView::EnsureLandingRequestLoaded(
    const core::UnifiedProposalEntry& entry) {
  if (landing_cache_path_ == entry.packet_path &&
      (cached_landing_.has_value() || !landing_error_.empty())) {
    return;
  }
  landing_cache_path_ = entry.packet_path;
  cached_landing_.reset();
  landing_error_.clear();

  auto text_or = ReadTextFile(entry.packet_path);
  if (!text_or.ok()) {
    landing_error_ = std::string(text_or.status().message());
    return;
  }
  auto parsed = core::ParseLandingRequest(*text_or);
  if (!parsed.ok()) {
    landing_error_ = std::string(parsed.status().message());
    return;
  }
  cached_landing_ = std::move(*parsed);
}

void AgentDeskView::EnsurePlanUpdateLoaded(
    const core::UnifiedProposalEntry& entry) {
  if (plan_update_cache_path_ == entry.packet_path &&
      plan_update_cache_plan_sha_ == snapshot_.plan_sha256 &&
      (cached_plan_update_.has_value() || !plan_update_error_.empty())) {
    return;
  }
  plan_update_cache_path_ = entry.packet_path;
  plan_update_cache_plan_sha_ = snapshot_.plan_sha256;
  cached_plan_update_.reset();
  cached_plan_diff_.reset();
  plan_update_error_.clear();

  auto text_or = ReadTextFile(entry.packet_path);
  if (!text_or.ok()) {
    plan_update_error_ = std::string(text_or.status().message());
    return;
  }
  auto parsed = core::PlanAgentUpdate::Parse(*text_or);
  if (!parsed.ok()) {
    plan_update_error_ = std::string(parsed.status().message());
    return;
  }
  cached_plan_update_ = std::move(*parsed);
  if (snapshot_.has_plan) {
    auto diff_or =
        core::DiffPlanAgentUpdate(snapshot_.plan, *cached_plan_update_);
    if (diff_or.ok()) {
      cached_plan_diff_ = std::move(*diff_or);
    } else {
      plan_update_error_ = std::string(diff_or.status().message());
    }
  }
}

std::string AgentDeskView::BuildActivePlanSummary() const {
  if (!snapshot_.has_plan) {
    return {};
  }
  std::vector<std::string> parts;
  if (!snapshot_.plan.title.empty()) {
    parts.push_back(snapshot_.plan.title);
  }
  if (!snapshot_.plan.goal.title.empty()) {
    parts.push_back("Goal: " + snapshot_.plan.goal.title);
  }
  for (const auto& milestone : snapshot_.plan.milestones) {
    if (milestone.status == "active") {
      parts.push_back("Milestone: " + milestone.title);
      break;
    }
  }
  const auto open_decisions = snapshot_.plan.OpenDecisions();
  if (!open_decisions.empty()) {
    parts.push_back(
        absl::StrFormat("%zu open decisions", open_decisions.size()));
  }
  return absl::StrJoin(parts, " | ");
}

const AgentInboxCounts& AgentDeskView::CachedInboxCounts() {
  if (cached_inbox_counts_revision_ != snapshot_revision_) {
    cached_inbox_counts_ = CountAgentInboxEntries(snapshot_.proposals);
    cached_inbox_counts_revision_ = snapshot_revision_;
  }
  return cached_inbox_counts_;
}

const std::vector<int>& AgentDeskView::CachedFilteredEntries() {
  if (cached_filtered_revision_ != snapshot_revision_ ||
      cached_filter_mode_ != filter_ || cached_filter_query_ != search_query_) {
    cached_filtered_entries_ =
        FilterAgentInboxEntries(snapshot_.proposals, filter_, search_query_);
    cached_filtered_revision_ = snapshot_revision_;
    cached_filter_mode_ = filter_;
    cached_filter_query_ = search_query_;
  }
  return cached_filtered_entries_;
}

void AgentDeskView::DrawFilterBar(bool compact) {
  const AgentInboxCounts& counts = CachedInboxCounts();

  struct Chip {
    AgentInboxFilter id;
    const char* label;
    int count;
  };
  const Chip chips[] = {
      {AgentInboxFilter::kWaitingOnYou, compact ? "Waiting" : "Waiting on you",
       counts.waiting},
      {AgentInboxFilter::kReviewBoards, compact ? "Reviews" : "Review Boards",
       counts.review_boards},
      {AgentInboxFilter::kLiveProposals, compact ? "Live" : "Live Proposals",
       counts.live_proposals},
      {AgentInboxFilter::kLandingRequests,
       compact ? "Landing" : "Landing Requests", counts.landing_requests},
      {AgentInboxFilter::kPlanUpdates, compact ? "Plan" : "Plan Updates",
       counts.plan_updates},
      {AgentInboxFilter::kAll, "All", counts.total},
  };

  const float max_x =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  for (size_t i = 0; i < std::size(chips); ++i) {
    const auto& chip = chips[i];
    const std::string text = absl::StrFormat("%s (%d)", chip.label, chip.count);
    if (i > 0) {
      const float next_w = ImGui::CalcTextSize(text.c_str()).x +
                           ImGui::GetStyle().FramePadding.x * 2.0f;
      if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + next_w <
          max_x) {
        ImGui::SameLine();
      }
    }
    const bool active = filter_ == chip.id;
    std::optional<gui::StyleColorGuard> active_guard;
    if (active) {
      active_guard.emplace(ImGuiCol_Button,
                           ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    }
    if (ImGui::SmallButton(text.c_str())) {
      filter_ = chip.id;
    }
  }

  ImGui::SetNextItemWidth(compact ? -76.0f : -100.0f);
  ImGui::InputTextWithHint("##inbox_search",
                           ICON_MD_SEARCH " Filter by title, ID, target...",
                           &search_query_);
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_REFRESH " Refresh")) {
    RefreshNow();
  }
}

void AgentDeskView::DrawInboxList(const std::vector<int>& visible_indices,
                                  float height) {
  ImGui::BeginChild("##agent_inbox_list", ImVec2(0.0f, height),
                    ImGuiChildFlags_Borders);
  if (visible_indices.empty()) {
    ImGui::TextDisabled(
        snapshot_.proposals.empty()
            ? "Inbox is clear. Review boards, live proposals, landing "
              "requests, and plan updates appear here."
            : "No items match the current filter.");
    ImGui::EndChild();
    return;
  }

  for (int index : visible_indices) {
    const auto& entry = snapshot_.proposals[static_cast<size_t>(index)];
    gui::IdScope proposal_scope(index);
    const bool selected = (entry.id == selected_id_ &&
                           entry.packet_path == selected_packet_path_);
    const std::string row_label = entry.title.empty() ? entry.id : entry.title;
    if (ImGui::Selectable(
            "##row", selected, ImGuiSelectableFlags_AllowDoubleClick,
            ImVec2(0.0f, ImGui::GetTextLineHeightWithSpacing() * 2.1f))) {
      selected_id_ = entry.id;
      selected_packet_path_ = entry.packet_path;
      plan_apply_status_.clear();
      plan_apply_is_error_ = false;
      if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        if (entry.kind == core::UnifiedProposalKind::kReviewBoard &&
            callbacks_.on_open_review_board) {
          callbacks_.on_open_review_board(entry.id,
                                          snapshot_.review_boards_dir);
        } else if (entry.kind == core::UnifiedProposalKind::kActor &&
                   callbacks_.on_open_character) {
          auto status = callbacks_.on_open_character(entry.packet_path);
          if (!status.ok() && toast_manager_)
            toast_manager_->Show(std::string(status.message()),
                                 ToastType::kError);
        } else if (entry.kind == core::UnifiedProposalKind::kLiveOverworld &&
                   callbacks_.on_open_live_proposals) {
          const auto target = core::PlanTarget::Parse(entry.target);
          callbacks_.on_open_live_proposals(
              target.kind == "map" ? target.NumericId() : -1,
              entry.packet_path);
        }
      }
    }

    const ImVec2 rect_min = ImGui::GetItemRectMin();
    const ImVec2 rect_max = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(rect_min, rect_max, true);
    const std::string badge =
        absl::StrFormat("[%s]", KindBadgeLabel(entry.kind));
    const ImVec2 badge_pos(rect_min.x + 6.0f, rect_min.y + 3.0f);
    dl->AddText(badge_pos, ImGui::GetColorU32(KindBadgeColor(entry.kind)),
                badge.c_str());
    float title_x = badge_pos.x + ImGui::CalcTextSize(badge.c_str()).x + 6.0f;
    if (entry.waiting_on_user) {
      dl->AddText(ImVec2(title_x, badge_pos.y),
                  ImGui::GetColorU32(gui::GetWarningColor()), ICON_MD_UPDATE);
      title_x += ImGui::CalcTextSize(ICON_MD_UPDATE).x + 4.0f;
    }
    dl->AddText(ImVec2(title_x, badge_pos.y), ImGui::GetColorU32(ImGuiCol_Text),
                row_label.c_str());

    std::string meta = entry.status;
    if (!entry.target.empty()) {
      meta += "  " + entry.target;
    }
    if (!entry.author.empty()) {
      meta += "  @" + entry.author;
    }
    dl->AddText(ImVec2(rect_min.x + 6.0f,
                       rect_min.y + ImGui::GetTextLineHeight() + 5.0f),
                ImGui::GetColorU32(ImGuiCol_TextDisabled), meta.c_str());
    dl->PopClipRect();
  }
  ImGui::EndChild();
}

void AgentDeskView::DrawReviewBoardDetail(
    const core::UnifiedProposalEntry& entry, bool compact) {
  const auto* board = FindReviewBoardSummary(entry.id);
  DrawProposalTrustBanner(EvaluateProposalTrust(entry, board));
  const std::string priority = board ? board->priority : entry.priority;
  gui::ColoredTextF(PriorityColor(priority), "Priority: %s", priority.c_str());
  if (!entry.status.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("Status: %s", entry.status.c_str());
  }
  if (board && board->question_count > 0) {
    ImGui::SameLine();
    ImGui::TextDisabled("%d questions", board->question_count);
  }
  if (board && !board->ask.empty()) {
    ImGui::Spacing();
    ImGui::TextWrapped("%s", board->ask.c_str());
  } else if (!entry.summary.empty()) {
    ImGui::Spacing();
    ImGui::TextWrapped("%s", entry.summary.c_str());
  }
  if (!entry.target.empty()) {
    ImGui::TextDisabled("Target: %s", entry.target.c_str());
  }

  ImGui::Spacing();
  if (ImGui::Button(ICON_MD_RATE_REVIEW " Open Review Board")) {
    if (callbacks_.on_open_review_board) {
      callbacks_.on_open_review_board(entry.id, snapshot_.review_boards_dir);
    }
  }
  if (!compact && callbacks_.on_seed_runner) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_SMART_TOY " Ask Agent")) {
      std::string ctx =
          absl::StrFormat("Review board %s (%s)\n", entry.id, entry.title);
      if (board && !board->ask.empty()) {
        ctx += "Ask: " + board->ask + "\n";
      }
      if (!entry.target.empty()) {
        ctx += "Target: " + entry.target + "\n";
      }
      callbacks_.on_seed_runner(
          "Review: " + entry.title, ctx,
          absl::StrFormat("Summarize options and risks for review board '%s'.",
                          entry.title));
    }
  }
}

void AgentDeskView::DrawLiveProposalDetail(
    const core::UnifiedProposalEntry& entry, bool /*compact*/) {
  DrawProposalTrustBanner(EvaluateProposalTrust(entry));
  if (!entry.summary.empty()) {
    ImGui::TextWrapped("%s", entry.summary.c_str());
  }
  if (!entry.target.empty()) {
    ImGui::TextDisabled("Target: %s", entry.target.c_str());
  }
  if (!entry.packet_path.empty()) {
    ImGui::TextDisabled("%s", entry.packet_path.c_str());
  }
  ImGui::Spacing();
  const auto parsed = core::PlanTarget::Parse(entry.target);
  const int map_id = (parsed.kind == "map") ? parsed.NumericId() : -1;
  const std::string btn_label =
      map_id >= 0
          ? absl::StrFormat(ICON_MD_MAP " Open Live Proposals (0x%02X)", map_id)
          : std::string(ICON_MD_MAP " Open Live Proposals");
  if (ImGui::Button(btn_label.c_str())) {
    if (callbacks_.on_open_live_proposals) {
      callbacks_.on_open_live_proposals(map_id, entry.packet_path);
    }
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy Path")) {
    ImGui::SetClipboardText(entry.packet_path.c_str());
  }
}

void AgentDeskView::DrawLandingRequestDetail(
    const core::UnifiedProposalEntry& entry, bool /*compact*/) {
  EnsureLandingRequestLoaded(entry);
  if (!landing_error_.empty()) {
    gui::ColoredTextF(gui::GetErrorColor(), "Parse error: %s",
                      landing_error_.c_str());
    return;
  }
  if (!cached_landing_.has_value()) {
    return;
  }
  const auto& req = *cached_landing_;
  const std::string rom_sha = CurrentRomSha256();
  const LandingHashCheck check =
      CompareLandingBaseHash(req.base_sha256, rom_sha);
  DrawProposalTrustBanner(EvaluateProposalTrust(
      entry, nullptr, check, std::nullopt, req.changed.size()));

  switch (check) {
    case LandingHashCheck::kMatch:
      gui::ColoredText(ICON_MD_VERIFIED " Base ROM SHA-256 matches loaded ROM",
                       gui::GetSuccessColor());
      break;
    case LandingHashCheck::kMismatch:
      gui::ColoredText(ICON_MD_WARNING " Base ROM SHA-256 mismatch!",
                       gui::GetErrorColor());
      break;
    case LandingHashCheck::kNoRomLoaded:
      gui::ColoredText(ICON_MD_INFO " No ROM loaded to verify base SHA-256",
                       gui::GetDisabledColor());
      break;
    case LandingHashCheck::kMissingBaseHash:
      gui::ColoredText(ICON_MD_WARNING " Packet omits base_sha256",
                       gui::GetWarningColor());
      break;
  }

  ImGui::TextDisabled("Base SHA: %s  |  Loaded: %s",
                      ShortHash(req.base_sha256).c_str(),
                      rom_sha.empty() ? "-" : ShortHash(rom_sha).c_str());
  if (!req.queue_row.empty()) {
    ImGui::Text("Queue row: %s", req.queue_row.c_str());
  }
  if (!req.why.empty()) {
    ImGui::Spacing();
    ImGui::TextWrapped("Why: %s", req.why.c_str());
  }
  if (!req.changed.empty()) {
    ImGui::Spacing();
    ImGui::TextDisabled("Changed (%zu):", req.changed.size());
    for (const auto& item : req.changed) {
      ImGui::BulletText("%s", item.c_str());
    }
  }
  if (!req.rollback_hint.empty()) {
    ImGui::Spacing();
    ImGui::TextWrapped("Rollback: %s", req.rollback_hint.c_str());
  }

  ImGui::Spacing();
  ImGui::TextDisabled("Read-only inspection (never writes ROM directly).");
  if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy Packet Path")) {
    ImGui::SetClipboardText(entry.packet_path.c_str());
  }
  if (!req.candidate_rom.empty()) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy Candidate ROM")) {
      ImGui::SetClipboardText(req.candidate_rom.c_str());
    }
  }
}

void AgentDeskView::DrawPlanUpdateDetail(
    const core::UnifiedProposalEntry& entry, bool /*compact*/) {
  EnsurePlanUpdateLoaded(entry);
  if (!plan_update_error_.empty()) {
    gui::ColoredTextF(gui::GetErrorColor(), "%s", plan_update_error_.c_str());
  }
  if (cached_plan_update_.has_value()) {
    const auto& update = *cached_plan_update_;
    std::optional<bool> cas_match;
    if (!update.base_sha256.empty()) {
      cas_match =
          !snapshot_.plan_sha256.empty() &&
          absl::EqualsIgnoreCase(update.base_sha256, snapshot_.plan_sha256);
    }
    const size_t diff_count =
        cached_plan_diff_.has_value() ? cached_plan_diff_->changes.size() : 0u;
    DrawProposalTrustBanner(EvaluateProposalTrust(entry, nullptr, std::nullopt,
                                                  cas_match, diff_count));
    ImGui::TextDisabled("Agent: %s  |  Observed: %s", update.agent.c_str(),
                        update.observed_utc.c_str());
    if (!update.base_sha256.empty()) {
      const bool cas_matches =
          !snapshot_.plan_sha256.empty() &&
          absl::EqualsIgnoreCase(update.base_sha256, snapshot_.plan_sha256);
      gui::ColoredText(
          cas_matches ? ICON_MD_VERIFIED " Plan CAS hash matches"
                      : ICON_MD_WARNING " Plan CAS hash differs",
          cas_matches ? gui::GetSuccessColor() : gui::GetWarningColor());
    }
  }

  if (cached_plan_diff_.has_value()) {
    const auto& diff = *cached_plan_diff_;
    if (!diff.HasChanges()) {
      ImGui::TextDisabled("No observation changes relative to current plan.");
    } else {
      ImGui::TextDisabled("Previewed changes (%zu):", diff.changes.size());
      for (const auto& change : diff.changes) {
        if (change.kind == core::PlanAgentChangeKind::kUnchanged) {
          continue;
        }
        ImGui::BulletText("[%s] %s", core::PlanAgentChangeKindName(change.kind),
                          change.key.c_str());
      }
      if (diff.sources_changed) {
        ImGui::BulletText("[changed] sources metadata");
      }
    }
  } else if (!snapshot_.has_plan) {
    ImGui::TextDisabled(
        "Open a project with a linked [planning] file to preview and apply.");
  }

  ImGui::Spacing();
  const bool can_apply = snapshot_.has_plan && !snapshot_.plan_path.empty() &&
                         cached_plan_update_.has_value() &&
                         plan_update_error_.empty();
  {
    gui::DisabledScope disabled(!can_apply);
    if (ImGui::Button(ICON_MD_CHECK_CIRCLE " Apply Agent Observations")) {
      auto res =
          ApplyPlanAgentUpdatePacket(snapshot_.plan_path, entry.packet_path,
                                     /*dry_run=*/false);
      if (res.ok()) {
        plan_apply_is_error_ = false;
        plan_apply_status_ = res->written
                                 ? "Applied agent observations to plan."
                                 : "Plan already matched these observations.";
        if (toast_manager_) {
          toast_manager_->Show(plan_apply_status_, ToastType::kSuccess);
        }
        RefreshNow();
      } else {
        plan_apply_is_error_ = true;
        plan_apply_status_ = std::string(res.status().message());
        if (toast_manager_) {
          toast_manager_->Show(plan_apply_status_, ToastType::kError);
        }
      }
    }
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy Path")) {
    ImGui::SetClipboardText(entry.packet_path.c_str());
  }
  if (!plan_apply_status_.empty()) {
    gui::ColoredText(plan_apply_status_.c_str(), plan_apply_is_error_
                                                     ? gui::GetErrorColor()
                                                     : gui::GetSuccessColor());
  }
}

void AgentDeskView::DrawEntryDetail(const core::UnifiedProposalEntry& entry,
                                    bool compact) {
  gui::ColoredTextF(KindBadgeColor(entry.kind), "[%s]",
                    KindBadgeLabel(entry.kind));
  ImGui::SameLine();
  ImGui::TextWrapped(
      "%s", entry.title.empty() ? entry.id.c_str() : entry.title.c_str());
  if (!entry.author.empty() || !entry.created_at.empty()) {
    ImGui::TextDisabled("By %s  %s",
                        entry.author.empty() ? "-" : entry.author.c_str(),
                        entry.created_at.c_str());
  }
  ImGui::Separator();

  switch (entry.kind) {
    case core::UnifiedProposalKind::kReviewBoard:
      DrawReviewBoardDetail(entry, compact);
      break;
    case core::UnifiedProposalKind::kActor:
      DrawProposalTrustBanner(EvaluateProposalTrust(entry));
      ImGui::TextWrapped("Character proposal for %s", entry.target.c_str());
      if (callbacks_.on_open_character && ImGui::Button("Review character")) {
        const auto s = callbacks_.on_open_character(entry.packet_path);
        if (!s.ok() && toast_manager_)
          toast_manager_->Show(std::string(s.message()), ToastType::kError);
      }
      break;
    case core::UnifiedProposalKind::kLiveOverworld:
      DrawLiveProposalDetail(entry, compact);
      break;
    case core::UnifiedProposalKind::kLandingRequest:
      DrawLandingRequestDetail(entry, compact);
      break;
    case core::UnifiedProposalKind::kPlanAgentUpdate:
      DrawPlanUpdateDetail(entry, compact);
      break;
  }
}

void AgentDeskView::DrawOpsStatusStrip(bool compact) {
  ImGui::Separator();
  int open_queue = 0;
  int ready_queue = 0;
  for (const auto& item : snapshot_.queue_items) {
    if (item.normalized_status == "open" ||
        item.normalized_status == "in_progress") {
      ++open_queue;
    } else if (item.normalized_status == "ready") {
      ++ready_queue;
    }
  }
  int waiting_boards = 0;
  for (const auto& board : snapshot_.review_boards) {
    if (board.waiting_on_user) {
      ++waiting_boards;
    }
  }
  const int lock_count =
      static_cast<int>(snapshot_.locks.size()) +
      (snapshot_.editor_lock.has_value() && snapshot_.editor_lock->is_live ? 1
                                                                           : 0);
  const int backends = callbacks_.get_available_backend_count
                           ? callbacks_.get_available_backend_count()
                           : 0;

  if (lock_count > 0) {
    gui::ColoredTextF(gui::GetWarningColor(), ICON_MD_LOCK " %d locks",
                      lock_count);
  } else {
    ImGui::TextDisabled(ICON_MD_LOCK_OPEN " 0 locks");
  }
  ImGui::SameLine();
  ImGui::TextDisabled(
      "| %s %s | Queue %d open / %d ready | %d waiting | %d backends",
      AgentAutonomyModeIcon(autonomy_mode_),
      AgentAutonomyModeLabel(autonomy_mode_), open_queue, ready_queue,
      waiting_boards, backends);
  if (compact && callbacks_.on_open_full_desk) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW " Full Desk")) {
      callbacks_.on_open_full_desk();
    }
  }
}

void AgentDeskView::Draw() {
  EnsureFreshSnapshot();
  DrawFilterBar(/*compact=*/false);

  const std::vector<int>& visible = CachedFilteredEntries();
  if (selected_id_.empty() && !visible.empty()) {
    const auto& first = snapshot_.proposals[static_cast<size_t>(visible[0])];
    selected_id_ = first.id;
    selected_packet_path_ = first.packet_path;
  }

  const float footer_h = ImGui::GetFrameHeightWithSpacing() + 8.0f;
  const float body_h =
      std::max(140.0f, ImGui::GetContentRegionAvail().y - footer_h);

  if (ImGui::BeginTable(
          "##agent_desk_split", 2,
          ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV,
          ImVec2(0.0f, body_h))) {
    ImGui::TableSetupColumn("Inbox", ImGuiTableColumnFlags_WidthStretch, 0.44f);
    ImGui::TableSetupColumn("Inspector", ImGuiTableColumnFlags_WidthStretch,
                            0.56f);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    DrawInboxList(visible, body_h - 4.0f);

    ImGui::TableNextColumn();
    ImGui::BeginChild("##agent_desk_detail", ImVec2(0.0f, body_h - 4.0f),
                      ImGuiChildFlags_Borders);
    const core::UnifiedProposalEntry* selected = nullptr;
    for (int index : visible) {
      const auto& candidate = snapshot_.proposals[static_cast<size_t>(index)];
      if (candidate.id == selected_id_ &&
          candidate.packet_path == selected_packet_path_) {
        selected = &candidate;
        break;
      }
    }
    if (!selected && !visible.empty()) {
      selected = &snapshot_.proposals[static_cast<size_t>(visible[0])];
      selected_id_ = selected->id;
      selected_packet_path_ = selected->packet_path;
    }
    if (selected) {
      DrawEntryDetail(*selected, /*compact=*/false);
    } else {
      ImGui::TextDisabled("Select an item from the inbox to inspect.");
    }
    ImGui::EndChild();
    ImGui::EndTable();
  }

  DrawOpsStatusStrip(/*compact=*/false);
}

void AgentDeskView::DrawCompactInbox() {
  EnsureFreshSnapshot();
  DrawFilterBar(/*compact=*/true);

  const std::vector<int>& visible = CachedFilteredEntries();

  const float avail_y = ImGui::GetContentRegionAvail().y;
  const float list_h = std::clamp(avail_y * 0.44f, 140.0f, 260.0f);
  DrawInboxList(visible, list_h);

  const core::UnifiedProposalEntry* selected = nullptr;
  for (int index : visible) {
    const auto& candidate = snapshot_.proposals[static_cast<size_t>(index)];
    if (candidate.id == selected_id_ &&
        candidate.packet_path == selected_packet_path_) {
      selected = &candidate;
      break;
    }
  }
  if (!selected && !visible.empty()) {
    selected = &snapshot_.proposals[static_cast<size_t>(visible[0])];
    selected_id_ = selected->id;
    selected_packet_path_ = selected->packet_path;
  }

  if (selected) {
    ImGui::Separator();
    const float detail_h =
        std::max(100.0f, ImGui::GetContentRegionAvail().y -
                             ImGui::GetFrameHeightWithSpacing() * 1.4f);
    ImGui::BeginChild("##agent_compact_detail", ImVec2(0.0f, detail_h),
                      ImGuiChildFlags_Borders);
    DrawEntryDetail(*selected, /*compact=*/true);
    ImGui::EndChild();
  }

  DrawOpsStatusStrip(/*compact=*/true);
}

}  // namespace yaze::editor
