#include "app/editor/editor_manager.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <limits>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "app/editor/agent/agent_ui_controller.h"
#include "app/editor/agent/review_board.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/layout/layout_manager.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/shell/windows/pencil_review_panel.h"
#include "app/editor/shell/windows/proposal_document.h"
#include "app/editor/shell/windows/proposal_inbox_panel.h"
#include "imgui/imgui_internal.h"
#include "nlohmann/json.hpp"

#ifndef __EMSCRIPTEN__
#include "app/net/network_factory.h"
#endif

#include "app/application.h"
#include "app/editor/shell/windows/proposal_workspace_panel.h"
#include "app/editor/sprite/actor_review.h"
#include "app/editor/sprite/sprite_editor.h"
#include "core/native_save_receipt.h"
#include "core/project.h"
#include "core/proposal_queue.h"
#include "core/proposal_workspace.h"
#include "core/source_artifact_publisher.h"
#include "util/file_util.h"
#include "util/macro.h"

namespace yaze::editor {
namespace {
// The planning board speaks plain HTTP on localhost. Every failure to reach it
// is reported as kUnavailable so the inbox falls back to the local queue; a
// board that answers with an error keeps its own message.
core::ReviewHttpTransport MakePlanningBoardTransport() {
#ifdef __EMSCRIPTEN__
  return {};
#else
  return [](std::string_view method, const std::string& url,
            const std::string& body) -> absl::StatusOr<std::string> {
    auto client = net::CreateHttpClient();
    if (!client)
      return absl::UnavailableError("No HTTP client is available.");
    const bool post = method == "POST";
    client->SetTimeout(post ? 10 : 2);
    auto response =
        post ? client->Post(url, body, {{"Content-Type", "application/json"}})
             : client->Get(url);
    if (!response.ok())
      return absl::UnavailableError(response.status().message());
    if (!response->IsSuccess()) {
      const auto doc = nlohmann::json::parse(response->body, nullptr, false);
      std::string message =
          doc.is_object() && doc.contains("error") && doc["error"].is_string()
              ? doc["error"].get<std::string>()
              : absl::StrFormat("The planning board answered HTTP %d.",
                                response->status_code);
      return absl::FailedPreconditionError(message);
    }
    return std::move(response->body);
  };
#endif
}

AppConfig ProposalStartup(const core::ProposalWorkspace& proposal) {
  AppConfig config;
  config.startup_editor =
      proposal.domain == "dungeon" ? "Dungeon" : "Overworld";
  config.jump_to_room = proposal.domain == "dungeon" ? proposal.target : -1;
  config.jump_to_map = proposal.domain == "overworld" ? proposal.target : -1;
  // LoadProposalWorkspace already normalized regular entrance IDs and spawn
  // points to the unified slot (7 + regular ID), which is what
  // DungeonEditorV2::SetGraphicsPreviewEntrance and --graphics_entrance take.
  config.graphics_entrance = proposal.graphics_entrance_slot;
  config.welcome_mode = StartupVisibility::kHide;
  config.dashboard_mode = StartupVisibility::kHide;
  config.sidebar_mode = StartupVisibility::kHide;
  config.follow_agent_rom_updates = true;
  config.open_panels = {"proposal.workbench"};
  return config;
}

std::optional<core::ProposalWorkspace> LoadActiveProposalWorkspace(
    const EditorManager& manager) {
  const auto* project = manager.GetCurrentProject();
  if (!project || !core::IsProposalDraftProject(project->filepath)) {
    return std::nullopt;
  }
  const auto root =
      std::filesystem::path(project->filepath).parent_path().parent_path();
  auto loaded = core::LoadProposalWorkspace(root);
  if (!loaded.ok()) {
    return std::nullopt;
  }
  return *loaded;
}

absl::Status SetDungeonProposalLayoutMode(
    EditorManager& manager, const core::ProposalWorkspace& proposal,
    bool full_workbench) {
  if (proposal.domain != "dungeon") {
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(manager.EnsureEditorAssetsLoaded(EditorType::kDungeon));
  manager.SwitchToEditor(EditorType::kDungeon, /*force_visible=*/true,
                         /*from_dialog=*/true);
  auto* editors = manager.GetCurrentEditorSet();
  auto* dungeon_editor =
      editors ? editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)
              : nullptr;
  if (!dungeon_editor) {
    return absl::FailedPreconditionError("Dungeon editor is unavailable");
  }
  if (proposal.target < 0 ||
      proposal.target >= dungeon_editor->TotalRoomCount()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Proposal room target 0x%03X is out of range", proposal.target));
  }

  auto& windows = manager.window_manager();
  const size_t sid = manager.GetCurrentSessionId();
  const std::string room_panel_id =
      absl::StrFormat("dungeon.room_%d", proposal.target);

  if (proposal.graphics_entrance_slot >= 0) {
    dungeon_editor->SetGraphicsPreviewEntrance(proposal.graphics_entrance_slot);
  }
  dungeon_editor->SelectWorkspaceRoom(proposal.target);

  if (full_workbench) {
    dungeon_editor->SetWorkbenchWorkflowMode(true, /*show_toast=*/false);
    if (!windows.IsWindowPinned(sid, DungeonEditorV2::kObjectSelectorId)) {
      windows.CloseWindow(sid, DungeonEditorV2::kObjectSelectorId);
    }
    if (!windows.IsWindowPinned(sid, room_panel_id)) {
      windows.CloseWindow(sid, room_panel_id);
    }
  } else {
    for (const auto& descriptor :
         windows.GetWindowsInCategory(sid, "Dungeon")) {
      if (absl::StartsWith(descriptor.card_id, "dungeon.room_") &&
          descriptor.card_id != room_panel_id &&
          windows.IsWindowOpen(sid, descriptor.card_id)) {
        windows.CloseWindow(sid, descriptor.card_id);
      }
    }
    dungeon_editor->OpenModularRoomWorkspace(proposal.target,
                                             /*lightweight=*/true,
                                             /*open_selector=*/false);
  }

  manager.DockProposalWorkbench(sid, /*open_window=*/true);
  return absl::OkStatus();
}

void ApplyDungeonProposalLayoutOrNotify(EditorManager& manager,
                                        const core::ProposalWorkspace& proposal,
                                        bool full_workbench,
                                        ToastManager& toast_manager) {
  const absl::Status status =
      SetDungeonProposalLayoutMode(manager, proposal, full_workbench);
  if (!status.ok()) {
    toast_manager.Show(std::string(status.message()), ToastType::kError, 5.0f);
  }
}
absl::StatusOr<std::string> ReadDocument(const std::filesystem::path& path,
                                         std::uintmax_t limit) {
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec || !std::filesystem::is_regular_file(path, ec))
    return absl::NotFoundError("Document is unavailable: " + path.string());
  if (size > limit)
    return absl::ResourceExhaustedError("Document is too large: " +
                                        path.string());
  std::ifstream in(path, std::ios::binary);
  std::string bytes(static_cast<size_t>(size), '\0');
  if (!in.read(bytes.data(), bytes.size()) || in.peek() != EOF)
    return absl::DataLossError("Could not read document: " + path.string());
  return bytes;
}

}  // namespace

