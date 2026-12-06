#ifndef YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_WORKSPACE_PANEL_H_
#define YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_WORKSPACE_PANEL_H_

#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"
#include "core/proposal_queue.h"
#include "core/proposal_workspace.h"

namespace yaze::editor {

class ProposalWorkspacePanel : public WindowContent {
 public:
  using ProjectPath = std::function<std::string()>;
  using SaveDraft = std::function<absl::Status()>;
  using EditTarget = std::function<void(const core::ProposalWorkspace&)>;
  using OpenProposal = std::function<absl::Status()>;
  // Pins the panel across editors only while a proposal draft is open.
  using SetPinned = std::function<void(bool)>;
  using ResolveQueueDir =
      std::function<std::filesystem::path(const core::ProposalWorkspace&)>;
  using OpenQueuedEntry =
      std::function<absl::Status(const core::ProposalQueueEntry&)>;
  using OpenInbox = std::function<absl::Status(const core::ProposalWorkspace&)>;
  using OnOpenCallback = std::function<void()>;
  using IsDungeonWorkbenchActive = std::function<bool()>;
  using SetDungeonWorkbenchMode =
      std::function<void(const core::ProposalWorkspace&, bool)>;
  using IsDungeonObjectSelectorOpen = std::function<bool()>;
  using ToggleDungeonObjectSelector = std::function<void()>;
  ProposalWorkspacePanel(ProjectPath path, SaveDraft save, EditTarget edit,
                         OpenProposal open,
                         std::function<bool()> characters = {},
                         SetPinned set_pinned = {},
                         ResolveQueueDir resolve_queue_dir = {},
                         OpenQueuedEntry open_queued = {},
                         OpenInbox open_inbox = {}, OnOpenCallback on_open = {},
                         IsDungeonWorkbenchActive is_dungeon_workbench = {},
                         SetDungeonWorkbenchMode set_dungeon_workbench = {},
                         IsDungeonObjectSelectorOpen is_objects_open = {},
                         ToggleDungeonObjectSelector toggle_objects = {})
      : project_path_(std::move(path)),
        save_(std::move(save)),
        edit_(std::move(edit)),
        open_(std::move(open)),
        characters_(std::move(characters)),
        set_pinned_(std::move(set_pinned)),
        resolve_queue_dir_(std::move(resolve_queue_dir)),
        open_queued_(std::move(open_queued)),
        open_inbox_(std::move(open_inbox)),
        on_open_(std::move(on_open)),
        is_dungeon_workbench_(std::move(is_dungeon_workbench)),
        set_dungeon_workbench_(std::move(set_dungeon_workbench)),
        is_objects_open_(std::move(is_objects_open)),
        toggle_objects_(std::move(toggle_objects)) {}
  std::string GetId() const override { return "proposal.workbench"; }
  std::string GetDisplayName() const override { return "Proposal"; }
  std::string GetIcon() const override { return ICON_MD_EDIT; }
  std::string GetEditorCategory() const override { return "Project"; }
  WindowScope GetScope() const override { return WindowScope::kGlobal; }
  WindowLifecycle GetWindowLifecycle() const override {
    return WindowLifecycle::CrossEditor;
  }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  float GetPreferredWidth() const override;
  float GetPreferredHeight() const override;
  void OnOpen() override;
  void Draw(bool* p_open) override;

  struct LiveReloadCallbacks {
    std::function<bool()> is_follow_enabled;
    std::function<void(bool)> set_follow_enabled;
    std::function<bool()> has_conflict;
    std::function<absl::Status()> reload_now;
    std::function<void()> keep_edits;
  };
  void SetLiveReloadCallbacks(LiveReloadCallbacks callbacks) {
    live_reload_ = std::move(callbacks);
  }

 private:
  void PollQueue(bool force = false);
  ProjectPath project_path_;
  SaveDraft save_;
  EditTarget edit_;
  OpenProposal open_;
  std::function<bool()> characters_;
  SetPinned set_pinned_;
  ResolveQueueDir resolve_queue_dir_;
  OpenQueuedEntry open_queued_;
  OpenInbox open_inbox_;
  OnOpenCallback on_open_;
  IsDungeonWorkbenchActive is_dungeon_workbench_;
  SetDungeonWorkbenchMode set_dungeon_workbench_;
  IsDungeonObjectSelectorOpen is_objects_open_;
  ToggleDungeonObjectSelector toggle_objects_;
  std::string loaded_project_;
  std::string error_;
  std::string result_;
  bool result_is_error_ = false;
  std::string note_error_;
  bool note_exported_ = false;
  bool not_a_proposal_ = false;
  core::ProposalWorkspace workspace_;
  // Mirrors note-draft.txt beside proposal.json; saved on every edit.
  std::string note_;
  std::filesystem::path queue_dir_;
  std::optional<std::filesystem::file_time_type> queue_stamp_;
  std::chrono::steady_clock::time_point next_queue_check_{};
  std::vector<core::ProposalQueueEntry> queue_rows_;
  LiveReloadCallbacks live_reload_;
};

}  // namespace yaze::editor
#endif  // YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_WORKSPACE_PANEL_H_
