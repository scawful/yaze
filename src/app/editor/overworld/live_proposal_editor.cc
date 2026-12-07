// OverworldEditor live-proposal methods: offer, classify, accept, reject,
// comment and the canvas ghost. See live_proposal.h for the packet model.

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "app/editor/annotation/annotation_store_registry.h"
#include "app/editor/overworld/live_proposal.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gui/core/color.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "core/canvas_annotation.h"
#include "imgui/imgui.h"
#include "util/rom_hash.h"

namespace yaze::editor {
namespace {

std::string NowUtc() {
  return absl::FormatTime("%Y-%m-%dT%H:%M:%SZ", absl::Now(),
                          absl::UTCTimeZone());
}

uint32_t StateColor(LiveProposalCellState state, int alpha) {
  ImVec4 c = state == LiveProposalCellState::kReady ? gui::GetInfoColor()
             : state == LiveProposalCellState::kConflict
                 ? gui::GetErrorColor()
                 : gui::GetSuccessColor();
  c.w = static_cast<float>(alpha) / 255.0f;
  return ImGui::ColorConvertFloat4ToU32(c);
}

// 0xRRGGBBAA -> ImU32 with `alpha` replacing the packet alpha.
ImU32 GroupColor(uint32_t rgba, int alpha) {
  const float r = static_cast<float>((rgba >> 24) & 0xFF) / 255.0f;
  const float g = static_cast<float>((rgba >> 16) & 0xFF) / 255.0f;
  const float b = static_cast<float>((rgba >> 8) & 0xFF) / 255.0f;
  const float a = std::clamp(static_cast<float>(alpha) / 255.0f, 0.0f, 1.0f);
  return ImGui::ColorConvertFloat4ToU32(
      gui::ConvertColorToImVec4(gui::Color{r, g, b, a}));
}

void OutlinedText(ImDrawList* draw, ImVec2 at, ImU32 color,
                  const std::string& text) {
  if (text.empty())
    return;
  ImVec4 shadow_vec = gui::GetShadowVec4();
  shadow_vec.w = 0.86f;
  const ImU32 shadow = ImGui::ColorConvertFloat4ToU32(shadow_vec);
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dy = -1; dy <= 1; ++dy) {
      if (dx != 0 || dy != 0)
        draw->AddText(ImVec2(at.x + dx, at.y + dy), shadow, text.c_str());
    }
  }
  draw->AddText(at, color, text.c_str());
}

void Arrow(ImDrawList* draw, ImVec2 from, ImVec2 to, ImU32 color, float scale) {
  const float dx = to.x - from.x;
  const float dy = to.y - from.y;
  const float len = std::sqrt(dx * dx + dy * dy);
  if (len < 1.0f)
    return;
  const float ux = dx / len, uy = dy / len;
  const float head = std::max(6.0f, 7.0f * scale);
  const ImVec2 left(to.x - ux * head - uy * head * 0.6f,
                    to.y - uy * head + ux * head * 0.6f);
  const ImVec2 right(to.x - ux * head + uy * head * 0.6f,
                     to.y - uy * head - ux * head * 0.6f);
  draw->AddTriangleFilled(to, left, right, color);
}