bool IsProposalDocumentPath(const std::filesystem::path& path) {
  const auto ext = absl::AsciiStrToLower(path.extension().string());
  return ext == ".yazeproposal" || ext == ".json";
}

absl::StatusOr<ProposalDocument> ResolveProposalDocument(
    const std::filesystem::path& path, const project::YazeProject* current) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (absl::AsciiStrToLower(path.extension().string()) == ".json") {
    if (current) {
      ASSIGN_OR_RETURN(auto rows, core::LoadProposalQueue(
                                      core::ProposalQueueDirectory(*current)));
      for (const auto& row : rows) {
        fs::path source = row.packet_path;
        if (row.kind == "workbench")
          source /= "proposal.json";
        if (fs::equivalent(source, path, ec) && !ec) {
          RETURN_IF_ERROR(core::VerifyProposalQueueEntry(row));
          return ProposalDocument{current->filepath, row};
        }
      }
    }
    return absl::InvalidArgumentError(
        "This JSON is not a queued proposal in the active project. Open its "
        ".yazeproposal link.");
  }
  ASSIGN_OR_RETURN(auto bytes, ReadDocument(path, 65536));
  if (path.parent_path().filename() == "proposals" &&
      path.parent_path().parent_path().filename() ==
          "com.scawful.yaze.qualified" &&
      path.stem().string() != core::ComputeSourceArtifactSha256(bytes)) {
    return absl::FailedPreconditionError(
        "This dashboard link changed on disk. Reopen it from the ROM Library.");
  }
  const auto doc = nlohmann::json::parse(bytes, nullptr, false);
  if (!doc.is_object() || !doc.contains("schema") ||
      doc["schema"] != "yaze.proposal-link.v1")
    return absl::InvalidArgumentError("Invalid Yaze proposal link.");
  for (const auto key : {"project", "id", "kind", "sha256"}) {
    if (!doc.contains(key) || !doc[key].is_string() ||
        doc[key].get_ref<const std::string&>().empty() ||
        doc[key].get_ref<const std::string&>().find('\0') != std::string::npos)
      return absl::InvalidArgumentError("Invalid proposal link field: " +
                                        std::string(key));
  }
  if (!doc.contains("revision") || !doc["revision"].is_number_integer() ||
      doc["revision"] < 1 || doc["revision"] > std::numeric_limits<int>::max())
    return absl::InvalidArgumentError("Invalid proposal link revision.");
  const fs::path owner = doc["project"].get<std::string>();
  if (!owner.is_absolute() || owner.extension() != ".yaze" ||
      !fs::is_regular_file(owner, ec))
    return absl::InvalidArgumentError(
        "The proposal link needs an existing absolute .yaze project "
        "descriptor.");
  const auto bundle = project::YazeProject::ResolveBundleRoot(owner.string());
  if (!bundle.empty() &&
      !fs::equivalent(owner, fs::path(bundle) / "project.yaze", ec))
    return absl::InvalidArgumentError(
        "The proposal link must name its bundle’s project.yaze.");
  project::YazeProject descriptor;
  if (!current || !fs::equivalent(owner, current->filepath, ec)) {
    ASSIGN_OR_RETURN(auto config, ReadDocument(owner, 8 * 1024 * 1024));
    RETURN_IF_ERROR(
        descriptor.LoadDescriptorFromString(config, owner.string()));
    current = &descriptor;
  }
  ASSIGN_OR_RETURN(auto rows, core::LoadProposalQueue(
                                  core::ProposalQueueDirectory(*current)));
  const auto& kind = doc["kind"].get_ref<const std::string&>();
  const auto& id = doc["id"].get_ref<const std::string&>();
  const auto& sha256 = doc["sha256"].get_ref<const std::string&>();
  const int revision = doc["revision"].get<int>();
  for (const auto& row : rows) {
    if (row.kind != kind || row.id != id)
      continue;
    if (row.revision != revision || row.revision_sha256 != sha256)
      return absl::FailedPreconditionError(
          "This proposal link refers to an older or different revision.");
    RETURN_IF_ERROR(core::VerifyProposalQueueEntry(row));
    return ProposalDocument{current->filepath, row};
  }
  return absl::NotFoundError("This proposal is not in its project queue.");
}

