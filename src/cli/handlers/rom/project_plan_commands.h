#ifndef YAZE_SRC_CLI_HANDLERS_ROM_PROJECT_PLAN_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_ROM_PROJECT_PLAN_COMMANDS_H_

#include "cli/service/resources/command_handler.h"

namespace yaze::cli::handlers {

// Prints a yaze.plan/1 file's SHA-256, stable entry IDs and agent status, so
// an agent can key a "yaze.plan.agent_update/1" document to the bytes it read.
class PlanReadCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "plan-read"; }
  std::string GetUsage() const override {
    return "plan-read (--plan <plan.json> | --project <file.yaze>) "
           "[--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Checks, diffs and applies an agent update to the plan's "agent_status"
// section through the shared source-CAS publisher. Human plan fields are never
// written. A stale base_sha256 is refused before anything is written.
class PlanAgentApplyCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "plan-agent-apply"; }
  std::string GetUsage() const override {
    return "plan-agent-apply (--plan <plan.json> | --project <file.yaze>) "
           "--update <update.json> [--dry-run] [--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Prints a complete operational planning snapshot (goal, active milestone,
// plan counts, queue breakdown, active locks, review boards, pending proposals,
// and validation summary).
class PlanStatusCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "plan-status"; }
  std::string GetUsage() const override {
    return "plan-status (--project <file.yaze> | --plan <plan.json>) "
           "[--work <query|all>] [--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Lists and filters rows from a project's Markdown task/work queue ledger.
class PlanQueueCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "plan-queue"; }
  std::string GetUsage() const override {
    return "plan-queue (--project <file.yaze> | --queue <queue.md>) "
           "[--status <filter>] [--owner <substr>] [--limit <n>] "
           "[--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Lists plan design decisions filtered by status (open | decided | dropped |
// all).
class PlanDecisionsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "plan-decisions"; }
  std::string GetUsage() const override {
    return "plan-decisions (--project <file.yaze> | --plan <plan.json>) "
           "[--status <open|decided|dropped|all>] [--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Lists route steps filtered by group/kind with attached items and agent_status
// observations.
class PlanRouteCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "plan-route"; }
  std::string GetUsage() const override {
    return "plan-route (--project <file.yaze> | --plan <plan.json>) "
           "[--group <name>] [--kind <kind>] [--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Validates a yaze.plan/1 file and (when --project is given) configured
// optional planning sidecar paths.
class PlanValidateCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "plan-validate"; }
  std::string GetUsage() const override {
    return "plan-validate (--project <file.yaze> | --plan <plan.json>) "
           "[--strict] [--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_ROM_PROJECT_PLAN_COMMANDS_H_
