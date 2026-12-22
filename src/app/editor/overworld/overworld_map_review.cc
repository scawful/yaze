// Marks on the canvas what another copy changed on the map under review.

#include <algorithm>
#include <map>
#include <utility>
#include <vector>

#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/overworld_bring_in.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/overworld_map_merge.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"

namespace yaze::editor {
namespace {

constexpr int kPageCells = 32;

uint32_t WithAlpha(ImVec4 color, float alpha) {
  color.w = alpha;
  return ImGui::ColorConvertFloat4ToU32(color);
}

using Spots = std::vector<std::pair<int, int>>;  // World 16 px cells.

// Records on `side` that `other` does not have.
void AddSpots(const OverworldMapDocument& side,
              const OverworldMapDocument& other, Spots& spots) {
  const int left = OverworldCanvasLayout::GridX(side.map_id) * kPageCells;
  const int top = OverworldCanvasLayout::GridY(side.map_id) * kPageCells;
  for (const auto& sprite : side.sprites) {
    if (std::ranges::find(other.sprites, sprite) == other.sprites.end())
      spots.emplace_back(left + sprite.x, top + sprite.y);
  }
  for (const auto& item : side.items) {
    if (std::ranges::find(other.items, item) == other.items.end())
      spots.emplace_back(item.x / 16, item.y / 16);
  }
  const auto same_place = [](const auto& a) {
    return [&a](const auto& b) {
      return a.record.x_ == b.record.x_ && a.record.y_ == b.record.y_;
    };
  };
  for (const auto& entrance : side.entrances) {
    if (std::ranges::none_of(other.entrances, same_place(entrance)))
      spots.emplace_back(entrance.record.x_ / 16, entrance.record.y_ / 16);
  }
  for (const auto& exit : side.exits) {
    if (std::ranges::none_of(other.exits, same_place(exit)))
      spots.emplace_back(exit.record.x_ / 16, exit.record.y_ / 16);
  }
}

}  // namespace

void OverworldEditor::ReviewMap(int map_id) {
  reviewed_map_ = map_id;
  reviewed_frame_ = ImGui::GetFrameCount();
}

void OverworldEditor::DrawMapReview() {
  if (!tile_painting_ || !map_review_ || reviewed_map_ < 0 ||
      ImGui::GetFrameCount() - reviewed_frame_ > 1)
    return;
  const auto* map = map_review_(reviewed_map_);
  if (!map || !map->mine || !map->theirs || !map->mine->SameArea(*map->theirs))
    return;
  const auto& mine = *map->mine;
  const auto& theirs = *map->theirs;

  std::map<int, std::vector<GhostCell>> pages;
  const uint32_t changed = WithAlpha(gui::GetInfoColor(), 0.8f);
  for (size_t i = 0; i < std::min(mine.cells.size(), theirs.cells.size());
       ++i) {
    if (mine.cells[i] == theirs.cells[i])
      continue;
    const int page = mine.pages[i / kOverworldMapCellsPerPage];
    const int cell = static_cast<int>(i % kOverworldMapCellsPerPage);
    // The canvas only has my drawings, so a tile they redrew is outlined
    // without showing the old picture as if it were theirs.
    const auto drawn = std::ranges::find(mine.cells, theirs.cells[i]);
    pages[page].push_back({.x = cell % kPageCells,
                           .y = cell / kPageCells,
                           .tile = theirs.cells[i].tile,
                           .draw_tile = drawn != mine.cells.end(),
                           .outline_color = changed});
  }
  const auto mark = [&](const OverworldMapDocument& side,
                        const OverworldMapDocument& other, uint32_t color) {
    Spots spots;
    AddSpots(side, other, spots);
    for (const auto& [x, y] : spots) {
      for (int page : side.pages) {
        const int cell_x = x - OverworldCanvasLayout::GridX(page) * kPageCells;
        const int cell_y = y - OverworldCanvasLayout::GridY(page) * kPageCells;
        if (cell_x >= 0 && cell_x < kPageCells && cell_y >= 0 &&
            cell_y < kPageCells)
          pages[page].push_back(
              {.x = cell_x, .y = cell_y, .outline_color = color});
      }
    }
  };
  mark(mine, theirs, WithAlpha(gui::GetErrorColor(), 1.0f));
  mark(theirs, mine, WithAlpha(gui::GetSuccessColor(), 1.0f));
  for (const auto& [page, cells] : pages)
    tile_painting_->DrawMapCellsGhost(page, cells, 255);
}

}  // namespace yaze::editor
