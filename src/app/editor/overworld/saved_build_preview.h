#pragma once
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "app/service/project_render_data.h"
#include "app/service/render_service.h"
#include "core/compiled_overworld_graphics.h"
#include "core/native_save_receipt.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "rom/page_tile16_admission.h"
#include "util/indexed_png.h"

namespace yaze::editor {

// Watch inexpensive metadata while visible. Selection and render each verify
// contents, including both native Save and published Build, when opening.
struct SavedBuildPreview {
  // macOS stat captures identity and both clocks in one lookup. A replacement
  // can preserve mtime and length, and an in-place edit can restore mtime.
  using Stamp = std::array<uint64_t, 7>;
  struct Dependency {
    std::filesystem::path path;
    Stamp stamp;
  };
  std::vector<Dependency> dependencies;
  std::vector<uint8_t> rgba;
  std::string output_sha;
  std::string descriptor;

  static bool ReadStamp(const std::filesystem::path& path, Stamp& out) {
    struct stat info {};
    if (::stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode))
      return false;
    out = {static_cast<uint64_t>(info.st_dev),
           static_cast<uint64_t>(info.st_ino),
           static_cast<uint64_t>(info.st_size),
           static_cast<uint64_t>(info.st_mtimespec.tv_sec),
           static_cast<uint64_t>(info.st_mtimespec.tv_nsec),
           static_cast<uint64_t>(info.st_ctimespec.tv_sec),
           static_cast<uint64_t>(info.st_ctimespec.tv_nsec)};
    return true;
  }

  bool Watch(const std::filesystem::path& path) {
    Stamp stamp;
    if (!ReadStamp(path, stamp)) return false;
    dependencies.push_back({path, stamp});
    return true;
  }

  bool Unchanged() const {
    Stamp current;
    for (const auto& file : dependencies) {
      if (!ReadStamp(file.path, current) || current != file.stamp)
        return false;
    }
    return true;
  }

  std::string EncodeDependencies() const {
    auto files = nlohmann::json::array();
    for (const auto& dep : dependencies)
      files.push_back({dep.path.string(), dep.stamp});
    return files.dump();
  }

  // Only accept the complete worker snapshot. A stale or malformed last row
  // must not leave the panel watching just the first few files.
  bool AcceptDependencies(const std::string& wire) {
    const auto files = nlohmann::json::parse(wire, nullptr, false);
    if (!files.is_array() || files.empty()) return false;
    SavedBuildPreview received;
    received.dependencies.reserve(files.size());
    for (const auto& row : files) {
      if (!row.is_array() || row.size() != 2 || !row[0].is_string() ||
          !row[1].is_array() || row[1].size() != Stamp{}.size())
        return false;
      const auto& path = row[0].get_ref<const std::string&>();
      if (path.find('\0') != std::string::npos || !received.Watch(path))
        return false;
      const auto& stamp = received.dependencies.back().stamp;
      for (size_t i = 0; i < stamp.size(); ++i) {
        if (!row[1][i].is_number_unsigned() ||
            row[1][i].get<uint64_t>() != stamp[i])
          return false;
      }
    }
    dependencies = std::move(received.dependencies);
    return true;
  }
};

