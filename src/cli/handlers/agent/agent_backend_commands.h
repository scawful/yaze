#ifndef YAZE_CLI_HANDLERS_AGENT_AGENT_BACKEND_COMMANDS_H_
#define YAZE_CLI_HANDLERS_AGENT_AGENT_BACKEND_COMMANDS_H_

#include <string>
#include <vector>

#include "absl/status/status.h"
#include "cli/service/resources/command_handler.h"

namespace yaze::cli {

class AgentBackendsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "agent-backends"; }
  std::string GetUsage() const override {
    return "z3ed agent-backends [--probe=true] [--timeout-ms=400] "
           "[--lmstudio-url=URL] [--ollama-url=URL] [--llamacpp-url=URL] "
           "[--custom-url=URL] [--format=json|text]";
  }
  bool RequiresRom() const override { return false; }
  resources::CommandHandler::Descriptor Describe() const override;

 protected:
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class AgentAskCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "agent-ask"; }
  std::string GetUsage() const override {
    return "z3ed agent-ask --provider=<id|auto> --prompt=<text> "
           "[--model=MODEL] [--endpoint=URL] [--api-key-env=VAR] "
           "[--workdir=DIR] [--system=TEXT] [--timeout=SEC] "
           "[--format=json|text]";
  }
  bool RequiresRom() const override { return false; }
  resources::CommandHandler::Descriptor Describe() const override;

 protected:
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

void RegisterAgentBackendCommands();

// `args` starts at the subcommand (`backends` or `ask`).
absl::Status DispatchAgentSubcommand(const std::vector<std::string>& args,
                                     std::string* captured_output = nullptr);

}  // namespace yaze::cli

#endif  // YAZE_CLI_HANDLERS_AGENT_AGENT_BACKEND_COMMANDS_H_
