#include "app/editor/overworld/panels/live_proposals_panel.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/live_proposal.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"

namespace yaze::editor {
namespace {

const char* DecisionLabel(LiveProposalDecision decision) {
  switch (decision) {
    case LiveProposalDecision::kAccepted:
      return "accepted";
    case LiveProposalDecision::kRejected:
      return "rejected";
    case LiveProposalDecision::kPending:
      break;
  }
  return "pending";
}

}  // namespace

LiveProposalsPanel::~LiveProposalsPanel() {
  ReleaseImages();
}

void LiveProposalsPanel::ReleaseImages() {
  for (auto& bitmap : images_) {
    if (bitmap)
      gfx::Arena::Get().RetireBitmap(*bitmap);
  }
  images_.clear();
  images_for_.clear();
  enlarged_ = -1;
}

void LiveProposalsPanel::DrawAttachments(const LiveProposal& proposal) {
  const std::string key = proposal.id + "@" + proposal.packet_sha256;
  if (key != images_for_) {
    ReleaseImages();
    images_for_ = key;
    for (const auto& attachment : proposal.attachments) {
      auto bitmap = std::make_unique<gfx::Bitmap>();
      if (attachment.rgba) {
        bitmap->Create(attachment.width, attachment.height, 32,
                       *attachment.rgba);
        gfx::Arena::Get().QueueTextureCommand(
            gfx::Arena::TextureCommandType::CREATE, bitmap.get());
      }
      images_.push_back(std::move(bitmap));
    }
  }
  if (proposal.attachments.empty())
    return;

  ImGui::SeparatorText(CountLabel(static_cast<int>(proposal.attachments.size()),
                                  "image", "images")
                           .c_str());
  // ImageButton adds frame padding on both sides of the image.
  const float avail = ImGui::GetContentRegionAvail().x -
                      ImGui::GetStyle().FramePadding.x * 2.0f;
  for (size_t i = 0; i < proposal.attachments.size(); ++i) {
    const auto& attachment = proposal.attachments[i];
    const gfx::Bitmap* bitmap = i < images_.size() ? images_[i].get() : nullptr;
    const bool drawable = bitmap && bitmap->texture() && attachment.width > 0 &&
                          attachment.height > 0;
    gui::IdScope attach_scope(static_cast<int>(i));
    // Fit the panel width; never upscale past 2x (pixel art stays crisp
    // enough, and a tiny icon does not fill the panel).
    const float scale =
        drawable ? std::min(avail / attachment.width, 2.0f) : 0.0f;
    if (drawable && scale > 0.0f) {
      const ImVec2 size(std::max(1.0f, attachment.width * scale),
                        std::max(1.0f, attachment.height * scale));
      if (ImGui::ImageButton("##image",
                             (ImTextureID)(intptr_t)bitmap->texture(), size)) {
        enlarged_ = static_cast<int>(i);
        ImGui::OpenPopup("##enlarged");
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Click to enlarge (%dx%d)", attachment.width,
                          attachment.height);
    } else if (drawable) {
      ImGui::TextDisabled("Panel too narrow for %s", attachment.path.c_str());
    } else {
      ImGui::TextDisabled("Loading %s...", attachment.path.c_str());
    }
    if (!attachment.caption.empty())
      ImGui::TextWrapped("%s", attachment.caption.c_str());
    else
      ImGui::TextDisabled("%s", attachment.path.c_str());
    if (drawable && enlarged_ == static_cast<int>(i) &&
        ImGui::BeginPopup("##enlarged")) {
      // Integer zoom up to what fits in 80% of the viewport.
      const ImVec2 view = ImGui::GetMainViewport()->Size;
      const float fit = std::min(view.x * 0.8f / attachment.width,
                                 view.y * 0.8f / attachment.height);
      const float zoom = std::max(1.0f, std::floor(std::min(fit, 4.0f)));
      ImGui::Image((ImTextureID)(intptr_t)bitmap->texture(),
                   ImVec2(attachment.width * zoom, attachment.height * zoom));
      ImGui::TextDisabled("%s  %dx%d at %.0fx", attachment.path.c_str(),
                          attachment.width, attachment.height, zoom);
      ImGui::EndPopup();
    }
  }
}

void LiveProposalsPanel::Remember(const std::string& id, int offer_serial,
                                  const absl::Status& status) {
  error_id_ = id;
  error_offer_serial_ = offer_serial;
  error_ = status.ok() ? std::string() : std::string(status.message());
}

void LiveProposalsPanel::Draw(bool* /*p_open*/) {
  auto* editor = CurrentOverworldEditor();
  if (!editor)
    return;
  if (editor->is_lyra_preview()) {
    ImGui::TextDisabled("Lyra preview: proposals unavailable");
    return;
  }
  auto& inbox = editor->live_proposals();
  if (inbox.proposals().empty() && !images_for_.empty())
    ReleaseImages();
  // The canvas ghost draws only while this panel is drawing.
  inbox.panel_frame = ImGui::GetFrameCount();

  if (inbox.proposals().empty()) {
    ImGui::TextDisabled("No proposals yet.");
    ImGui::TextWrapped(
        "Agents offer proposals with the editor-control command "
        "proposal.offer. Each one previews here before anything changes.");
    return;
  }

  ImGui::Text("%d pending", inbox.PendingCount());
  if (ImGui::BeginListBox("##proposals",
                          ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 5))) {
    for (int i = 0; i < static_cast<int>(inbox.proposals().size()); ++i) {
      const auto& proposal = inbox.proposals()[i];
      const std::string label = absl::StrFormat(
          "[%s] %s  (map 0x%02X)##%s", DecisionLabel(proposal.decision),
          proposal.title, proposal.map_id, proposal.id);
      if (ImGui::Selectable(label.c_str(), i == inbox.selected_index()))
        inbox.Select(i);
    }
    ImGui::EndListBox();
  }