// Draws one note in map pixels. Actor points are the 16x16 sprite's top-left.
void DrawNote(const LiveProposalNote& note, const MapOverlayFrame& frame,
              ImU32 stroke) {
  auto* draw = frame.draw;
  // The panel lists the whole label; the map shows a short form.
  const std::string label = ShortNoteLabel(note.label);
  const ImU32 text = ImGui::ColorConvertFloat4ToU32(gui::TextColorForFill(
      gui::GetShadowVec4(), gui::GetTextPrimaryVec4(), gui::GetSurfaceVec4()));
  const ImU32 fill = (stroke & ~IM_COL32_A_MASK) |
                     (static_cast<ImU32>(70) << IM_COL32_A_SHIFT);
  auto at = [&](int x, int y) {
    return ImVec2(frame.origin.x + x * frame.scale,
                  frame.origin.y + y * frame.scale);
  };
  const auto& pts = note.points;
  switch (note.type) {
    case ProposalShapeType::kRect: {
      const ImVec2 a =
          at(std::min(pts[0].x, pts[1].x), std::min(pts[0].y, pts[1].y));
      const ImVec2 b =
          at(std::max(pts[0].x, pts[1].x), std::max(pts[0].y, pts[1].y));
      draw->AddRectFilled(a, b, fill);
      draw->AddRect(a, b, stroke, 0.0f, 2.0f);
      OutlinedText(draw, ImVec2(a.x + 3, a.y + 2), text, label);
      break;
    }
    case ProposalShapeType::kPath: {
      std::vector<ImVec2> line;
      line.reserve(pts.size());
      for (const auto& p : pts)
        line.push_back(at(p.x, p.y));
      draw->AddPolyline(line.data(), static_cast<int>(line.size()), stroke,
                        std::max(2.0f, 2.5f * frame.scale));
      const ImVec2 a = line[line.size() - 2];
      const ImVec2 b = line.back();
      Arrow(draw, a, b, stroke, frame.scale);
      OutlinedText(draw, ImVec2((a.x + b.x) * 0.5f + 4, (a.y + b.y) * 0.5f + 4),
                   text, label);
      break;
    }
    case ProposalShapeType::kActor: {
      // One point: the sprite stays here. Two points: a move, drawn as a
      // hollow box at the old spot, an arrow, and the filled box at the new.
      const auto& to = pts.back();
      const ImVec2 a = at(to.x, to.y);
      const ImVec2 b = at(to.x + 16, to.y + 16);
      if (pts.size() == 2) {
        const ImVec2 fa = at(pts[0].x, pts[0].y);
        const ImVec2 fb = at(pts[0].x + 16, pts[0].y + 16);
        draw->AddRect(fa, fb, stroke, 3.0f * frame.scale, 1.0f);
        const ImVec2 from_c((fa.x + fb.x) * 0.5f, (fa.y + fb.y) * 0.5f);
        const ImVec2 to_c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
        draw->AddLine(from_c, to_c, stroke, std::max(1.5f, 2.0f * frame.scale));
        Arrow(draw, from_c, to_c, stroke, frame.scale);
      }
      draw->AddRectFilled(a, b, fill, 3.0f * frame.scale);
      draw->AddRect(a, b, stroke, 3.0f * frame.scale, 2.0f);
      OutlinedText(draw, ImVec2(b.x + 4, a.y), text, label);
      break;
    }
    case ProposalShapeType::kMarker:
    default: {
      const ImVec2 c = at(pts[0].x, pts[0].y);
      const float r = std::max(5.0f, 5.0f * frame.scale);
      draw->AddCircleFilled(c, r, stroke);
      draw->AddCircle(c, r, text, 0, 1.5f);
      OutlinedText(draw, ImVec2(c.x + r + 3, c.y - 7), text, label);
      break;
    }
  }
}

}  // namespace

absl::StatusOr<LiveProposalClassification>
OverworldEditor::ClassifyLiveProposalCells(const LiveProposal& proposal) const {
  if (!overworld_.is_loaded() || !tile_painting_) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }
  LiveProposalHooks hooks;
  hooks.read = [this](int map_id, int x, int y) {
    return tile_painting_->ReadMapCell(map_id, x, y);
  };
  return ClassifyLiveProposalWith(proposal, hooks);
}

