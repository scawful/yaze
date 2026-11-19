#include "cli/handlers/agent_command_registration.h"

#include "absl/status/status.h"

#ifndef __EMSCRIPTEN__
#include "cli/handlers/agent/agent_backend_commands.h"
#endif

namespace yaze {
namespace cli {
namespace handlers {

void RegisterAgentCommandHandlers() {
#ifndef __EMSCRIPTEN__
  RegisterAgentBackendCommands();
#endif
}

absl::Status HandleAgentCommand(const std::vector<std::string>& args) {
#ifndef __EMSCRIPTEN__
  return DispatchAgentSubcommand(args);
#else
  (void)args;
  return absl::UnimplementedError(
      "Agent backends are unavailable in the browser build.");
#endif
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
