#include "cli/handlers/agent_command_registration.h"

#include "absl/status/status.h"

namespace yaze {
namespace cli {
namespace handlers {

void RegisterAgentCommandHandlers() {}

absl::Status HandleAgentCommand(const std::vector<std::string>&) {
  return absl::UnimplementedError(
      "In-app z3ed agent chat was removed. ROM commands stay on z3ed; "
      "external CLIs run through SubprocessRunner.");
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