inline absl::StatusOr<SavedBuildPreview> RenderSavedBuildPage(
    const project::YazeProject& project, int page,
    const std::string& expected) {
  if (page < 0x80 || page >= 0xC0 || project.build_target.empty())
    return absl::InvalidArgumentError("Select an expanded map with a Build");
  SavedBuildPreview snapshot;
  snapshot.descriptor = project.filepath;
  const auto base = project.GetAbsolutePath(project.rom_filename);
  const auto native = project.filepath + ".native-save.json";
  auto receipt =
      std::filesystem::u8path(project.GetAbsolutePath(project.build_target));
  receipt.replace_extension(".build.json");
  if (!snapshot.Watch(native) || !snapshot.Watch(project.filepath) ||
      !snapshot.Watch(base) || !snapshot.Watch(receipt))
    return absl::FailedPreconditionError("Save and Build this project first");
  std::ifstream stream(native);
  const auto doc = nlohmann::json::parse(stream, nullptr, false);
  if (!doc.contains("artifacts") || !doc["artifacts"].is_array())
    return absl::FailedPreconditionError("Missing native Save artifacts");
  for (const auto& artifact : doc["artifacts"]) {
    if (!artifact.contains("path") || !artifact["path"].is_string() ||
        !snapshot.Watch(artifact["path"].get<std::string>()))
      return absl::FailedPreconditionError("Missing saved project input");
  }
  RETURN_IF_ERROR(core::ReadVerifiedCommittedNativeSaveIdentity(
                      base, project.filepath, base)
                      .status());
  ASSIGN_OR_RETURN(auto build,
                   core::VerifyProjectBuildReceipt(
                       project, receipt, nullptr, 0,
                       core::BuildReceiptRoot::kProjectOrPublishedSnapshot));
  if (build.native_save_sha256.empty() || build.output_rom_sha256 != expected ||
      !snapshot.Watch(build.output_rom_path))
    return absl::FailedPreconditionError("Build no longer matches selection");
  for (const auto& path : build.publication_inputs) {
    if (!snapshot.Watch(path))
      return absl::FailedPreconditionError("Missing Build input");
  }
  snapshot.output_sha = expected;
  auto output = std::make_unique<Rom>();
  RETURN_IF_ERROR(output->LoadFromFile(build.output_rom_path));
  RETURN_IF_ERROR(
      core::CheckCompiledBuildBytes(build, output->data(), output->size()));
  ASSIGN_OR_RETURN(auto tables, core::ReadResidentGraphicsTables(build));
  ASSIGN_OR_RETURN(auto resident,
                   core::DecodeCompiledOverworldGraphics(
                       {output->data(), output->size()}, tables, page));
  if (resident.pages.empty())
    return absl::FailedPreconditionError("No resident terrain for this map");
  auto editable = std::make_unique<Rom>();
  RETURN_IF_ERROR(editable->LoadFromFile(base));
  rom::AdmitProjectExperimentalPageTile16(project, editable.get());
  if (core::ComputeSourceArtifactSha256(std::string_view(
          reinterpret_cast<const char*>(editable->data()), editable->size())) !=
      build.base_rom_sha256)
    return absl::FailedPreconditionError("Editable ROM changed during render");
  auto game = std::make_unique<zelda3::GameData>();
  RETURN_IF_ERROR(
      app::service::LoadProjectRenderGameData(*editable, &project, *game));
  app::service::OverworldRenderRequest req;
  req.screen_id = page;
  req.graphics_preview = std::move(resident.characters);
  req.graphics_display_overrides = std::move(resident.display);
  app::service::RenderService service(editable.get(), game.get());
  ASSIGN_OR_RETURN(auto result, service.RenderOverworldArea(req));
  ASSIGN_OR_RETURN(auto image, util::DecodePng(result.png_data));
  const int x = (page % 8 - result.parent_screen % 8) * 512;
  const int y = (page / 8 - result.parent_screen / 8) * 512;
  if (!result.graphics_preview || x < 0 || y < 0 || x + 512 > image.width ||
      y + 512 > image.height || image.indexed ||
      image.rgba.size() != size_t(image.width) * image.height * 4 ||
      !snapshot.Unchanged())
    return absl::FailedPreconditionError("Build changed or page unavailable");
  snapshot.rgba.resize(512 * 512 * 4);
  for (int row = 0; row < 512; ++row)
    std::copy_n(image.rgba.data() + ((y + row) * image.width + x) * 4, 512 * 4,
                snapshot.rgba.data() + row * 512 * 4);
  return snapshot;
}

}  // namespace yaze::editor