LiveProposalHooks OverworldEditor::MakeLiveProposalHooks(bool* switched) {
  LiveProposalHooks hooks;
  hooks.read = [this](int map_id, int x, int y) {
    return ReadLiveMapCell(map_id, x, y);
  };
  hooks.apply =
      [this, switched](
          const std::vector<LiveProposalCell>& cells) -> absl::StatusOr<int> {
    if (is_lyra_preview())
      return absl::FailedPreconditionError("Lyra preview is read-only");
    if (!overworld_.is_loaded() || !tile_painting_)
      return absl::FailedPreconditionError("Overworld is not loaded");
    if (cells.empty())
      return absl::InvalidArgumentError("Stencil has no cells");
    // A group stays in one world (the parser refuses otherwise). Guarded
    // cells need only that world on screen; the selected map and its pin
    // stay as the person left them.
    const int map_id = cells.front().map_id;
    if (map_id / 0x40 != current_world_) {
      if (current_map_lock_) {
        return absl::FailedPreconditionError(
            "The map is pinned in another world; unpin it or use Jump to map");
      }
      SelectMapForEditing(map_id, /*respect_pin=*/false);
      if (map_id / 0x40 != current_world_) {
        return absl::FailedPreconditionError(
            "Proposal map could not be selected");
      }
      if (switched)
        *switched = true;
    }
    std::vector<GuardedMapCell> map_cells;
    map_cells.reserve(cells.size());
    for (const auto& cell : cells)
      map_cells.push_back({cell.map_id, cell});
    return tile_painting_->ApplyGuardedMapCells(map_cells);
  };
  // A Tile16 is defined unless all four Tile8 words are the blank 0x08AA.
  hooks.tile16_defined = [this](int id) -> absl::StatusOr<bool> {
    if (!overworld_.is_loaded())
      return absl::FailedPreconditionError("Overworld is not loaded");
    const auto& tiles = overworld_.tiles16();
    if (id < 0 || id >= static_cast<int>(tiles.size()))
      return false;
    const auto& tile = tiles[id];
    for (const auto& info :
         {tile.tile0_, tile.tile1_, tile.tile2_, tile.tile3_}) {
      if (gfx::TileInfoToWord(info) != kLiveProposalBlankTile16Word)
        return true;
    }
    return false;
  };
  hooks.pin_annotation =
      [this](const LiveProposalAnnotationDraft& draft) -> absl::Status {
    auto* project = TerrainProject();
    if (!project || !project->project_opened()) {
      return absl::OkStatus();
    }
    auto* store = GetAnnotationStore(project);
    if (!store) {
      return absl::OkStatus();
    }
    core::CanvasAnnotation annotation;
    auto target = core::ParseAnnotationTarget(draft.target);
    if (target.ok()) {
      annotation.target = *target;
    } else {
      annotation.target = {core::AnnotationTargetKind::kMap, draft.map_id};
    }
    if (draft.x1 > draft.x0 && draft.y1 > draft.y0) {
      core::AnnotationShape rect;
      rect.type = core::AnnotationShapeType::kRect;
      rect.points = {
          {static_cast<double>(draft.x0), static_cast<double>(draft.y0)},
          {static_cast<double>(draft.x1), static_cast<double>(draft.y1)},
      };
      core::NormalizeAnnotationShape(core::AnnotationTargetKind::kMap, &rect);
      annotation.shapes.push_back(std::move(rect));
    }
    annotation.note = draft.note;
    annotation.link = draft.link;
    annotation.priority = core::AnnotationPriority::kNote;
    annotation.status = core::AnnotationStatus::kOpen;
    annotation.rom_sha1 = core::ComputeProjectRomSha1(*project);
    if (annotation.rom_sha1.empty() && rom_ && !rom_->filename().empty()) {
      annotation.rom_sha1 = util::ComputeFileSha1Hex(rom_->filename());
    }
    return store->Add(std::move(annotation)).status();
  };
  hooks.rom_path = rom_ ? rom_->filename() : std::string();
  hooks.at_utc = NowUtc();
  return hooks;
}

absl::StatusOr<uint16_t> OverworldEditor::ReadLiveMapCell(int map_id, int x,
                                                          int y) const {
  if (!overworld_.is_loaded() || !tile_painting_) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }
  if (is_lyra_preview()) {
    return absl::FailedPreconditionError("Lyra preview is read-only");
  }
  if (map_id < 0 || map_id >= overworld_.materialized_map_count() ||
      IsProjectTerrainMap(map_id)) {
    return absl::OutOfRangeError("Map must be a ROM overworld map");
  }
  if (x < 0 || x >= 32 || y < 0 || y >= 32) {
    return absl::OutOfRangeError(
        absl::StrFormat("Cell (%d,%d) is outside the 32x32 map", x, y));
  }
  return tile_painting_->ReadMapCell(map_id, x, y);
}

