#if defined(MACOS) && defined(YAZE_WITH_JSON) && defined(YAZE_HTTP_API_ENABLED)
#include <fcntl.h>
#include <unistd.h>

#include <iostream>
#include <set>

#include "app/editor/overworld/saved_build_preview.h"
#include "app/editor/system/session/project_build_workflow.h"
#include "app/editor/system/session/rom_lifecycle_manager.h"
#include "core/rom_settings.h"
int RenderInternalSavedPage(int argc, char** argv) try {
  if (argc != 9 || fcntl(9, F_GETFD) == -1) return 1;
  using namespace yaze;
  const int page = std::stoi(argv[2]);
  if (page < 128 || page >= 192 || std::to_string(page) != argv[2]) return 1;
  project::YazeProject project;
  if (!project.Open(argv[1]).ok()) return 2;
  core::RomSettings::Get().SetAddressOverrides(project.rom_address_overrides);
  core::FeatureFlags::get() = project.feature_flags;
  editor::SavedBuildPreview evidence;
  std::set<std::string> watched;
  auto verify = [&]() -> absl::Status {
    std::string source = argv[5];
    ASSIGN_OR_RETURN(auto context,
                     core::GetNativeSaveContext(source, project.filepath));
    ASSIGN_OR_RETURN(auto binding,
                     core::ComputeSourceArtifactFileSha256(context.path));
    editor::RomLifecycleManager lifecycle;
    ASSIGN_OR_RETURN(auto saved, lifecycle.CaptureSavedBuildInputIdentity(
                                     project, source, false));
    std::string output;
    if (project.lyra_build_request_file.empty()) {
      ASSIGN_OR_RETURN(output, editor::ResolveConfiguredProjectRunTargetPath(
                                   project, source));
    } else {
      std::vector<std::string> paths;
      ASSIGN_OR_RETURN(auto expanded,
                       project.ResolveExpandedBuildWithEvidence(source, &paths));
      if (!expanded || paths.empty())
        return absl::FailedPreconditionError("Missing Lyra Build evidence");
      output = *expanded;
      for (const auto& path : paths) {
        if (watched.insert(path).second && !evidence.Watch(path))
          return absl::FailedPreconditionError("Lyra Build evidence changed");
      }
    }
    std::error_code ec;
    if (binding != argv[7] || !saved.uses_native_receipt ||
        saved.fingerprint_sha256 != argv[4] || output != argv[6] ||
        std::filesystem::file_size(output, ec) != std::stoull(argv[8]) || ec)
      return absl::FailedPreconditionError("Saved Build changed");
    ASSIGN_OR_RETURN(auto hash, core::ComputeSourceArtifactFileSha256(output));
    if (hash != argv[3]) return absl::FailedPreconditionError("Output changed");
    return absl::OkStatus();
  };
  if (!verify().ok()) return 6;
  auto result = editor::RenderSavedBuildPage(project, page, argv[3]);
  if (!result.ok()) {
    std::cerr << result.status() << "\n";
    return 3;
  }
  if (!verify().ok()) return 7;
  if (!result->Unchanged() || !evidence.Unchanged()) return 4;
  for (auto& dep : result->dependencies) {
    if (watched.insert(dep.path.string()).second)
      evidence.dependencies.push_back(std::move(dep));
  }
  const auto meta = evidence.EncodeDependencies();
  auto out = fdopen(9, "wb");
  if (!out || fwrite(result->rgba.data(), 1, 1048576, out) != 1048576 ||
      fwrite(meta.data(), 1, meta.size(), out) != meta.size() || fclose(out))
    return 5;
  return 0;
} catch (...) {
  return 1;
}
#endif
