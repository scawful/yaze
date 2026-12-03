#ifndef YAZE_SRC_CLI_HANDLERS_GAME_PLAYTEST_REPORT_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_PLAYTEST_REPORT_COMMANDS_H_

#include <string>

#include "cli/service/resources/command_handler.h"

namespace yaze::cli::handlers {

// Reads an `oos.playtest_report.v1` file (the place-keyed export of the Oracle
// playtest store) and answers per-place questions without a ROM.
//
// Usage:
//   playtest-report --report <json> [--metric <name>] [--top <n>]
//       [--scope room|area] [--rom-sha <sha256>]
//   playtest-report --report <json> --scope room|area --id <hex>
//
// The first form lists the worst places for a metric (default: deaths, 10);
// the second is the card for one room or area: every metric, the lines the
// Room Matrix tooltip shows, tester markers and the folded risk heat.
// --rom-sha adds `rom_match` so a stale report is visible. Read-only.
class PlaytestReportCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "playtest-report"; }
  std::string GetDescription() const {
    return "Playtest hotspots and per-room cards from the Oracle playtest "
           "store export (deaths, lag, tripwires, survey failures)";
  }
  std::string GetUsage() const override {
    return "playtest-report --report <json> [--metric <name>] [--top <n>] "
           "[--scope room|area] [--id <hex>] [--rom-sha <sha256>]";
  }
  bool RequiresRom() const override { return false; }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Playtest Report"; }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_PLAYTEST_REPORT_COMMANDS_H_
