#include "app/editor/editor_manager.h"

#include <filesystem>
#include "app/editor/agent/agent_ui_controller.h"
#include "nlohmann/json.hpp"

#include "app/application.h"
#include "app/editor/shell/windows/proposal_workspace_panel.h"
#include "app/editor/sprite/actor_review.h"
#include "app/editor/sprite/sprite_editor.h"
#include "core/native_save_receipt.h"
#include "core/proposal_workspace.h"
#include "util/file_util.h"
#include "util/macro.h"

namespace yaze::editor {
namespace {
AppConfig ProposalStartup(const core::ProposalWorkspace& proposal) {
  AppConfig config;
  config.startup_editor =
      proposal.domain == "dungeon" ? "Dungeon" : "Overworld";
  config.jump_to_room = proposal.domain == "dungeon" ? proposal.target : -1;
  config.jump_to_map = proposal.domain == "overworld" ? proposal.target : -1;
  config.graphics_entrance = proposal.graphics_entrance_slot;
  config.open_panels = {"proposal.workbench"};
  return config;
}
}  // namespace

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
void EditorManager::InitializeProposalWorkspace() {
  if (auto* agent = GetAgentUiController())
    agent->SetCharacterProposalCallback([this](const std::string& path) {
      return ReviewCharacterPacket(util::LoadFile(path));
    });
  window_manager_.RegisterWindowContent(
      std::make_unique<ProposalWorkspacePanel>(
          [this]() { return current_project_.filepath; },
          [this]() { return SaveProposalDraft(); },
          [this](const core::ProposalWorkspace& proposal) {
            ProcessStartupActions(ProposalStartup(proposal));
          },
          [this]() -> absl::Status {
            const auto selected = util::FileDialogWrapper::ShowOpenFileDialog(
                util::FileDialogOptions{{{"Proposal packet", "json"}}});
            if (selected.empty())
              return absl::CancelledError("Open cancelled");
            const auto bytes = util::LoadFile(selected);
            const auto packet = nlohmann::json::parse(bytes, nullptr, false);
            if (packet.is_object() && packet.value("schema", std::string{}) ==
                                          core::kActorProposalSchema)
              return ReviewCharacterPacket(bytes);
            if (HasAnySessionPendingUnsavedWork() ||
                HasPendingUnsavedSessionAction())
              return absl::FailedPreconditionError(
                  "Save or close pending edits before opening a proposal "
                  "project");
            if (std::filesystem::path(selected).filename() != "proposal.json")
              return absl::InvalidArgumentError(
                  "Select the proposal.json packet");
            ASSIGN_OR_RETURN(
                auto proposal,
                core::LoadProposalWorkspace(
                    std::filesystem::path(selected).parent_path()));
            RETURN_IF_ERROR(OpenRomOrProjectInternal(
                proposal.project_file.string(), false));
            ProcessStartupActions(ProposalStartup(proposal));
            return absl::OkStatus();
          },
          [this]() {
            auto* set = GetCurrentEditorSet();
            auto* sprite =
                set ? static_cast<SpriteEditor*>(
                          set->GetExistingEditor(EditorType::kSprite))
                    : nullptr;
            return sprite && sprite->actor_review().Draw(*sprite, *this);
          },
          [this](bool pinned) {
            window_manager_.SetWindowPinned(GetCurrentSessionId(),
                                            "proposal.workbench", pinned);
          }));
}

void EditorManager::OpenProposalWorkbench() {
  const auto session_id = GetCurrentSessionId();
  if (!window_manager_.OpenWindow(session_id, "proposal.workbench"))
    return;
  // Pin across editors only for a proposal draft; on any other project the
  // panel just offers Open proposal... in the Project category.
  window_manager_.SetWindowPinned(
      session_id, "proposal.workbench",
      core::IsProposalDraftProject(current_project_.filepath));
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
