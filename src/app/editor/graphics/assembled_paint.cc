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

std::optional<SourcePixel> PiecePixelAt(const Figure& figure, size_t piece,
                                        int x, int y) {
  if (piece >= figure.pieces.size())
    return std::nullopt;
  const auto& p = figure.pieces[piece];
  int px = x - p.x;
  int py = y - p.y;
  if (px < 0 || py < 0 || px >= p.size || py >= p.size)
    return std::nullopt;
  const auto page = ResolvePage(p.page, figure.active_page, figure.page_count);
  if (!page)
    return std::nullopt;
  if (p.h_flip)
    px = p.size - 1 - px;
  if (p.v_flip)
    py = p.size - 1 - py;
  const int tile = p.tile + py / 8 * 16 + px / 8;
  return SourcePixel{piece, *page, tile, tile % 16 * 8 + px % 8,
                     tile / 16 * 8 + py % 8};
}

std::optional<SourcePixel> PickPixel(const Figure& figure, int x, int y,
                                     const ColorIndexAt& color_at) {
  if (figure.pieces.empty())
    return SourcePixelAt(figure, x, y);
  std::optional<SourcePixel> covering;
  for (size_t i = 0; i < figure.pieces.size(); ++i) {
    const auto pixel = PiecePixelAt(figure, i, x, y);
    if (!pixel)
      continue;
    if (color_at(*pixel) != 0)
      return pixel;
    if (!covering)
      covering = pixel;
  }
  return covering;
}

std::optional<SourcePixel> StrokePixel(const Figure& figure, int x, int y,
                                       const std::string& palette,
                                       const ColorIndexAt& color_at) {
  if (figure.pieces.empty())
    return SourcePixelAt(figure, x, y);
  std::optional<SourcePixel> covering;
  for (size_t i = 0; i < figure.pieces.size(); ++i) {
    const auto pixel = PiecePixelAt(figure, i, x, y);
    if (!pixel)
      continue;
    const bool same_palette = figure.pieces[i].palette == palette;
    if (color_at(*pixel) != 0)
      return same_palette ? pixel : covering;
    if (same_palette && !covering)
      covering = pixel;
  }
  return covering;
}

std::set<int> PagesUsed(const Figure& figure) {
  std::set<int> pages;
  const auto add = [&](int page) {
    if (const auto resolved =
            ResolvePage(page, figure.active_page, figure.page_count))
      pages.insert(*resolved);
  };
  if (!figure.pieces.empty()) {
    for (const auto& piece : figure.pieces)
      add(piece.page);
    return pages;
  }
  for (const auto& cell : figure.cells) {
    if (cell.tile >= 0)
      add(cell.page);
  }
  return pages;
}

std::vector<Spot> SpotsUsingTile(const Figure& figure, int page, int tile) {
  std::vector<Spot> spots;
  const auto on_page = [&](int cell_page) {
    return ResolvePage(cell_page, figure.active_page, figure.page_count) ==
           page;
  };
  if (!figure.pieces.empty()) {
    for (size_t i = 0; i < figure.pieces.size(); ++i) {
      const auto& piece = figure.pieces[i];
      if (!on_page(piece.page))
        continue;
      for (int y = 0; y < piece.size; y += 8) {
        for (int x = 0; x < piece.size; x += 8) {
          const auto pixel = PiecePixelAt(figure, i, piece.x + x, piece.y + y);
          if (pixel && pixel->tile == tile)
            spots.push_back({i, piece.x + x, piece.y + y});
        }
      }
    }
    return spots;
  }
  const size_t count =
      std::min(figure.cells.size(),
               static_cast<size_t>(std::max(0, figure.cols * figure.rows)));
  for (size_t i = 0; i < count; ++i) {
    if (figure.cells[i].tile == tile && on_page(figure.cells[i].page)) {
      const int index = static_cast<int>(i);
      spots.push_back({i, index % figure.cols * 8, index / figure.cols * 8});
    }
  }
  return spots;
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
      other.pieces = pose.frames[f].pieces;
      other.cols = pose.width_tiles;
      other.rows = pose.height_tiles;
      other.active_page = figure.active_page;
      other.page_count = figure.page_count;
      if (SpotsUsingTile(other, page, tile).empty())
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
  const size_t here = SpotsUsingTile(figure, pixel.page, pixel.tile).size();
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
