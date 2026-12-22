#ifndef YAZE_SRC_CLI_HANDLERS_ROM_REVIEW_PROPOSAL_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_ROM_REVIEW_PROPOSAL_COMMANDS_H_

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"

namespace yaze::cli::handlers {

// Lists review board summaries from a directory or configured project.
class ReviewListCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "review-list"; }
  std::string GetUsage() const override {
    return "review-list (--project <file.yaze> | --dir <review_boards_dir>) "
           "[--status <waiting|current|superseded|stale|all>] "
           "[--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Prints full details, questions, media, and feedback history for one board.
class ReviewShowCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "review-show"; }
  std::string GetUsage() const override {
    return "review-show (--project <file.yaze> | --dir <review_boards_dir>) "
           "--id <board_id> [--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Reads a live room from the running editor without applying or saving edits.
class EditorRoomReadCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "editor-room-read"; }
  std::string GetUsage() const override {
    return "editor-room-read --room=<hex> --port=<editor-control-port> "
           "[--format=json]";
  }
  bool RequiresRom() const override { return false; }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room", "port"});
  }
  absl::Status Execute(Rom*, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Collects review board feedback entries newer than a timestamp or watermark
// file, optionally advancing the watermark atomically with --mark-seen.
class ReviewCollectCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "review-collect"; }
  std::string GetUsage() const override {
    return "review-collect (--project <file.yaze> | --dir <review_boards_dir>) "
           "[--since <iso>] [--state-file <path>] [--mark-seen] "
           "[--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Scans review boards and proposal packets into one unified sorted inbox list.
class ProposalListCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "proposal-list"; }
  std::string GetUsage() const override {
    return "proposal-list (--project <file.yaze> | --dir <proposals_dir> | "
           "--review-dir <review_boards_dir>) [--queue] [--waiting-only] "
           "[--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Validates a proposal packet (overworld live proposal, landing request, or
// plan agent update), stages it atomically into the proposals directory, and
// optionally offers live proposals to a running editor via HTTP editor control.
class ProposalOfferCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "proposal-offer"; }
  std::string GetUsage() const override {
    return "proposal-offer (--packet <file_or_packet_dir> | --private-rom "
           "<rom> --base-rom <rom>) "
           "[--project <file.yaze> | --proposals-dir <dir>] "
           "[--queue | --stage-only | --port <port>] [--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Transitions a queued proposal state (e.g. in_review, later, applied, landed)
// with optional optimistic SHA-256 checking and landed commit metadata.
class ProposalStateCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "proposal-state"; }
  std::string GetUsage() const override {
    return "proposal-state (--project <file.yaze> | --proposals-dir <dir>) "
           "--kind <kind> --id <id> --state <state> "
           "[--expected-sha256 <sha>] [--commit <sha>] [--note <text>] "
           "[--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

struct ProposalOpenLaunchSpec {
  std::string executable;
  std::vector<std::string> args;
  std::vector<std::pair<std::string, std::string>> env;
  bool background = true;
  bool single_instance = true;
};

struct ProposalOpenLaunchResult {
  bool launched = false;
  bool reused_running_instance = false;
  std::string method;
  std::string error;
};

// Opens a proposal packet or draft in a running yaze editor via HTTP editor
// control (`X-Yaze-Control: 1`), or falls back to single-instance background
// launch without focus stealing when editor control is unreachable.
class ProposalOpenCommandHandler : public resources::CommandHandler {
 public:
  using HttpPostFn = std::function<absl::StatusOr<std::string>(
      int port, const std::string& path, const std::string& json_body,
      const std::vector<std::pair<std::string, std::string>>& headers)>;
  using IsRunningFn = std::function<bool(const std::string& app_path)>;
  using LaunchFn =
      std::function<ProposalOpenLaunchResult(const ProposalOpenLaunchSpec&)>;

  ProposalOpenCommandHandler() = default;
  ProposalOpenCommandHandler(HttpPostFn http_post, IsRunningFn is_running,
                             LaunchFn launch)
      : http_post_(std::move(http_post)),
        is_running_(std::move(is_running)),
        launch_(std::move(launch)) {}

  std::string GetName() const override { return "proposal-open"; }
  std::string GetUsage() const override {
    return "proposal-open (--packet <file_or_packet_dir> | "
           "--proposal <file_or_packet_dir> | <path> | "
           "--id <queued_id> [--kind <kind>]) "
           "[--port <port>] [--project <file.yaze>] [--app-path <path>] "
           "[--no-launch] [--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

  static ProposalOpenLaunchSpec BuildBackgroundLaunchSpec(
      const std::string& app_path, const std::string& packet_path,
      const std::string& project_path = "");

 private:
  // Asks a running editor to open a queue entry by id. Never launches one.
  absl::Status OpenQueued(const resources::ArgumentParser& parser,
                          resources::OutputFormatter& formatter);

  HttpPostFn http_post_;
  IsRunningFn is_running_;
  LaunchFn launch_;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_ROM_REVIEW_PROPOSAL_COMMANDS_H_
