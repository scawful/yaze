#ifndef YAZE_APP_EDITOR_GRAPHICS_PAINTER_SHEET_STUDY_H_
#define YAZE_APP_EDITOR_GRAPHICS_PAINTER_SHEET_STUDY_H_

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/indexed_png.h"

namespace yaze::editor {
// A study points into a full reference image. Its rectangles are source
// pixels, never a catalog transfer, an allocation or an overworld placement.
struct SheetStudy {
  struct Window {
    std::string name, intent;
    int x, y, width, height;
  };
  // Keep identity separate from catalog asset IDs and palette allocations.
  std::string source_path, source_sha256;
  util::PngImage image;
  std::vector<Window> windows;
};

inline absl::StatusOr<SheetStudy> LoadSheetStudy(
    const std::filesystem::path& path) {
  namespace fs = std::filesystem;
  const auto invalid =
      absl::InvalidArgumentError("Check the reference sheet and its windows.");
  std::error_code ec;
  if (fs::file_size(path, ec) > 1024 * 1024 || ec)
    return invalid;
  std::ifstream stream(path);
  const auto doc = nlohmann::json::parse(stream, nullptr, false);
  if (!doc.is_object() || !doc.contains("source") ||
      !doc["source"].is_string() || !doc.contains("sha256") ||
      !doc["sha256"].is_string() || !doc.contains("windows") ||
      !doc["windows"].is_array() || doc["windows"].empty() ||
      doc["windows"].size() > 128)
    return invalid;
  const auto root = fs::canonical(path.parent_path() / "../../Tilesets", ec);
  if (ec)
    return invalid;
  const auto file =
      fs::canonical(path.parent_path() / doc["source"].get<std::string>(), ec);
  const auto relative = file.lexically_relative(root);
  if (ec || relative.empty() || *relative.begin() == ".." ||
      !fs::is_regular_file(file, ec) || ec ||
      fs::file_size(file, ec) > 32 * 1024 * 1024 || ec)
    return invalid;
  auto bytes = util::ReadBinaryFile(file.string());
  if (!bytes.ok())
    return bytes.status();
  if (core::ComputeSourceArtifactSha256(std::string_view(
          reinterpret_cast<const char*>(bytes->data()), bytes->size())) !=
      doc["sha256"].get<std::string>())
    return absl::FailedPreconditionError(
        "Reference sheet changed. Check the crop before use.");
  int w = 0, h = 0;
  if (!util::ReadPngHeaderSize(*bytes, w, h) || w < 1 || h < 1 || w > 4096 ||
      h > 4096)
    return invalid;
  auto decoded = util::DecodePng(*bytes);
  if (!decoded.ok())
    return decoded.status();
  if (decoded->indexed &&
      std::any_of(decoded->indices.begin(), decoded->indices.end(),
                  [&](uint8_t i) { return i >= decoded->palette.size(); }))
    return invalid;
  SheetStudy study;
  study.source_path = file.string();
  study.source_sha256 = doc["sha256"].get<std::string>();
  study.image = std::move(*decoded);
  for (const auto& window : doc["windows"]) {
    if (!window.is_object() || !window.contains("name") ||
        !window["name"].is_string() || !window.contains("intent") ||
        !window["intent"].is_string() || !window.contains("xywh"))
      return invalid;
    const auto& box = window["xywh"];
    if (!box.is_array() || box.size() != 4)
      return invalid;
    for (const auto& n : box)
      if (!n.is_number_integer() || n < 0 || n > 4096)
        return invalid;
    const int x = box[0], y = box[1], width = box[2], height = box[3];
    if (width < 1 || height < 1 || width > 256 || height > 256 ||
        x + width > w || y + height > h)
      return invalid;
    study.windows.push_back({window["name"].get<std::string>(),
                             window["intent"].get<std::string>(), x, y, width,
                             height});
  }
  return study;
}

inline constexpr char kStudyWindowDrag[] = "YAZE_PLAN_STUDY";
inline constexpr char kStudyPrefix[] = "study-window:";

inline std::string StudyWindowId(const SheetStudy& study,
                                 const SheetStudy::Window& window) {
  const auto identity = nlohmann::json::array(
      {study.source_path, study.source_sha256, window.name, window.x, window.y,
       window.width, window.height});
  return kStudyPrefix + core::ComputeSourceArtifactSha256(identity.dump());
}

inline std::string StudyCropId(const std::string& parent, int x, int y,
                               int width, int height) {
  const auto key = nlohmann::json::array({parent, x, y, width, height});
  return kStudyPrefix + core::ComputeSourceArtifactSha256(key.dump());
}

inline bool MatchesStudyWindow(const SheetStudy& study, std::string_view id,
                               int x, int y, int width, int height) {
  return std::count_if(study.windows.begin(), study.windows.end(),
                       [&](const SheetStudy::Window& w) {
                         if (width <= 0 || height <= 0 || x < w.x || y < w.y ||
                             width > w.width || height > w.height ||
                             x - w.x > w.width - width ||
                             y - w.y > w.height - height)
                           return false;
                         const auto parent = StudyWindowId(study, w);
                         if (w.width == width && w.height == height)
                           return parent == id;
                         return (x - w.x) % 16 == 0 && (y - w.y) % 16 == 0 &&
                                (width % 16 == 0 || x - w.x == w.width - width) &&
                                (height % 16 == 0 || y - w.y == w.height - height) &&
                                StudyCropId(parent, x, y, width, height) == id;
                       }) == 1;
}
}  // namespace yaze::editor
#endif  // YAZE_APP_EDITOR_GRAPHICS_PAINTER_SHEET_STUDY_H_