absl::Status EditorManager::ReviewCharacterPacket(std::string_view bytes) {
  ASSIGN_OR_RETURN(auto actor, core::ParseActorProposal(bytes));
  RETURN_IF_ERROR(EnsureEditorAssetsLoaded(EditorType::kSprite));
  auto* set = GetCurrentEditorSet();
  auto* sprites = set ? set->GetSpriteEditor() : nullptr;
  if (!sprites)
    return absl::FailedPreconditionError("Open the character's ROM session");
  const auto* selected = sprites->actor_review().Selected();
  const bool reoffer = selected && selected->offered.id == actor.id;
  RETURN_IF_ERROR(sprites->actor_review().Offer(std::move(actor)));
  if (!reoffer)
    RETURN_IF_ERROR(sprites->actor_review().ShowScene(*this));
  window_manager_.OpenWindow("proposal.workbench");
  return absl::OkStatus();
}
EditorManager::ProposalQueueOwner EditorManager::ResolveProposalQueueOwner(
    const core::ProposalWorkspace& workspace) const {
  namespace fs = std::filesystem;
  const auto queue_for_project = [&](const std::string& project_file)
      -> std::optional<ProposalQueueOwner> {
    if (project_file.empty()) {
      return std::nullopt;
    }
    // The Workbench already validated this draft when it opened. It cannot
    // own the inbox, so polling for inbox changes need not rehash its baseline.
    if (SessionCoordinator::PathsReferToSameBackingFile(
            project_file, workspace.project_file.string()) ||
        core::IsProposalDraftProject(project_file)) {
      return std::nullopt;
    }
    std::error_code ec;
    if (!fs::is_regular_file(project_file, ec)) {
      return std::nullopt;
    }
    fs::path queue_dir;
    bool found_session = false;
    if (session_coordinator_) {
      const size_t count = session_coordinator_->GetTotalSessionCount();
      for (size_t i = 0; i < count; ++i) {
        const auto* sess =
            static_cast<const RomSession*>(session_coordinator_->GetSession(i));
        if (!sess) {
          continue;
        }
        const project::YazeProject* proj =
            IsCurrentProjectContextOwnedBySession(sess->session_id())
                ? &current_project_
                : (sess->project_context.has_value() ? &*sess->project_context
                                                     : nullptr);
        if (proj && proj->project_opened() &&
            SessionCoordinator::PathsReferToSameBackingFile(project_file,
                                                            proj->filepath)) {
          queue_dir = core::ProposalQueueDirectory(*proj);
          found_session = true;
          break;
        }
      }
    }
    if (!found_session) {
      auto bytes = ReadDocument(project_file, 8 * 1024 * 1024);
      if (!bytes.ok()) {
        return std::nullopt;
      }
      project::YazeProject descriptor;
      if (!descriptor.LoadDescriptorFromString(*bytes, project_file).ok()) {
        return std::nullopt;
      }
      queue_dir = core::ProposalQueueDirectory(descriptor);
    }
    if (queue_dir.empty() ||
        !fs::is_regular_file(core::ProposalQueueFile(queue_dir), ec)) {
      return std::nullopt;
    }
    return ProposalQueueOwner{project_file, queue_dir};
  };

  const auto contains_proposal_id = [&](const fs::path& queue_dir) {
    if (workspace.proposal_id.empty()) {
      return false;
    }
    auto rows = core::LoadProposalQueue(queue_dir);
    if (!rows.ok()) {
      return false;
    }
    return std::any_of(rows->begin(), rows->end(), [&](const auto& row) {
      return row.id == workspace.proposal_id;
    });
  };

  std::vector<std::string> candidates;
  if (!proposal_queue_origin_project_.empty()) {
    candidates.push_back(proposal_queue_origin_project_);
  }
  if (!workspace.original_project.empty()) {
    fs::path orig = workspace.original_project;
    if (orig.extension() != ".yaze") {
      orig /= "project.yaze";
    }
    candidates.push_back(orig.string());
  }
  if (session_coordinator_) {
    const size_t count = session_coordinator_->GetTotalSessionCount();
    for (size_t i = 0; i < count; ++i) {
      const auto* sess =
          static_cast<const RomSession*>(session_coordinator_->GetSession(i));
      if (!sess) {
        continue;
      }
      const project::YazeProject* proj =
          IsCurrentProjectContextOwnedBySession(sess->session_id())
              ? &current_project_
              : (sess->project_context.has_value() ? &*sess->project_context
                                                   : nullptr);
      if (proj && proj->project_opened()) {
        candidates.push_back(proj->filepath);
      }
    }
  }
  for (const auto& recent :
       project::RecentFilesManager::GetInstance().GetRecentFiles()) {
    fs::path path(recent);
    if (path.extension() == ".yazeproj") {
      path /= "project.yaze";
    }
    if (path.extension() == ".yaze") {
      candidates.push_back(path.string());
    }
  }

  std::optional<ProposalQueueOwner> fallback;
  for (const auto& candidate : candidates) {
    auto owner = queue_for_project(candidate);
    if (!owner.has_value()) {
      continue;
    }
    if (contains_proposal_id(owner->queue_dir)) {
      return *owner;
    }
    if (!fallback.has_value()) {
      fallback = std::move(*owner);
    }
  }
  return fallback.value_or(ProposalQueueOwner{});
}

