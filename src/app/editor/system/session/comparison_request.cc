#if defined(MACOS) && defined(YAZE_WITH_JSON) && defined(YAZE_HTTP_API_ENABLED)
#include <fstream>
#include <nlohmann/json.hpp>

#include "app/editor/system/session/project_manager.h"
#include "app/editor/system/session/rom_lifecycle_manager.h"
#include "core/native_save_receipt.h"
#include "core/source_artifact_publisher.h"
#include "util/macro.h"
namespace yaze::editor {
absl::StatusOr<ProjectManager::ComparisonRequest>
ProjectManager::CaptureComparisonRequest(const ProjectRunPrepareInputs& inputs,
                                         int map) {
  if (rom_lifecycle_ == nullptr) {
    return absl::FailedPreconditionError("Run workflow is not initialized");
  }
  if (!inputs.origin_session_active) {
    return absl::FailedPreconditionError(
        "Run requires the originating project session to be active");
  }
  if (inputs.project == nullptr) {
    return absl::FailedPreconditionError("No project context for run");
  }
  if (inputs.build_running_for_origin) {
    return absl::FailedPreconditionError(
        "Wait for the active project build to finish before running");
  }
  if (inputs.validate_readiness) {
    RETURN_IF_ERROR(inputs.validate_readiness());
  }
  RETURN_IF_ERROR(
      rom_lifecycle_->ValidateActiveProjectOrigin(inputs.origin_session_id));

  const project::YazeProject& project = *inputs.project;
  if (inputs.native_save_completion_pending ||
      inputs.editing_source_path.empty())
    return absl::FailedPreconditionError("Finish native Save first");
  ComparisonRequest request{};
  request.map = map;
  request.descriptor = project.filepath;
  request.source = inputs.editing_source_path;
  ASSIGN_OR_RETURN(const auto context, core::GetNativeSaveContext(
                                           request.source, request.descriptor));
  ASSIGN_OR_RETURN(request.binding,
                   core::ComputeSourceArtifactFileSha256(context.path));
  if (!project.lyra_build_request_file.empty()) {
    // Preserve external expanded-receipt adoption through its existing gate.
    ASSIGN_OR_RETURN(auto verified, ValidateProjectRunSelection(inputs));
    request.target = verified.absolute_path;
    request.sha = verified.sha256;
    request.attempt = verified.build_attempt_id;
    request.size = verified.size_bytes;
    request.fingerprint = verified.saved_input.fingerprint_sha256;
    return request;
  }
  ASSIGN_OR_RETURN(request.target, ResolveConfiguredProjectRunTargetPath(
                                       project, request.source));
  auto last =
      GetLastBuildResultForOwner(inputs.origin_session_id, project.filepath);
  auto reject =
      absl::FailedPreconditionError("Save and Build before comparing");
  // Cheap rejection only. The worker still verifies all saved artifacts.
  std::ifstream stream(context.path);
  if (!stream) return reject;
  const auto pointer = nlohmann::json::parse(stream, nullptr, false);
  if (!pointer.is_object() || !pointer.contains("state") ||
      pointer.at("state") != "committed" || !pointer.contains("native_commit"))
    return reject;
  const auto& commit = pointer.at("native_commit");
  auto matches = [&](const ProjectSavedInputIdentity& saved) {
    return saved.uses_native_receipt && saved.native_generation != 0 &&
           !saved.native_operation_id.empty() && commit.is_object() &&
           commit.contains("generation") &&
           commit.at("generation").is_number_unsigned() &&
           commit.at("generation") == saved.native_generation &&
           commit.contains("operation_id") &&
           commit.at("operation_id") == saved.native_operation_id;
  };
  if (last) {
    if (!last->run_eligible ||
        last->terminal_state != ProjectBuildTerminalState::kSucceeded ||
        last->output_path != request.target || !matches(last->saved_input))
      return reject;
    request.sha = last->output_sha256;
    request.size = last->output_size;
    request.attempt = last->attempt_id;
    request.fingerprint = last->saved_input.fingerprint_sha256;
  } else {
    auto record = ReadProjectBuildRecord(project.filepath, request.source);
    if (!record || record->output_path != request.target ||
        !matches(record->saved_input))
      return reject;
    request.sha = record->output_sha256;
    request.size = record->output_size;
    request.fingerprint = record->saved_input.fingerprint_sha256;
  }
  if (!request.size || request.sha.empty() || request.fingerprint.empty())
    return reject;
  return request;
}
}  // namespace yaze::editor
#endif