absl::StatusOr<LiveProposalClassification> OverworldEditor::OfferLiveProposal(
    LiveProposal proposal) {
  if (is_lyra_preview()) {
    return absl::FailedPreconditionError("Lyra preview is read-only");
  }
  std::vector<int> maps = LiveProposalMaps(proposal);
  maps.push_back(proposal.map_id);
  for (const auto& note : proposal.notes)
    maps.push_back(note.map_id);
  for (int map_id : maps) {
    if (map_id < 0 || map_id >= overworld_.materialized_map_count() ||
        IsProjectTerrainMap(map_id)) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Proposal map 0x%02X must be a ROM overworld map", map_id));
    }
  }
  auto classification = ClassifyLiveProposalCells(proposal);
  if (!classification.ok())
    return classification.status();
  proposal.last_result = absl::StrFormat(
      "Offered: %d ready, %s, %d already applied", classification->ready,
      CountLabel(classification->conflicts, "conflict", "conflicts"),
      classification->already_applied);
  if (proposal.schema_version >= 2) {
    proposal.last_result += absl::StrFormat(
        " in %s", CountLabel(static_cast<int>(proposal.groups.size()), "group",
                             "groups"));
    if (!proposal.notes.empty()) {
      proposal.last_result += absl::StrFormat(
          ", %s",
          CountLabel(static_cast<int>(proposal.notes.size()), "note", "notes"));
    }
  }
  auto offered = live_proposals_.Offer(std::move(proposal));
  if (!offered.ok())
    return offered.status();
  return classification;
}

namespace {
// First map with a cell of `group`, else the proposal's map.
int GroupFocusMap(const LiveProposal& proposal, int group) {
  for (const auto& cell : proposal.cells) {
    if (group < 0 || cell.group == group)
      return cell.map_id;
  }
  for (const auto& note : proposal.notes) {
    if (note.group == group)
      return note.map_id;
  }
  return proposal.map_id;
}
}  // namespace

absl::StatusOr<int> OverworldEditor::AcceptLiveProposal(std::string_view id,
                                                        int group) {
  LiveProposal* proposal = live_proposals_.Find(id);
  if (!proposal)
    return absl::NotFoundError("No live proposal with that id");
  if (group < 0 || group >= static_cast<int>(proposal->groups.size()))
    return absl::OutOfRangeError("Proposal has no such group");
  const int map_id = GroupFocusMap(*proposal, group);
  // Refuse a pinned other-world map before any feedback is written.
  if (proposal->groups[group].decision == LiveProposalDecision::kPending &&
      map_id / 0x40 != current_world_ && current_map_lock_) {
    proposal->last_result = absl::StrFormat(
        "Not accepted: map 0x%02X is pinned in another world. Unpin it or use "
        "Jump to map, then Accept.",
        current_map_);
    return absl::FailedPreconditionError(proposal->last_result);
  }
  bool switched = false;
  auto applied = AcceptLiveProposalWith(
      *proposal, MakeLiveProposalHooks(&switched), group);
  if (applied.ok() && switched) {
    proposal->last_result +=
        absl::StrFormat("; switched to map 0x%02X", map_id);
  }
  return applied;
}

absl::Status OverworldEditor::RejectLiveProposal(std::string_view id,
                                                 std::string comment,
                                                 int group) {
  LiveProposal* proposal = live_proposals_.Find(id);
  if (!proposal)
    return absl::NotFoundError("No live proposal with that id");
  return RejectLiveProposalWith(*proposal, std::move(comment),
                                MakeLiveProposalHooks(), group);
}

absl::Status OverworldEditor::CommentLiveProposal(
    std::string_view id, std::string comment, int group,
    std::optional<LiveProposalCellRef> cell) {
  LiveProposal* proposal = live_proposals_.Find(id);
  if (!proposal)
    return absl::NotFoundError("No live proposal with that id");
  return CommentLiveProposalWith(*proposal, std::move(comment),
                                 MakeLiveProposalHooks(), group, cell);
}