absl::Status EditorManager::OpenProposalInboxForWorkspace(
    const core::ProposalWorkspace& workspace) {
  const auto owner = ResolveProposalQueueOwner(workspace);
  if (owner.project_filepath.empty()) {
    return absl::NotFoundError(
        "Original project with a proposals queue could not be found.");
  }
  CaptureActiveProjectEditingState();
  if (HasAnySessionPendingUnsavedWork() || HasPendingUnsavedSessionAction()) {
    return absl::FailedPreconditionError(
        "Save or close pending edits before opening Proposals Inbox");
  }
  RETURN_IF_ERROR(OpenRomOrProjectInternal(owner.project_filepath, false,
                                           LoadOptionsPrompt::kNoPrompt));
  OpenProposalInbox();
  return absl::OkStatus();
}

absl::Status EditorManager::OpenQueuedProposalFromWorkbench(
    const core::ProposalWorkspace& workspace,
    const core::ProposalQueueEntry& entry) {
  if (entry.kind == "workbench") {
    return OpenProposalDraft(entry.packet_path);
  }
  const auto owner = ResolveProposalQueueOwner(workspace);
  if (owner.project_filepath.empty()) {
    return absl::NotFoundError(
        "Original project with a proposals queue could not be found.");
  }
  CaptureActiveProjectEditingState();
  if (HasAnySessionPendingUnsavedWork() || HasPendingUnsavedSessionAction()) {
    return absl::FailedPreconditionError(
        "Save or close pending edits before switching proposals");
  }
  RETURN_IF_ERROR(OpenRomOrProjectInternal(owner.project_filepath, false,
                                           LoadOptionsPrompt::kNoPrompt));
  RETURN_IF_ERROR(OpenQueuedProposal(entry));
  if (!owner.queue_dir.empty() &&
      (entry.state == core::ProposalQueueState::kQueued ||
       entry.state == core::ProposalQueueState::kLater)) {
    core::SetProposalQueueState(owner.queue_dir, entry.kind, entry.id,
                                core::ProposalQueueState::kInReview,
                                entry.revision_sha256)
        .IgnoreError();
  }
  return absl::OkStatus();
}

absl::Status EditorManager::OpenProposalDraft(
    const std::filesystem::path& root,
    core::ProposalWorkspace* opened_workspace) {
  CaptureActiveProjectEditingState();
  if (HasAnySessionPendingUnsavedWork() || HasPendingUnsavedSessionAction()) {
    const absl::Status status = absl::FailedPreconditionError(
        "Save or close pending edits before opening a proposal project");
    toast_manager_.Show(std::string(status.message()), ToastType::kError, 5.0f);
    return status;
  }
  const size_t outgoing_session = GetCurrentSessionId();
  if (current_project_.project_opened() &&
      IsCurrentProjectContextOwnedBySession(outgoing_session) &&
      !core::IsProposalDraftProject(current_project_.filepath)) {
    proposal_queue_origin_project_ = current_project_.filepath;
  }
  auto draft = core::LoadProposalWorkspace(root);
  if (!draft.ok()) {
    toast_manager_.Show(std::string(draft.status().message()),
                        ToastType::kError, 5.0f);
    return draft.status();
  }
  if (proposal_queue_origin_project_.empty() &&
      !draft->original_project.empty()) {
    std::filesystem::path candidate = draft->original_project;
    if (candidate.extension() != ".yaze") {
      candidate /= "project.yaze";
    }
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec)) {
      proposal_queue_origin_project_ = candidate.string();
    }
  }
  const auto open_status =
      OpenRomOrProjectInternal(draft->project_file.string(), false);
  if (!open_status.ok()) {
    toast_manager_.Show(std::string(open_status.message()), ToastType::kError,
                        6.0f);
    return open_status;
  }
  // Hide the full-screen Inbox dock tab on the outgoing project session so the
  // opened room/map draft and floating workbench take focus cleanly.
  window_manager_.CloseWindow(outgoing_session, "proposal.inbox");
  window_manager_.CloseWindow(GetCurrentSessionId(), "proposal.inbox");
  ProcessStartupActions(ProposalStartup(*draft));
  if (draft->domain == "dungeon") {
    const absl::Status layout_status =
        SetDungeonProposalLayoutMode(*this, *draft, /*full_workbench=*/false);
    if (!layout_status.ok()) {
      toast_manager_.Show(std::string(layout_status.message()),
                          ToastType::kError, 5.0f);
      return layout_status;
    }
  }
  if (opened_workspace != nullptr) {
    *opened_workspace = std::move(*draft);
  }
  return absl::OkStatus();
}

