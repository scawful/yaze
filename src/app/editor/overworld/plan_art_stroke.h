#ifndef YAZE_APP_EDITOR_OVERWORLD_PLAN_ART_STROKE_H_
#define YAZE_APP_EDITOR_OVERWORLD_PLAN_ART_STROKE_H_

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>
#include <vector>

namespace yaze::editor::plan_art {

// Anchor the stamp grid at mouse-down, independently of the map's origin.
// A stroke never wraps across the seam into a different graphics bank.
class Stroke {
 public:
  Stroke(int page, int x, int y, int w, int h)
      : page_(page), x_(x), y_(y), w_(w), h_(h) {}
  int page() const { return page_; }
  const auto& stamps() const { return stamps_; }

  bool Sample(int page, int x, int y) {
    if (page != page_ || x < 0 || y < 0 || x >= 32 || y >= 32 || w_ <= 0 ||
        h_ <= 0 || w_ > 32 || h_ > 32 || x_ < 0 || y_ < 0 || x_ + w_ > 32 ||
        y_ + h_ > 32)
      return false;
    const int u = (x - x_) / w_, v = (y - y_) / h_;
    if (x_ + (u + 1) * w_ > 32 || y_ + (v + 1) * h_ > 32)
      return false;
    const int dx = u - last_u_, dy = v - last_v_;
    const int steps = std::max({1, std::abs(dx), std::abs(dy)});
    for (int i = 0; i <= steps; ++i) {
      const int a = std::lround(last_u_ + double(i * dx) / steps);
      const int b = std::lround(last_v_ + double(i * dy) / steps);
      const std::pair<int, int> point{x_ + a * w_, y_ + b * h_};
      if (seen_.insert(point).second)
        stamps_.push_back(point);
    }
    last_u_ = u;
    last_v_ = v;
    return true;
  }

 private:
  int page_, x_, y_, w_, h_;
  int last_u_ = 0, last_v_ = 0;
  std::set<std::pair<int, int>> seen_;
  std::vector<std::pair<int, int>> stamps_;
};

}  // namespace yaze::editor::plan_art
#endif  // YAZE_APP_EDITOR_OVERWORLD_PLAN_ART_STROKE_H_