absl::StatusOr<int> OverworldEditor::RecordLiveProposalAdjustments(
    std::string_view id, int group, std::string_view trigger) {
  LiveProposal* proposal = live_proposals_.Find(id);
  if (!proposal)
    return absl::NotFoundError("No live proposal with that id");
  return RecordLiveProposalAdjustmentsWith(*proposal, group,
                                           MakeLiveProposalHooks(), trigger);
}

void OverworldEditor::RecordLiveProposalAdjustmentsOnSave() {
  if (!overworld_.is_loaded() || !tile_painting_ || is_lyra_preview())
    return;
  const auto hooks = MakeLiveProposalHooks();
  for (const auto& listed : live_proposals_.proposals()) {
    LiveProposal* proposal = live_proposals_.Find(listed.id);
    if (!proposal)
      continue;
    for (int g = 0; g < static_cast<int>(proposal->groups.size()); ++g) {
      const auto& group = proposal->groups[g];
      if (group.decision != LiveProposalDecision::kAccepted ||
          group.adjust_baseline.empty())
        continue;
      // Save never blocks on feedback; the result line reports a failure.
      (void)RecordLiveProposalAdjustmentsWith(*proposal, g, hooks, "save");
    }
  }
}

absl::Status OverworldEditor::FocusLiveProposal(std::string_view id,
                                                int group) {
  LiveProposal* proposal = live_proposals_.Find(id);
  if (!proposal)
    return absl::NotFoundError("No live proposal with that id");
  JumpToMap(group < 0 ? proposal->map_id : GroupFocusMap(*proposal, group));
  return absl::OkStatus();
}

absl::Status OverworldEditor::FocusSelectedLiveProposalCell(size_t index) {
  const auto* proposal = live_proposals_.Selected();
  if (proposal == nullptr || index >= proposal->cells.size()) {
    return absl::OutOfRangeError("Selected proposal cell is unavailable");
  }
  const auto& cell = proposal->cells[index];
  const int map_id = cell.map_id;
  const auto current = ReadLiveMapCell(map_id, cell.x, cell.y);
  if (!current.ok()) {
    return current.status();
  }
  constexpr int kTilesPerMap = kOverworldMapSizePx / kTile16Size;
  const int world_x =
      OverworldCanvasLayout::GridX(map_id) * kTilesPerMap + cell.x;
  const int world_y =
      OverworldCanvasLayout::GridY(map_id) * kTilesPerMap + cell.y;
  live_proposals_.SelectCell(index);
  LocateOverworldTile(map_id, world_x, world_y);
  return absl::OkStatus();
}

void OverworldEditor::SyncLiveProposalsAfterHistory() {
  if (!overworld_.is_loaded() || !tile_painting_)
    return;
  const auto hooks = MakeLiveProposalHooks();
  for (const auto& listed : live_proposals_.proposals()) {
    if (LiveProposal* proposal = live_proposals_.Find(listed.id))
      SyncLiveProposalWith(*proposal, hooks);
  }
}