absl::Status EditorManager::OpenQueuedProposal(
    const core::ProposalQueueEntry& entry) {
  if (entry.kind == "workbench")
    return OpenProposalDraft(entry.packet_path);
  if (entry.kind == "private_rom")
    return OpenPrivateRomDiffForReview(entry);
  AgentReviewActionChip chip;
  chip.command = "proposal.load";
  chip.proposal_path = entry.packet_path;
  RETURN_IF_ERROR(ExecuteAgentShowcaseAction(chip));
  if (entry.kind == "overworld") {
    auto* world = static_cast<OverworldEditor*>(
        GetCurrentEditorSet()->GetExistingEditor(EditorType::kOverworld));
    const auto* packet = world ? world->live_proposals().Selected() : nullptr;
    if (packet && packet->id == entry.id) {
      reviewed_overworld_packet_ = ReviewedOverworldPacket{
          GetCurrentSessionId(), current_project_.filepath,
          entry.revision_sha256, packet->packet_sha256};
    }
  }
  return absl::OkStatus();
}

bool EditorManager::CanApplyQueuedProposal(
    const core::ProposalQueueEntry& entry) {
  if (core::InspectProposalQueueEntryHealth(entry).missing_packet)
    return false;
  if (entry.kind != "overworld" || !reviewed_overworld_packet_ ||
      reviewed_overworld_packet_->session != GetCurrentSessionId() ||
      reviewed_overworld_packet_->project != current_project_.filepath ||
      reviewed_overworld_packet_->queue_revision != entry.revision_sha256)
    return false;
  auto* set = GetCurrentEditorSet();
  auto* world = set ? static_cast<OverworldEditor*>(
                          set->GetExistingEditor(EditorType::kOverworld))
                    : nullptr;
  const auto* packet = world ? world->live_proposals().Selected() : nullptr;
  if (!packet || packet->id != entry.id ||
      packet->packet_sha256 != reviewed_overworld_packet_->packet_sha256)
    return false;
  if (packet->groups.size() == 1 &&
      packet->groups.front().decision == LiveProposalDecision::kPending)
    return true;
  // Grouped proposals are accepted individually in the Overworld editor.
  return std::all_of(packet->groups.begin(), packet->groups.end(),
                     [](const LiveProposalGroup& group) {
                       return group.decision ==
                                  LiveProposalDecision::kAccepted &&
                              !group.undone;
                     });
}

absl::Status EditorManager::ApplyQueuedProposal(
    const core::ProposalQueueEntry& entry) {
  if (!CanApplyQueuedProposal(entry))
    return absl::FailedPreconditionError(
        "Open this revision to review its changes first.");
  auto* world = static_cast<OverworldEditor*>(
      GetCurrentEditorSet()->GetExistingEditor(EditorType::kOverworld));
  const auto& packet = *world->live_proposals().Selected();
  if (core::ComputeSourceArtifactSha256(util::LoadFile(entry.packet_path)) !=
      packet.packet_sha256)
    return absl::FailedPreconditionError(
        "The reviewed packet changed. Open its current revision first.");
  ASSIGN_OR_RETURN(auto classification,
                   world->ClassifyLiveProposalCells(packet));
  if (classification.conflicts)
    return absl::FailedPreconditionError(
        "Review the conflicting cells in Overworld before applying.");
  if (packet.decision == LiveProposalDecision::kAccepted) {
    if (classification.ready)
      return absl::FailedPreconditionError(
          "Some accepted cells have changed. Review them in Overworld.");
    return absl::OkStatus();
  }
  return world->AcceptLiveProposal(entry.id).status();
}

void EditorManager::OpenProposalInbox() {
  if (!proposal_inbox_ || !current_project_.project_opened() ||
      !IsCurrentProjectContextOwnedBySession(GetCurrentSessionId()))
    return;
  proposal_inbox_->Poll(&current_project_, true);
  const auto session = GetCurrentSessionId();
  const auto category = window_manager_.GetActiveCategory();
  if (category.empty() ||
      category == WorkspaceWindowManager::kDashboardCategory)
    window_manager_.SetActiveCategory("Project");
  std::optional<ImGuiID> dock;
  if (layout_manager_ && ImGui::GetCurrentContext()) {
    const auto host = layout_manager_->GetMainDockspaceId();
    if (const auto* center = ImGui::DockBuilderGetCentralNode(host))
      dock = center->ID;
    else if (ImGui::DockBuilderGetNode(host))
      dock = host;
  }
  proposal_inbox_->SetWaitingForDock(!dock.has_value());
  window_manager_.OpenProjectViewWindow(session, "proposal.inbox", dock,
                                        /*focus=*/true, /*cascade_slot=*/0);
}

void EditorManager::PollProposalInbox() {
  if (!proposal_inbox_)
    return;
  const bool active =
      current_project_.project_opened() &&
      IsCurrentProjectContextOwnedBySession(GetCurrentSessionId());
  proposal_inbox_->Poll(active ? &current_project_ : nullptr);
  // Cold document opens may precede the first frame that builds the dock host.
  if (active && proposal_inbox_->waiting_for_dock() && layout_manager_ &&
      ImGui::GetCurrentContext() &&
      ImGui::DockBuilderGetCentralNode(layout_manager_->GetMainDockspaceId())) {
    OpenProposalInbox();
  }
  status_bar_.SetProposalInboxCount(active ? proposal_inbox_->pending_count()
                                           : -1);
}

