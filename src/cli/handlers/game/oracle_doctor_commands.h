#ifndef YAZE_CLI_HANDLERS_GAME_ORACLE_DOCTOR_COMMANDS_H_
#define YAZE_CLI_HANDLERS_GAME_ORACLE_DOCTOR_COMMANDS_H_

#include <string>
#include <vector>

#include "cli/handlers/tools/diagnostic_types.h"
#include "cli/service/resources/command_handler.h"
#include "nlohmann/json.hpp"

namespace yaze::cli::handlers {

struct FindingPartition {
  std::vector<DiagnosticFinding> new_findings;
  std::vector<DiagnosticFinding> baselined_findings;
  std::vector<nlohmann::json> resolved_findings;
};

// Split current findings by the baseline's finding_key values.
FindingPartition PartitionAgainstBaseline(
    const std::vector<DiagnosticFinding>& current,
    const std::vector<nlohmann::json>& baseline_findings);

int CountBlockingFindings(const std::vector<DiagnosticFinding>& findings,
                          bool strict);

class OracleDoctorCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "oracle-doctor"; }
  std::string GetUsage() const override {
    return "oracle-doctor (--rom <path> | --project <path.yazeproj>) "
           "[--profile fast|beta|full] [--mode auto|base|built] "
           "[--baseline <json>] [--write-baseline <json>] "
           "[--code-folder <dir>] [--report <json>] [--strict] "
           "[--format json|text]";
  }
  std::string GetOutputTitle() const override { return "Oracle Doctor"; }
  bool RequiresRom() const override { return false; }

  Descriptor Describe() const override {
    Descriptor descriptor;
    descriptor.display_name = "oracle-doctor";
    descriptor.summary =
        "Run the Oracle validation suite and ratchet findings against a "
        "baseline.";
    return descriptor;
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_CLI_HANDLERS_GAME_ORACLE_DOCTOR_COMMANDS_H_
