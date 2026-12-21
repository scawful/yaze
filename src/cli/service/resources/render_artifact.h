#ifndef YAZE_CLI_SERVICE_RESOURCES_RENDER_ARTIFACT_H_
#define YAZE_CLI_SERVICE_RESOURCES_RENDER_ARTIFACT_H_

#include <filesystem>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "cli/service/resources/command_handler.h"
#include "core/compiled_build_receipt.h"
#include "core/project.h"
#include "util/macro.h"

namespace yaze::cli::resources {

// Keep image and contact reviews tied to the same Build and native Save.
// The caller owns the containing object and the tool-specific evidence.
inline void AddVerifiedBuildFields(OutputFormatter& formatter,
                                   const core::CompiledBuildIdentity& build) {
  formatter.AddField("receipt", build.receipt_path);
  formatter.AddField("receipt_sha256", build.receipt_sha256);
  formatter.AddField("state", build.state);
  formatter.AddField("base_rom_sha256", build.base_rom_sha256);
  formatter.AddField("output_rom_sha256", build.output_rom_sha256);
  formatter.AddField("output_manifest_sha256", build.manifest_sha256);
  if (build.native_save_sha256.empty()) {
    formatter.AddField("project_metadata", "current_descriptor");
  } else {
    formatter.AddField("project_metadata", "published_native_save");
    formatter.AddField("native_save_sha256", build.native_save_sha256);
  }
  formatter.AddField("source_tree_rehashed", false);
}

// Check at path resolution and again just before creating the artifact.
// A published Build may include both the selected output and a retained copy.
inline absl::Status CheckRenderArtifact(absl::string_view flag,
                                        const std::filesystem::path& output,
                                        const CommandInvocationContext& context,
                                        const project::YazeProject* project) {
  RETURN_IF_ERROR(RejectArtifactRomAliases(flag, output, context));
  if (const auto* baseline = context.baseline_proof; baseline != nullptr) {
    if (!project) {
      return absl::FailedPreconditionError(
          "A --baseline-of render requires its authoring project");
    }
    for (const auto& input : {project->filepath, baseline->baseline_path}) {
      if (input.empty())
        continue;
      ASSIGN_OR_RETURN(
          const bool aliases,
          PathsAlias(output, std::filesystem::path(
                                 reinterpret_cast<const char8_t*>(input.data()),
                                 reinterpret_cast<const char8_t*>(
                                     input.data() + input.size()))));
      if (aliases) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "%s aliases a --baseline-of input: %s", flag, input));
      }
    }
  }
  const auto* build = context.compiled_build;
  if (!build) {
    return absl::OkStatus();
  }
  if (!project) {
    return absl::FailedPreconditionError(
        "A compiled render requires its authoring project");
  }
  // The user can inspect a copy of the cartridge. Protect both the copy
  // and the original build and authoring inputs from an output alias.
  auto inputs = build->publication_inputs;
  inputs.insert(inputs.end(),
                {project->filepath, build->receipt_path, build->base_rom_path,
                 build->output_rom_path, build->manifest_path});
  for (const auto& input : inputs) {
    if (input.empty())
      continue;
    ASSIGN_OR_RETURN(const bool aliases,
                     PathsAlias(output, std::filesystem::u8path(input)));
    if (aliases) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s aliases a compiled build input: %s", flag, input));
    }
  }
  return absl::OkStatus();
}
}  // namespace yaze::cli::resources

#endif  // YAZE_CLI_SERVICE_RESOURCES_RENDER_ARTIFACT_H_