void EditorManager::InitializeProposalWorkspace() {
  auto inbox = std::make_unique<ProposalInboxPanel>(ProposalInboxPanel::Actions{
      .open = [this](const auto& entry) { return OpenQueuedProposal(entry); },
      .diff =
          [this](const auto& entry) {
            return OpenPrivateRomDiffForReview(entry);
          },
      .can_apply =
          [this](const auto& entry) { return CanApplyQueuedProposal(entry); },
      .apply = [this](const auto& entry) { return ApplyQueuedProposal(entry); },
      .baseline = [this]() -> std::string {
        const auto* rom = GetCurrentRom();
        return rom && rom->is_loaded() ? rom->filename() : "";
      },
      .active_rom_sha256 = [this]() -> std::string {
        const auto* session = session_coordinator_
                                  ? session_coordinator_->GetActiveRomSession()
                                  : nullptr;
        if (!session || !session->rom.is_loaded()) {
          return "";
        }
        if (!session->rom.dirty() && session->rom_baseline &&
            !session->rom_baseline->backing_sha256.empty()) {
          return session->rom_baseline->backing_sha256;
        }
        return core::ComputeSourceArtifactSha256(
            std::string_view(reinterpret_cast<const char*>(session->rom.data()),
                             session->rom.size()));
      },
      .board_http = MakePlanningBoardTransport(),
      .review_cells =
          [this](const auto& entry) -> ProposalInboxPanel::CellReview {
        auto* set = GetCurrentEditorSet();
        auto* world = set ? static_cast<OverworldEditor*>(
                                set->GetExistingEditor(EditorType::kOverworld))
                          : nullptr;
        const auto* packet =
            world ? world->live_proposals().Selected() : nullptr;
        if (!packet || !reviewed_overworld_packet_ ||
            reviewed_overworld_packet_->session != GetCurrentSessionId() ||
            reviewed_overworld_packet_->project != current_project_.filepath ||
            reviewed_overworld_packet_->queue_revision !=
                entry.revision_sha256 ||
            packet->id != entry.id ||
            packet->packet_sha256 != reviewed_overworld_packet_->packet_sha256)
          return {true,
                  "Open this revision to compare it with your current map."};
        auto cells = world->ClassifyLiveProposalCells(*packet);
        if (!cells.ok())
          return {true, std::string(cells.status().message())};
        auto message = absl::StrFormat(
            "%d ready · %d already match · %d conflicts", cells->ready,
            cells->already_applied, cells->conflicts);
        if (!cells->conflict_cells.empty()) {
          const auto& c = cells->conflict_cells.front();
          return {
              true,
              message + absl::StrFormat(
                            ". Map $%02X (%d,%d) has $%03X, expected $%03X. "
                            "Your edits are preserved. Review this group in "
                            "Overworld.",
                            c.map_id, c.x, c.y, c.found, c.expected)};
        }
        if (packet->decision == LiveProposalDecision::kAccepted && cells->ready)
          return {true, message + ". Review the changed cells in Overworld."};
        if (packet->groups.size() > 1 &&
            packet->decision != LiveProposalDecision::kAccepted)
          return {true, message + ". Review each group in Overworld."};
        return {false, message};
      },
      .draw_ipad = pencil::MakeInbox(*this),
  });
  proposal_inbox_ = inbox.get();
  window_manager_.RegisterWindowContent(std::move(inbox));
  status_bar_.SetProposalInboxAction(
      {[this] { OpenProposalInbox(); }, "Open proposal inbox"});
  if (auto* agent = GetAgentUiController())
    agent->SetCharacterProposalCallback([this](const std::string& path) {
      return ReviewCharacterPacket(util::LoadFile(path));
    });
  auto proposal_panel = std::make_unique<ProposalWorkspacePanel>(
      [this]() { return current_project_.filepath; },
      [this]() { return SaveProposalDraft(); },
      [this](const core::ProposalWorkspace& proposal) {
        ProcessStartupActions(ProposalStartup(proposal));
        if (proposal.domain == "dungeon") {
          ApplyDungeonProposalLayoutOrNotify(*this, proposal,
                                             /*full_workbench=*/false,
                                             toast_manager_);
        }
      },
      [this]() -> absl::Status {
        const auto selected = util::FileDialogWrapper::ShowOpenFileDialog(
            util::FileDialogOptions{{{"Proposal packet", "json"}}});
        if (selected.empty())
          return absl::CancelledError("Open cancelled");
        const auto bytes = util::LoadFile(selected);
        const auto packet = nlohmann::json::parse(bytes, nullptr, false);
        if (packet.is_object() &&
            packet.value("schema", std::string{}) == core::kActorProposalSchema)
          return ReviewCharacterPacket(bytes);
        if (std::filesystem::path(selected).filename() != "proposal.json")
          return absl::InvalidArgumentError("Select the proposal.json packet");
        return OpenProposalDraft(std::filesystem::path(selected).parent_path());
      },
      [this]() {
        auto* set = GetCurrentEditorSet();
        auto* sprite = set ? static_cast<SpriteEditor*>(
                                 set->GetExistingEditor(EditorType::kSprite))
                           : nullptr;
        return sprite && sprite->actor_review().Draw(*sprite, *this);
      },
      [this](bool pinned) {
        window_manager_.SetWindowPinned(GetCurrentSessionId(),
                                        "proposal.workbench", pinned);
      },
      [this](const core::ProposalWorkspace& workspace) {
        return ResolveProposalQueueOwner(workspace).queue_dir;
      },
      [this](const core::ProposalQueueEntry& entry) {
        if (entry.kind == "workbench") {
          return OpenProposalDraft(entry.packet_path);
        }
        const auto root = std::filesystem::path(current_project_.filepath)
                              .parent_path()
                              .parent_path();
        auto ws = core::LoadProposalWorkspace(root);
        return ws.ok() ? OpenQueuedProposalFromWorkbench(*ws, entry)
                       : OpenQueuedProposal(entry);
      },
      [this](const core::ProposalWorkspace& workspace) {
        return OpenProposalInboxForWorkspace(workspace);
      },
      [this]() {
        if (const auto proposal = LoadActiveProposalWorkspace(*this);
            proposal && proposal->domain == "dungeon") {
          ApplyDungeonProposalLayoutOrNotify(*this, *proposal,
                                             /*full_workbench=*/false,
                                             toast_manager_);
        }
      },
      [this]() {
        auto* editors = GetCurrentEditorSet();
        auto* dungeon =
            editors
                ? editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)
                : nullptr;
        return dungeon ? dungeon->IsWorkbenchWorkflowEnabled()
                       : window_manager_.IsWindowOpen(GetCurrentSessionId(),
                                                      "dungeon.workbench");
      },
      [this](const core::ProposalWorkspace& workspace, bool full_workbench) {
        const size_t sid = GetCurrentSessionId();
        const std::string room_panel_id =
            absl::StrFormat("dungeon.room_%d", workspace.target);
        const bool needs_room_registration =
            !full_workbench &&
            window_manager_.GetWindowDescriptor(sid, room_panel_id) == nullptr;
        if (needs_room_registration && ImGui::GetCurrentContext() != nullptr &&
            ImGui::GetCurrentContext()->WithinFrameScope) {
          QueueDeferredAction([this, workspace, full_workbench]() {
            ApplyDungeonProposalLayoutOrNotify(*this, workspace, full_workbench,
                                               toast_manager_);
          });
          return;
        }
        ApplyDungeonProposalLayoutOrNotify(*this, workspace, full_workbench,
                                           toast_manager_);
      },
      [this]() {
        return window_manager_.IsWindowOpen(GetCurrentSessionId(),
                                            DungeonEditorV2::kObjectSelectorId);
      },
      [this]() {
        const size_t sid = GetCurrentSessionId();
        if (window_manager_.IsWindowOpen(sid,
                                         DungeonEditorV2::kObjectSelectorId)) {
          window_manager_.CloseWindow(sid, DungeonEditorV2::kObjectSelectorId);
          return;
        }
        if (window_manager_.OpenWindow(sid,
                                       DungeonEditorV2::kObjectSelectorId) &&
            ImGui::GetCurrentContext() != nullptr) {
          const std::string title = window_manager_.GetWorkspaceWindowName(
              sid, DungeonEditorV2::kObjectSelectorId);
          if (!title.empty()) {
            ImGui::SetWindowFocus(title.c_str());
          }
        }
      });
  proposal_panel->SetLiveReloadCallbacks(
      {.is_follow_enabled =
           [this]() { return auto_reload_clean_on_external_change(); },
       .set_follow_enabled =
           [this](bool enabled) {
             SetAutoReloadCleanOnExternalChange(enabled);
           },
       .has_conflict =
           [this]() { return external_rom_dirty_conflict_pending(); },
       .reload_now = [this]() -> absl::Status {
         if (HasUnsavedWorkForExternalReload()) {
           RequestDiscardExternalRomReload();
           return absl::CancelledError(
               "Confirm discarding unsaved edits to reload from disk");
         }
         return ReloadExternalRomNow();
       },
       .keep_edits = [this]() { KeepExternalRomEdits(); }});
  window_manager_.RegisterWindowContent(std::move(proposal_panel));
}

