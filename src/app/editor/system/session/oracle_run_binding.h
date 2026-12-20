#ifndef YAZE_APP_EDITOR_SYSTEM_SESSION_ORACLE_RUN_BINDING_H_
#define YAZE_APP_EDITOR_SYSTEM_SESSION_ORACLE_RUN_BINDING_H_

#include <cstdlib>
#include <filesystem>
#include "absl/status/status.h"
#include "core/project.h"

namespace yaze::editor::oracle_run {
inline bool Enabled(const project::YazeProject& project) {
  const char* bundle = std::getenv("ORACLE_BUNDLE");
  const char* context = std::getenv("YAZE_ORACLE_BETA_CONTEXT");
  if (!bundle || !*bundle || !context || !*context)
    return false;
  const std::filesystem::path root(bundle);
  return root.is_absolute() && project.project_opened() &&
         root / "project.yaze" == project.filepath &&
         root / ".workspace/yaze/oracle-beta-context.json" == context &&
         project.build_script.find("dev_project_build.py") !=
             std::string::npos &&
         project.run_script.empty() &&
         project.lyra_build_request_file.empty() &&
         project.GetAbsolutePath(project.rom_filename) == root / "rom" &&
         project.GetAbsolutePath(project.code_folder) ==
             root / "compiler-source" &&
         project.GetAbsolutePath(project.build_target) ==
             root / "source-native/Roms/oos168x.sfc";
}
absl::Status CheckReceipt(const project::YazeProject& project,
                          const std::string& target, std::string* output_hash,
                          bool* reconciled);
}  // namespace yaze::editor::oracle_run
#endif
