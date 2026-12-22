#include "app/editor/graphics/assembled_paint.h"

#include <algorithm>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"

namespace yaze::editor::assembled_paint {
namespace {

constexpr int kTilesPerPage = 64;
constexpr size_t kMaxNamedUses = 3;

}  // namespace

std::optional<int> ResolvePage(int cell_page, int active_page, int page_count) {
  if (cell_page < 0 || page_count <= 0)
    return active_page;
  if (cell_page >= page_count)
    return std::nullopt;
  return cell_page;
}

std::optional<SourcePixel> SourcePixelAt(const Figure& figure, int x, int y) {
  if (x < 0 || y < 0 || x >= figure.cols * 8 || y >= figure.rows * 8)
    return std::nullopt;
  const size_t index = static_cast<size_t>((y / 8) * figure.cols + x / 8);
  if (index >= figure.cells.size())
    return std::nullopt;
  const auto& cell = figure.cells[index];
  if (cell.tile < 0 || cell.tile >= kTilesPerPage)
    return std::nullopt;
  const auto page =
      ResolvePage(cell.page, figure.active_page, figure.page_count);
  if (!page)
    return std::nullopt;
  const int px = cell.h_flip ? 7 - x % 8 : x % 8;
  const int py = cell.v_flip ? 7 - y % 8 : y % 8;
  return SourcePixel{index, *page, cell.tile, (cell.tile % 16) * 8 + px,
                     (cell.tile / 16) * 8 + py};
}

std::vector<size_t> CellsUsingTile(const Figure& figure, int page, int tile) {
  std::vector<size_t> cells;
  const size_t count =
      std::min(figure.cells.size(),
               static_cast<size_t>(std::max(0, figure.cols * figure.rows)));
  for (size_t i = 0; i < count; ++i) {
    if (figure.cells[i].tile == tile &&
        ResolvePage(figure.cells[i].page, figure.active_page,
                    figure.page_count) == page) {
      cells.push_back(i);
    }
  }
  return cells;
}

std::vector<std::string> PoseFramesUsingTile(
    const std::vector<core::CustomGfxPreviewPose>& poses, const Figure& figure,
    int page, int tile, int shown_pose, size_t shown_frame) {
  std::vector<std::string> names;
  for (size_t p = 0; p < poses.size(); ++p) {
    const auto& pose = poses[p];
    for (size_t f = 0; f < pose.frames.size(); ++f) {
      if (static_cast<int>(p) == shown_pose && f == shown_frame)
        continue;
      Figure other;
      other.cells = pose.frames[f].tiles;
      other.cols = pose.width_tiles;
      other.rows = pose.height_tiles;
      other.active_page = figure.active_page;
      other.page_count = figure.page_count;
      if (CellsUsingTile(other, page, tile).empty())
        continue;
      names.push_back(pose.frames.size() > 1
                          ? absl::StrFormat("%s frame %zu", pose.name, f + 1)
                          : pose.name);
    }
  }
  return names;
}

std::string DescribeOtherUses(
    const std::vector<core::CustomGfxPreviewPose>& poses, const Figure& figure,
    const SourcePixel& pixel, int shown_pose, size_t shown_frame) {
  std::vector<std::string> uses;
  const size_t here = CellsUsingTile(figure, pixel.page, pixel.tile).size();
  if (here > 1) {
    const char* where = shown_pose >= 0 ? "pose" : "grid";
    uses.push_back(here == 2 ? absl::StrFormat("another spot in this %s", where)
                             : absl::StrFormat("%zu other spots in this %s",
                                               here - 1, where));
  }
  auto frames = PoseFramesUsingTile(poses, figure, pixel.page, pixel.tile,
                                    shown_pose, shown_frame);
  const size_t named = std::min(frames.size(), kMaxNamedUses);
  uses.insert(uses.end(), frames.begin(), frames.begin() + named);
  if (frames.size() > named)
    uses.push_back(absl::StrFormat("+%zu more", frames.size() - named));
  return absl::StrJoin(uses, ", ");
}

}  // namespace yaze::editor::assembled_paint