void EditorManager::DockProposalWorkbench(size_t session_id, bool open_window) {
  if (open_window &&
      !window_manager_.OpenWindow(session_id, "proposal.workbench")) {
    return;
  }
  window_manager_.SetWindowPinned(session_id, "proposal.workbench", true);

  ImGuiID pin_node = 0;
  if (layout_manager_ != nullptr && ImGui::GetCurrentContext() != nullptr &&
      ImGui::DockBuilderGetNode(LayoutManager::OuterDockspaceId()) != nullptr) {
    pin_node = layout_manager_->EnsurePinNode();
    if (pin_node != 0) {
      const std::string window_name = window_manager_.GetWorkspaceWindowName(
          session_id, "proposal.workbench");
      if (!window_name.empty()) {
        ImGui::DockBuilderDockWindow(window_name.c_str(), pin_node);
      }
    }
  }

  if (window_manager_.IsWindowPoppedOut(session_id, "proposal.workbench") ||
      pin_node != 0) {
    window_manager_.DockWindowToMain(session_id, "proposal.workbench",
                                     pin_node);
  }
}

void EditorManager::EnforceProposalDungeonStartupLayout(
    size_t session_id, int target_room, const std::vector<int>& rooms,
    int graphics_entrance) {
  if (GetCurrentSessionId() != session_id ||
      !window_manager_.IsWindowOpen(session_id, "proposal.workbench")) {
    return;
  }
  auto* editors = GetCurrentEditorSet();
  auto* dungeon =
      editors ? editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)
              : nullptr;
  if (dungeon) {
    if (graphics_entrance >= 0) {
      dungeon->SetGraphicsPreviewEntrance(graphics_entrance);
    }
    if (!rooms.empty()) {
      dungeon->OpenModularRoomWorkspaces(rooms, /*lightweight=*/true,
                                         /*open_selector=*/false);
    } else if (target_room >= 0) {
      const std::string target_panel_id =
          absl::StrFormat("dungeon.room_%d", target_room);
      for (const auto& descriptor :
           window_manager_.GetWindowsInCategory(session_id, "Dungeon")) {
        if (absl::StartsWith(descriptor.card_id, "dungeon.room_") &&
            descriptor.card_id != target_panel_id &&
            window_manager_.IsWindowOpen(session_id, descriptor.card_id)) {
          window_manager_.CloseWindow(session_id, descriptor.card_id);
        }
      }
      dungeon->OpenModularRoomWorkspace(target_room, /*lightweight=*/true,
                                        /*open_selector=*/false);
    }
  }
  DockProposalWorkbench(session_id, /*open_window=*/false);
}

