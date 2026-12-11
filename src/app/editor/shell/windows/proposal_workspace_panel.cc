#include "app/editor/shell/windows/proposal_workspace_panel.h"

#include <algorithm>
#include <filesystem>
#include <system_error>

#include "app/gui/core/font_roles.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"

namespace yaze::editor {
namespace {

bool IsActiveQueueEntry(const core::ProposalQueueEntry& entry) {
  return entry.state == core::ProposalQueueState::kQueued ||
         entry.state == core::ProposalQueueState::kInReview ||
         entry.state == core::ProposalQueueState::kLater;
}

const char* QueueStateShort(core::ProposalQueueState state) {
  switch (state) {
    case core::ProposalQueueState::kQueued:
      return "New";
    case core::ProposalQueueState::kInReview:
      return "In review";
    case core::ProposalQueueState::kLater:
      return "Later";
    case core::ProposalQueueState::kApplied:
      return "Applied";
    case core::ProposalQueueState::kLanded:
      return "Landed";
    case core::ProposalQueueState::kDismissed:
      return "Dismissed";
  }
  return "";
}

void DrawWrappedStatusText(const std::string& text, bool is_error) {
  if (text.empty()) {
    return;
  }
  gui::StyleColorGuard color(
      ImGuiCol_Text, is_error ? gui::GetErrorColor() : gui::GetSuccessColor());
  ImGui::TextWrapped("%s", text.c_str());
}

}  // namespace

void ProposalWorkspacePanel::PollQueue(bool force) {
  if (!resolve_queue_dir_) {
    queue_dir_.clear();
    queue_rows_.clear();
    queue_stamp_.reset();
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (!force && now < next_queue_check_) {
    return;
  }
  next_queue_check_ = now + std::chrono::seconds(5);
  const auto resolved_dir = resolve_queue_dir_(workspace_);
  if (resolved_dir != queue_dir_) {
    queue_dir_ = resolved_dir;
    queue_stamp_.reset();
    queue_rows_.clear();
    force = true;
  }
  if (queue_dir_.empty()) {
    return;
  }
  std::error_code ec;
  const auto queue_file = core::ProposalQueueFile(queue_dir_);
  const auto stamp = std::filesystem::last_write_time(queue_file, ec);
  if (ec) {
    queue_rows_.clear();
    queue_stamp_.reset();
    return;
  }
  if (!force && queue_stamp_.has_value() && *queue_stamp_ == stamp) {
    return;
  }
  queue_stamp_ = stamp;
  auto loaded = core::LoadProposalQueue(queue_dir_);
  if (!loaded.ok()) {
    queue_rows_.clear();
    return;
  }
  queue_rows_.clear();
  for (auto& row : *loaded) {
    if (IsActiveQueueEntry(row)) {
      queue_rows_.push_back(std::move(row));
    }
  }
  std::stable_sort(
      queue_rows_.begin(), queue_rows_.end(),
      [](const auto& a, const auto& b) { return a.updated_at > b.updated_at; });
}

void ProposalWorkspacePanel::OnOpen() {
  if (on_open_) {
    on_open_();
  }
}

float ProposalWorkspacePanel::GetPreferredWidth() const {
  return gui::ScaledPx(360.0f);
}

float ProposalWorkspacePanel::GetPreferredHeight() const {
  return gui::ScaledPx(480.0f);
}

void ProposalWorkspacePanel::Draw(bool* p_open) {
  (void)p_open;
  if (characters_ && characters_() &&
      !ImGui::CollapsingHeader("Other proposal projects"))
    return;
  const auto project = project_path_();
  if (project.empty()) {
    if (ImGui::Button("Open proposal...")) {
      const auto opened = open_();
      result_ = opened.ok() ? "" : std::string(opened.message());
      result_is_error_ = !opened.ok();
      if (opened.ok())
        loaded_project_.clear();
    }
    ImGui::SetItemTooltip("Open a proposal.json packet from disk");
    ImGui::TextWrapped("Open an editable proposal project to begin.");
    DrawWrappedStatusText(result_, result_is_error_);
    return;
  }
  if (project != loaded_project_) {
    loaded_project_ = project;
    result_.clear();
    result_is_error_ = false;
    note_error_.clear();
    note_.clear();
    note_exported_ = false;
    workspace_ = core::ProposalWorkspace{};
    queue_dir_.clear();
    queue_stamp_.reset();
    queue_rows_.clear();
    const auto root =
        std::filesystem::path(project).parent_path().parent_path();
    std::error_code fs_error;
    not_a_proposal_ =
        !std::filesystem::is_regular_file(root / "proposal.json", fs_error);
    if (not_a_proposal_) {
      error_.clear();
    } else {
      auto workspace = core::LoadProposalWorkspace(root);
      if (!workspace.ok()) {
        error_ = std::string(workspace.status().message());
      } else if (workspace->project_file !=
                 std::filesystem::weakly_canonical(project, fs_error)) {
        error_ = "The open project is not this proposal's draft.";
      } else {
        workspace_ = *workspace;
        error_.clear();
        auto draft = core::ReadProposalNoteDraft(workspace_);
        if (draft.ok())
          note_ = *draft;
        else
          note_error_ = std::string(draft.status().message());
      }
    }
    if (set_pinned_)
      set_pinned_(!not_a_proposal_ && error_.empty());
    PollQueue(/*force=*/true);
  }
  if (not_a_proposal_) {
    if (ImGui::Button("Open proposal...")) {
      const auto opened = open_();
      result_ = opened.ok() ? "" : std::string(opened.message());
      result_is_error_ = !opened.ok();
      if (opened.ok())
        loaded_project_.clear();
    }
    ImGui::TextWrapped(
        "This project is not a proposal draft. Use Open proposal... to pick "
        "a proposal.json packet.");
    DrawWrappedStatusText(result_, result_is_error_);
    return;
  }
  if (!error_.empty()) {
    DrawWrappedStatusText(error_, /*is_error=*/true);
    if (ImGui::Button("Reload proposal"))
      loaded_project_.clear();
    return;
  }

  PollQueue();

  const ImGuiStyle& style = ImGui::GetStyle();
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const auto button_width = [&](const char* label) {
    return ImGui::CalcTextSize(label).x + style.FramePadding.x * 2.0f;
  };
  const auto same_line_if_fits = [&](float next_width) {
    if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + next_width <=
        row_right) {
      ImGui::SameLine();
    }
  };

  {
    gui::TextRoleScope heading_role(gui::TextRole::kSubheading);
    ImGui::TextWrapped("%s", workspace_.proposal_id.c_str());
  }
  {
    gui::TextRoleScope caption_role(gui::TextRole::kCaption);
    gui::TextMuted("%s %03X", workspace_.domain == "dungeon" ? "Room" : "Map",
                   workspace_.target);
  }
  if (gui::PrimaryButton("Edit target"))
    edit_(workspace_);
  ImGui::SetItemTooltip("Focus the target %s canvas for this proposal",
                        workspace_.domain == "dungeon" ? "room" : "map");
  same_line_if_fits(button_width("Save draft"));
  if (ImGui::Button("Save draft")) {
    const auto status = save_();
    result_ = status.ok() ? "Draft saved." : std::string(status.message());
    result_is_error_ = !status.ok();
  }
  ImGui::SetItemTooltip("Save your changes into the isolated proposal draft");
  if (open_inbox_ && !queue_dir_.empty()) {
    const float inbox_btn_w = ImGui::GetFrameHeight();
    same_line_if_fits(inbox_btn_w);
    if (gui::SmallIconButton(ICON_MD_INBOX "##workbench-inbox")) {
      const auto opened = open_inbox_(workspace_);
      if (!opened.ok()) {
        result_ = std::string(opened.message());
        result_is_error_ = true;
      }
    }
    ImGui::SetItemTooltip("Open the Proposals Inbox");
  }
  if (workspace_.domain == "dungeon" && set_dungeon_workbench_) {
    const bool full_workbench =
        is_dungeon_workbench_ ? is_dungeon_workbench_() : false;
    ImGui::Spacing();
    ImGui::AlignTextToFramePadding();
    {
      gui::TextRoleScope caption_role(gui::TextRole::kCaption);
      gui::TextMutedUnformatted("Layout");
    }
    const char* mode_label =
        full_workbench ? "Lightweight Frame" : "Full Workbench";
    same_line_if_fits(button_width(mode_label));
    if (ImGui::Button(mode_label)) {
      set_dungeon_workbench_(workspace_, !full_workbench);
    }
    ImGui::SetItemTooltip(
        "%s",
        full_workbench
            ? "Switch to lightweight modular room canvas and object selector"
            : "Switch to the full integrated Dungeon Workbench");
    if (!full_workbench && toggle_objects_) {
      const bool objects_open = is_objects_open_ ? is_objects_open_() : false;
      same_line_if_fits(button_width("Objects"));
      if (gui::ToggleButton("Objects", objects_open)) {
        toggle_objects_();
      }
      ImGui::SetItemTooltip("%s", objects_open
                                      ? "Hide Object Selector"
                                      : "Show and focus Object Selector");
    }
  }
  if (live_reload_.is_follow_enabled && live_reload_.set_follow_enabled) {
    bool follow = live_reload_.is_follow_enabled();
    if (ImGui::Checkbox("Follow Agent Updates", &follow)) {
      live_reload_.set_follow_enabled(follow);
    }
    ImGui::SetItemTooltip(
        "Automatically reload the open proposal when an agent writes updates "
        "on disk");
  }
  if (live_reload_.has_conflict && live_reload_.has_conflict()) {
    ImGui::Spacing();
    {
      gui::StyleColorGuard warning_color(ImGuiCol_Text, gui::GetWarningColor());
      ImGui::TextWrapped(
          "New agent revision on disk — reload or keep local edits:");
    }
    bool drew_reload = false;
    if (live_reload_.reload_now) {
      if (ImGui::Button("Reload##ProposalDiskReload")) {
        const auto reload_status = live_reload_.reload_now();
        result_ = reload_status.ok() ? "Updated by agent."
                                     : std::string(reload_status.message());
        result_is_error_ = !reload_status.ok();
      }
      ImGui::SetItemTooltip(
          "Reload the proposal revision written by the agent");
      drew_reload = true;
    }
    if (live_reload_.keep_edits) {
      if (drew_reload) {
        same_line_if_fits(button_width("Keep My Edits"));
      }
      if (ImGui::Button("Keep My Edits##ProposalKeepEdits")) {
        live_reload_.keep_edits();
        result_ = "Kept local edits.";
        result_is_error_ = false;
      }
      ImGui::SetItemTooltip(
          "Keep your local unsaved changes and dismiss the agent update "
          "prompt");
    }
  }
  if (workspace_.unbound_references > 0) {
    ImGui::TextWrapped(
        "%d reference images still need native graphics binding.",
        workspace_.unbound_references);
  }
  if (!workspace_.context_note.empty()) {
    ImGui::TextUnformatted("Review focus");
    ImGui::TextWrapped("%s", workspace_.context_note.c_str());
  }
  ImGui::Separator();
  ImGui::TextUnformatted("Your feedback");
  ImGui::SameLine();
  if (!note_error_.empty()) {
    gui::StatusBadge("Save error", gui::ButtonType::Error, ICON_MD_ERROR);
  } else if (note_exported_) {
    gui::StatusBadge("Exported", gui::ButtonType::Success,
                     ICON_MD_CHECK_CIRCLE);
  } else if (!note_.empty()) {
    gui::StatusBadge("Saved draft", gui::ButtonType::Info, ICON_MD_SAVE);
  } else {
    gui::StatusBadge("Empty", gui::ButtonType::Default, ICON_MD_NOTES);
  }
  ImGui::InputTextMultiline(
      "##proposal_feedback_note", &note_,
      ImVec2(-FLT_MIN, ImGui::GetTextLineHeightWithSpacing() * 5.5f));
  if (ImGui::IsItemEdited()) {
    note_exported_ = false;
    const auto stored = core::WriteProposalNoteDraft(workspace_, note_);
    note_error_ =
        stored.ok() ? "" : "Note not saved: " + std::string(stored.message());
  }
  DrawWrappedStatusText(note_error_, /*is_error=*/true);
  if (gui::PrimaryButton("Save and export feedback")) {
    const auto saved = save_();
    if (!saved.ok()) {
      result_ = std::string(saved.message());
      result_is_error_ = true;
    } else {
      const auto exported = core::ExportProposalFeedback(workspace_, note_);
      result_ = exported.ok()
                    ? "Feedback saved: " + exported->filename().string()
                    : std::string(exported.status().message());
      result_is_error_ = !exported.ok();
      note_exported_ = exported.ok();
    }
  }
  ImGui::SetItemTooltip(
      "Save the proposal draft project and export this note to feedback.json "
      "for the agent");
  DrawWrappedStatusText(result_, result_is_error_);

  ImGui::Spacing();
  if (ImGui::CollapsingHeader("Other proposals")) {
    if (open_inbox_ && !queue_dir_.empty()) {
      if (ImGui::Button("Proposals Inbox")) {
        const auto opened = open_inbox_(workspace_);
        if (!opened.ok()) {
          result_ = std::string(opened.message());
          result_is_error_ = true;
        }
      }
      ImGui::SetItemTooltip("Switch to the main Proposals Inbox view");
      same_line_if_fits(button_width("Open proposal..."));
    }
    if (ImGui::Button("Open proposal...")) {
      const auto opened = open_();
      result_ = opened.ok() ? "" : std::string(opened.message());
      result_is_error_ = !opened.ok();
      if (opened.ok())
        loaded_project_.clear();
    }
    ImGui::SetItemTooltip("Open another proposal.json packet from disk");
    if (queue_rows_.empty()) {
      gui::TextRoleScope caption_role(gui::TextRole::kCaption);
      gui::TextMutedUnformatted("No other active proposals in queue.");
    } else if (open_queued_) {
      std::optional<core::ProposalQueueEntry> pending_open;
      const float padding_y =
          style.WindowPadding.y * 2.0f + gui::ScaledPx(2.0f);
      const float list_height =
          std::min(ImGui::GetTextLineHeightWithSpacing() * 6.5f,
                   ImGui::GetTextLineHeightWithSpacing() *
                           static_cast<float>(queue_rows_.size()) +
                       padding_y);
      if (ImGui::BeginChild("##other-proposals", ImVec2(0, list_height),
                            ImGuiChildFlags_Borders)) {
        for (const auto& entry : queue_rows_) {
          const bool current = entry.id == workspace_.proposal_id;
          gui::IdScope kind_id(entry.kind.c_str());
          gui::IdScope entry_id(entry.id.c_str());
          std::string label = entry.title.empty() ? entry.id : entry.title;
          if (!entry.target.empty()) {
            label += "  [" + entry.target + "]";
          }
          if (current) {
            label += " (Active)";
          } else {
            label += std::string(" · ") + QueueStateShort(entry.state);
          }
          if (ImGui::Selectable(label.c_str(), current) && !current) {
            pending_open = entry;
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetItemTooltip("%s", label.c_str());
          }
        }
      }
      ImGui::EndChild();
      if (pending_open) {
        const auto status = open_queued_(*pending_open);
        if (status.ok()) {
          loaded_project_.clear();
          result_.clear();
          result_is_error_ = false;
        } else {
          result_ = std::string(status.message());
          result_is_error_ = true;
        }
      }
    }
  }

  if (ImGui::TreeNode("Baseline and draft")) {
    {
      gui::TextRoleScope caption_role(gui::TextRole::kCaption);
      gui::TextMutedUnformatted("Original SHA:");
      ImGui::SameLine();
      gui::TextRoleScope mono_role(gui::TextRole::kMono);
      ImGui::TextWrapped("%s", workspace_.baseline_rom_sha256.c_str());
    }
    {
      gui::TextRoleScope caption_role(gui::TextRole::kCaption);
      gui::TextMutedUnformatted("Your edits:");
      ImGui::SameLine();
      gui::TextRoleScope mono_role(gui::TextRole::kMono);
      ImGui::TextWrapped("%s", workspace_.project_file.string().c_str());
    }
    {
      gui::TextRoleScope caption_role(gui::TextRole::kCaption);
      gui::TextMutedWrapped(
          "Edits stay in this draft. Applying them to another project is a "
          "separate review.");
    }
    ImGui::TreePop();
  }
}

}  // namespace yaze::editor