  LiveProposal* selected = inbox.Selected();
  if (!selected)
    return;
  const std::string id = selected->id;
  const int serial = selected->offer_serial;
  ImGui::Separator();
  ImGui::TextWrapped("%s", selected->title.c_str());
  if (!selected->author.empty())
    ImGui::TextDisabled("From %s", selected->author.c_str());
  if (!selected->why.empty())
    ImGui::TextWrapped("%s", selected->why.c_str());

  auto classification = editor->ClassifyLiveProposalCells(*selected);
  if (!classification.ok()) {
    ImGui::TextColored(gui::GetErrorColor(), "%s",
                       std::string(classification.status().message()).c_str());
    return;
  }
  const std::vector<int> maps = LiveProposalMaps(*selected);
  std::string map_text;
  for (int map_id : maps)
    map_text +=
        absl::StrFormat("%s0x%02X", map_text.empty() ? "" : " ", map_id);
  if (map_text.empty())
    map_text = absl::StrFormat("0x%02X", selected->map_id);
  ImGui::Text(
      "%s %s: %s", maps.size() > 1 ? "Maps" : "Map", map_text.c_str(),
      CountLabel(static_cast<int>(selected->cells.size()), "cell", "cells")
          .c_str());
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_CENTER_FOCUS_STRONG " Jump to map"))
    Remember(id, serial, editor->FocusLiveProposal(id));

  int view = static_cast<int>(inbox.view);
  ImGui::RadioButton("Current", &view,
                     static_cast<int>(LiveProposalView::kBefore));
  ImGui::SameLine();
  ImGui::RadioButton("Candidate", &view,
                     static_cast<int>(LiveProposalView::kAfter));
  ImGui::SetItemTooltip("Preview changes that still match the offered cells");
  ImGui::SameLine();
  ImGui::RadioButton("Changes", &view,
                     static_cast<int>(LiveProposalView::kDiff));
  inbox.view = static_cast<LiveProposalView>(view);

  // Per-group counts from the whole-proposal classification.
  struct GroupCounts {
    int cells = 0, ready = 0, conflicts = 0, applied = 0;
  };
  std::vector<GroupCounts> counts(selected->groups.size());
  for (size_t i = 0; i < selected->cells.size(); ++i) {
    auto& c = counts[selected->cells[i].group];
    ++c.cells;
    switch (classification->states[i]) {
      case LiveProposalCellState::kReady:
        ++c.ready;
        break;
      case LiveProposalCellState::kConflict:
        ++c.conflicts;
        break;
      case LiveProposalCellState::kAlreadyApplied:
        ++c.applied;
        break;
    }
  }

  // 1. Groups: one row each, colored like its canvas outline.
  ImGui::SeparatorText(
      CountLabel(static_cast<int>(selected->groups.size()), "group", "groups")
          .c_str());
  int group = inbox.selected_group();
  for (int g = 0; g < static_cast<int>(selected->groups.size()); ++g) {
    const auto& entry = selected->groups[g];
    const auto& c = counts[g];
    gui::IdScope group_scope(g);
    const uint32_t rgba = entry.color_rgba;
    ImGui::ColorButton(
        "##color",
        ImVec4(((rgba >> 24) & 0xFF) / 255.0f, ((rgba >> 16) & 0xFF) / 255.0f,
               ((rgba >> 8) & 0xFF) / 255.0f, 1.0f),
        ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder,
        ImVec2(ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight()));
    ImGui::SameLine();
    const std::string row =
        c.cells == 0
            ? absl::StrFormat("[%s] %s  (notes only)",
                              DecisionLabel(entry.decision), entry.label)
            : absl::StrFormat(
                  "[%s] %s  %d ready%s", DecisionLabel(entry.decision),
                  entry.label, c.ready,
                  c.conflicts > 0
                      ? absl::StrFormat(
                            ", %s",
                            CountLabel(c.conflicts, "conflict", "conflicts"))
                      : std::string());
    if (ImGui::Selectable(row.c_str(), g == group)) {
      inbox.SelectGroup(g);
      group = g;
    }
    if (!entry.why.empty())
      ImGui::SetItemTooltip("%s", entry.why.c_str());
  }
  if (group < 0 || group >= static_cast<int>(selected->groups.size()))
    return;

  // 2. The selected group's decision row.
  const auto& current = selected->groups[group];
  const auto& c = counts[group];
  ImGui::SeparatorText(current.label.c_str());
  if (!current.why.empty())
    ImGui::TextWrapped("%s", current.why.c_str());
  if (c.cells > 0) {
    ImGui::TextColored(gui::GetInfoColor(), "%d ready", c.ready);
    ImGui::SameLine();
    ImGui::TextColored(
        gui::GetErrorColor(), "%s",
        CountLabel(c.conflicts, "conflict", "conflicts").c_str());
    ImGui::SameLine();
    ImGui::TextColored(gui::GetSuccessColor(), "%d already applied", c.applied);
    ImGui::SameLine();
  }
  if (ImGui::SmallButton(ICON_MD_CENTER_FOCUS_STRONG " Jump##group"))
    Remember(id, serial, editor->FocusLiveProposal(id, group));

  const bool pending = current.decision == LiveProposalDecision::kPending;
  // Same rule as AcceptLiveProposalWith: Accept needs a ready cell, or cells
  // that already hold their proposed tile (then it records the decision and
  // writes nothing).
  const bool acceptable = c.ready > 0 || c.applied > 0;
  {
    gui::DisabledScope disabled_accept(!pending || !acceptable);
    const std::string accept =
        c.ready > 0 ? absl::StrFormat(ICON_MD_CHECK " Accept %s",
                                      CountLabel(c.ready, "cell", "cells"))
                    : std::string(ICON_MD_CHECK " Accept (already applied)");
    if (ImGui::Button(accept.c_str()))
      Remember(id, serial, editor->AcceptLiveProposal(id, group).status());
    ImGui::SetItemTooltip("Writes this group's ready cells as one undo step");
  }
  if (pending && !acceptable) {
    ImGui::SameLine();
    ImGui::TextDisabled(c.cells == 0 ? "Notes only" : "No cell still matches");
  }
  ImGui::SameLine();
  {
    gui::DisabledScope disabled_reject(!pending);
    if (ImGui::Button(ICON_MD_CLOSE " Reject")) {
      const auto status = editor->RejectLiveProposal(id, comment_, group);
      Remember(id, serial, status);
      if (status.ok())  // keep the comment for a retry
        comment_[0] = '\0';
    }
  }
  // After Accept the person may touch up the area; this reports what they
  // changed (Save reports it too).
  if (current.decision == LiveProposalDecision::kAccepted &&
      !current.adjust_baseline.empty()) {
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_DONE_ALL " Done adjusting")) {
      Remember(
          id, serial,
          editor->RecordLiveProposalAdjustments(id, group, "done_adjusting")
              .status());
    }
    ImGui::SetItemTooltip(
        "Tell the agent which cells you changed around this group");
  }

  // A comment on the selected cell when one of this group's cells is
  // selected, else on the whole group.
  std::optional<LiveProposalCellRef> comment_cell;
  if (const auto cell_index = inbox.selected_cell();
      cell_index && *cell_index < selected->cells.size() &&
      selected->cells[*cell_index].group == group) {
    const auto& cell = selected->cells[*cell_index];
    comment_cell = LiveProposalCellRef{cell.map_id, cell.x, cell.y};
  }
  ImGui::InputTextWithHint(
      "##comment",
      comment_cell ? "Comment on the selected cell" : "Comment on this group",
      comment_, sizeof(comment_));
  ImGui::SameLine();
  {
    gui::DisabledScope disabled_comment(comment_[0] == '\0');
    if (ImGui::Button(ICON_MD_SEND " Send")) {
      const auto status =
          editor->CommentLiveProposal(id, comment_, group, comment_cell);
      Remember(id, serial, status);
      if (status.ok())
        comment_[0] = '\0';
    }
  }

  // 3. The group's cells, for reviewing one at a time.
  std::vector<int> rows;
  for (int i = 0; i < static_cast<int>(selected->cells.size()); ++i) {
    if (selected->cells[i].group != group)
      continue;
    if (inbox.conflicts_only &&
        classification->states[i] != LiveProposalCellState::kConflict)
      continue;
    rows.push_back(i);
  }
  if (c.cells > 0 &&
      ImGui::TreeNodeEx(
          absl::StrFormat("Cells (%d)###cells", c.cells).c_str())) {
    ImGui::Checkbox("Conflicts only", &inbox.conflicts_only);
    const float shown = std::min<size_t>(std::max<size_t>(rows.size(), 1), 6);
    if (ImGui::BeginChild(
            "##review_cells",
            ImVec2(0, shown * ImGui::GetTextLineHeightWithSpacing() +
                          2 * ImGui::GetStyle().WindowPadding.y),
            ImGuiChildFlags_Borders)) {
      if (rows.empty())
        ImGui::TextDisabled("No conflicts in this group");
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(rows.size()));
      while (clipper.Step()) {
        for (int r = clipper.DisplayStart; r < clipper.DisplayEnd; ++r) {
          const int i = rows[r];
          const auto& cell = selected->cells[i];
          const auto state = classification->states[i];
          std::string label = absl::StrFormat(
              "%s(%02d, %02d)   $%03X → $%03X",
              maps.size() > 1 ? absl::StrFormat("0x%02X ", cell.map_id)
                              : std::string(),
              cell.x, cell.y, cell.expected, cell.proposed);
          if (state == LiveProposalCellState::kConflict)
            label += "   Conflict";
          label += absl::StrFormat("##cell%d", i);
          if (ImGui::Selectable(label.c_str(), inbox.selected_cell() == i))
            Remember(id, serial, editor->FocusSelectedLiveProposalCell(i));
          if (state == LiveProposalCellState::kConflict &&
              ImGui::IsItemHovered()) {
            const auto& conflicts = classification->conflict_cells;
            auto conflict = std::find_if(
                conflicts.begin(), conflicts.end(), [&](const auto& candidate) {
                  return candidate.map_id == cell.map_id &&
                         candidate.x == cell.x && candidate.y == cell.y;
                });
            if (conflict != conflicts.end())
              ImGui::SetTooltip("Map currently holds $%03X", conflict->found);
          }
        }
      }
    }
    ImGui::EndChild();
    ImGui::TreePop();
  }

  // 4. Notes: context drawn on the canvas, never applied.
  int note_count = 0;
  for (const auto& note : selected->notes) {
    if (note.group == group || note.group < 0)
      ++note_count;
  }
  if (note_count > 0 &&
      ImGui::TreeNodeEx(
          absl::StrFormat("Notes (%d)###notes", note_count).c_str(),
          ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::TextDisabled("Drawn on the map only; Accept never writes them.");
    for (const auto& note : selected->notes) {
      if (note.group != group && note.group >= 0)
        continue;
      const char* type = note.type == ProposalShapeType::kPath    ? "path"
                         : note.type == ProposalShapeType::kActor ? "actor"
                         : note.type == ProposalShapeType::kRect  ? "rect"
                                                                  : "marker";
      // Labels are review sentences; wrap them instead of widening the panel.
      ImGui::Bullet();
      ImGui::TextWrapped("%s on 0x%02X%s%s", type, note.map_id,
                         note.label.empty() ? "" : ": ", note.label.c_str());
    }
    ImGui::TreePop();
  }

  // Re-fetch: a button above may have changed the result text.
  // An error belongs to one offer; a re-offer of the same id starts clean.
  const LiveProposal* now = inbox.Find(id);
  const bool failed = !error_.empty() && error_id_ == id && now &&
                      error_offer_serial_ == now->offer_serial;
  if (now && !now->last_result.empty() && !failed)
    ImGui::TextWrapped("%s", now->last_result.c_str());
  if (failed) {
    {
      gui::StyleColorGuard error_guard(ImGuiCol_Text, gui::GetErrorColor());
      ImGui::TextWrapped("%s", error_.c_str());
    }
    ImGui::TextDisabled("Nothing changed. Fix the cause, then try again.");
  }

  if (now)
    DrawAttachments(*now);
}

REGISTER_PANEL(LiveProposalsPanel);

}  // namespace yaze::editor