void EditorManager::OpenProposalWorkbench() {
  const auto session_id = GetCurrentSessionId();
  const bool is_draft = core::IsProposalDraftProject(current_project_.filepath);
  if (!window_manager_.OpenWindow(session_id, "proposal.workbench"))
    return;
  // Pin across editors and keep docked beside the active canvas for a
  // proposal draft; on any other project the panel offers Open proposal...
  // in the Project category.
  window_manager_.SetWindowPinned(session_id, "proposal.workbench", is_draft);
  if (is_draft) {
    DockProposalWorkbench(session_id, /*open_window=*/false);
    layout_coordinator_.QueueDeferredAction([this, session_id]() {
      if (GetCurrentSessionId() == session_id &&
          window_manager_.IsWindowOpen(session_id, "proposal.workbench")) {
        DockProposalWorkbench(session_id, /*open_window=*/false);
      }
    });
    if (const auto proposal = LoadActiveProposalWorkspace(*this);
        proposal && proposal->domain == "dungeon") {
      ApplyDungeonProposalLayoutOrNotify(*this, *proposal,
                                         /*full_workbench=*/false,
                                         toast_manager_);
    }
  }
}

absl::Status EditorManager::SaveProposalDraft() {
  return SaveProposalDraftImpl(/*export_feedback=*/false);
}

absl::Status EditorManager::SaveProposalDraftImpl(bool export_feedback) {
#if defined(__EMSCRIPTEN__) || !defined(YAZE_WITH_JSON)
  return absl::UnimplementedError(
      "Proposal draft receipts require a native JSON-enabled editor");
#else
  CaptureActiveProjectEditingState();
  ASSIGN_OR_RETURN(auto workspace,
                   core::LoadProposalWorkspace(
                       std::filesystem::path(current_project_.filepath)
                           .parent_path()
                           .parent_path()));
  RETURN_IF_ERROR(
      core::ValidateProposalProjectBindings(current_project_, workspace));
  auto* rom = GetCurrentRom();
  if (!rom || !rom->is_loaded() || rom->filename().empty())
    return absl::FailedPreconditionError("No active proposal ROM session");
  std::error_code error;
  const auto editing_rom =
      std::filesystem::weakly_canonical(rom->filename(), error);
  if (error || editing_rom != workspace.rom_file)
    return absl::FailedPreconditionError(
        "The active ROM is not this proposal's isolated draft");
  const auto session = GetCurrentSessionId();
  if (rom_lifecycle_.HasPendingRomSave() || HasPendingUnsavedSessionAction())
    return absl::FailedPreconditionError(
        "Finish the pending save before saving proposal feedback");
  // Explicit Project Save creates this owner's receipt even for a clean clone.
  // Normal session Save also flushes ROM work for projects without source sheets.
  RETURN_IF_ERROR(SaveProject());
  RETURN_IF_ERROR(SaveCurrentSessionImpl(/*allow_dialogs=*/false));
  if (GetCurrentSessionId() != session || GetCurrentRom() != rom ||
      current_project_.filepath != workspace.project_file.string() ||
      rom_lifecycle_.HasPendingRomSave() ||
      SessionHasPendingUnsavedWork(GetCurrentSessionIndex()))
    return absl::FailedPreconditionError(
        "Proposal save did not complete in its owning session");
  RETURN_IF_ERROR(
      core::ValidateProposalProjectBindings(current_project_, workspace));
  const auto identity = core::ReadVerifiedCommittedNativeSaveIdentity(
      editing_rom.string(), workspace.project_file.string(),
      editing_rom.string());
  if (!identity.ok())
    return identity.status();
  if (export_feedback) {
    const auto feedback = core::ExportProposalFeedback(workspace, "");
    if (!feedback.ok())
      return absl::InternalError("Draft saved, but feedback export failed: " +
                                 std::string(feedback.status().message()));
  }
  return absl::OkStatus();
#endif
}
}  // namespace yaze::editor
