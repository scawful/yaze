#pragma once

#include <chrono>
#include <string>

#include "core/project.h"

namespace yaze::editor {
struct MinishPainterRequest {
  const project::YazeProject* owner = nullptr;
  std::string path;
  int page = -1;
  std::chrono::steady_clock::time_point expires{};
};
inline MinishPainterRequest& PendingMinishPainter() {
  static MinishPainterRequest request;
  return request;
}
inline bool IsMinishPainterProject(const project::YazeProject& p) {
  return p.project_opened() &&
         p.format == project::ProjectFormat::kYazeNative &&
         p.IsOracleCompatible();
}
inline bool RequestMinishPainterArt(const project::YazeProject& p, int page) {
  auto& request = PendingMinishPainter();
  request = {};
  if (page < 0xC0 || page > 0xCF || !IsMinishPainterProject(p))
    return false;
  request = {&p, p.filepath, page,
             std::chrono::steady_clock::now() + std::chrono::seconds(5)};
  return true;
}
inline int TakeMinishPainterRequest(const project::YazeProject& p) {
  auto& request = PendingMinishPainter();
  if (request.owner != &p)
    return -1;
  const int page = request.path == p.filepath && IsMinishPainterProject(p) &&
                           std::chrono::steady_clock::now() <= request.expires
                       ? request.page
                       : -1;
  request = {};
  return page;
}
}  // namespace yaze::editor