void OverworldEditor::DrawLiveProposalGhost() {
  if (!tile_painting_ ||
      ImGui::GetFrameCount() - live_proposals_.panel_frame > 1) {
    return;
  }
  const LiveProposal* proposal = live_proposals_.Selected();
  if (!proposal)
    return;
  const auto selected_cell = live_proposals_.selected_cell();
  const int selected_group = live_proposals_.selected_group();
  // In split view each pane draws only the maps of the world it shows.
  std::optional<int> pane_world;
  if (IsSplitView() && tile_painting_->active_canvas()) {
    const auto pane = tile_painting_->active_canvas() == &split_left_canvas_
                          ? OverworldSplitPane::kLeft
                          : OverworldSplitPane::kRight;
    pane_world = split_view_.PaneWorld(pane);
  }
  const auto shown = [&](int map_id) {
    return !pane_world ||
           OverworldCanvasLayout::ClampedWorldForMap(map_id) == *pane_world;
  };
  const auto group_pending = [&](int group) {
    return group >= 0 && group < static_cast<int>(proposal->groups.size()) &&
           proposal->groups[group].decision == LiveProposalDecision::kPending;
  };
  auto classification = ClassifyLiveProposalCells(*proposal);
  if (!classification.ok())
    return;
  const auto view = live_proposals_.view;

  // 1. Cells, per map. Decided groups draw only the selected cell.
  const std::vector<int> maps = LiveProposalMaps(*proposal);
  for (int map_id : maps) {
    if (!shown(map_id))
      continue;
    std::vector<GhostCell> cells;
    for (size_t i = 0; i < proposal->cells.size(); ++i) {
      const auto& cell = proposal->cells[i];
      if (cell.map_id != map_id)
        continue;
      const bool selected = selected_cell == i;
      const auto decision = proposal->groups[cell.group].decision;
      if (!selected && decision != LiveProposalDecision::kPending)
        continue;
      const auto state = classification->states[i];
      const auto layers = ResolveLiveProposalCellPreview(view, decision, state);
      if (!selected && !layers.draw_status)
        continue;
      GhostCell ghost{cell.x, cell.y, cell.proposed, layers.draw_candidate,
                      0,      0};
      if (layers.draw_status)
        ghost.outline_color = StateColor(state, layers.tint_status ? 255 : 140);
      if (layers.tint_status)
        ghost.fill_color = StateColor(state, 70);
      if (selected)
        ghost.outline_color = IM_COL32_WHITE;
      cells.push_back(ghost);
    }
    tile_painting_->DrawMapCellsGhost(
        map_id, cells, view == LiveProposalView::kDiff ? 160 : 255);
  }

  // 2. Group outlines and labels (pending groups, plus the selected one).
  for (int g = 0; g < static_cast<int>(proposal->groups.size()); ++g) {
    const auto& group = proposal->groups[g];
    const bool selected = g == selected_group;
    if (!group_pending(g) && !selected)
      continue;
    bool labeled = false;
    for (int map_id : maps) {
      if (!shown(map_id))
        continue;
      const auto bounds = LiveProposalGroupBounds(*proposal, g, map_id);
      const auto frame = tile_painting_->MapOverlayFrameFor(map_id);
      if (!bounds || !frame)
        continue;
      const float tile = kTile16Size * frame->scale;
      const ImVec2 a(frame->origin.x + bounds->x0 * tile - 2,
                     frame->origin.y + bounds->y0 * tile - 2);
      const ImVec2 b(frame->origin.x + (bounds->x1 + 1) * tile + 2,
                     frame->origin.y + (bounds->y1 + 1) * tile + 2);
      frame->draw->PushClipRect(frame->clip_min, frame->clip_max, true);
      frame->draw->AddRect(
          a, b, GroupColor(group.color_rgba, group_pending(g) ? 255 : 150),
          0.0f, selected ? 3.0f : 2.0f);
      if (!labeled) {
        std::string label = group.label;
        if (group.decision == LiveProposalDecision::kAccepted)
          label += " (accepted)";
        else if (group.decision == LiveProposalDecision::kRejected)
          label += " (rejected)";
        OutlinedText(frame->draw, ImVec2(a.x + 2, a.y - 16),
                     GroupColor(group.color_rgba, 255), label);
        labeled = true;
      }
      frame->draw->PopClipRect();
    }
  }

  // 3. Notes: drawn only, never applied. Hidden with a rejected group.
  for (const auto& note : proposal->notes) {
    if (!shown(note.map_id))
      continue;
    if (note.group >= 0 &&
        proposal->groups[note.group].decision ==
            LiveProposalDecision::kRejected &&
        note.group != selected_group)
      continue;
    const auto frame = tile_painting_->MapOverlayFrameFor(note.map_id);
    if (!frame || note.points.empty())
      continue;
    const uint32_t rgba =
        note.group >= 0 ? proposal->groups[note.group].color_rgba : 0xFFD54FFF;
    frame->draw->PushClipRect(frame->clip_min, frame->clip_max, true);
    DrawNote(note, *frame, GroupColor(rgba, 255));
    frame->draw->PopClipRect();
  }
}

}  // namespace yaze::editor
