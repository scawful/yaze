#ifndef YAZE_SRC_CLI_HANDLERS_PROJECT_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_PROJECT_COMMANDS_H_

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {
namespace handlers {

class ProjectAdoptNativeOverworldCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "project-adopt-native-overworld";
  }
  std::string GetUsage() const override {
    return "project-adopt-native-overworld --project <path> "
           "--candidate <complete.sfc> --import-receipt <receipt.json> "
           "--expect-project-sha256 <hash> [--write] "
           "[--code-folder <staged-source> --build-command <command> "
           "--build-target <output.sfc> --asm-entry <entry.asm> "
           "--hack-manifest <matching-manifest.json>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class ProjectAdoptRomCommandHandler : public resources::CommandHandler {
 public:
  struct RollbackCopy {
    std::filesystem::path target_path;
    std::string contents;
    size_t expected_size = 0;
    std::string expected_sha256;
    // Optional digest recorded right after our write so rollback refuses to
    // clobber a concurrent external edit made before rollback runs.
    std::optional<size_t> post_write_size;
    std::optional<std::string> post_write_sha256;
  };

  static absl::StatusOr<RollbackCopy> CaptureRollbackCopy(
      const std::filesystem::path& path);
  static absl::Status RecordPostWriteIdentity(RollbackCopy* copy);
  static absl::Status VerifyRollbackCopy(const RollbackCopy& copy);
  static absl::Status RestoreVerifiedRollbackCopy(const RollbackCopy& copy);

  // Test seam: overrides the adoption ledger append step when set.
  // Production leaves this empty and uses the standard atomic ledger append.
  using LedgerAppendHook =
      std::function<absl::Status(const std::filesystem::path& ledger_path,
                                 const std::string& record_json)>;
  void SetLedgerAppendHookForTest(LedgerAppendHook hook) {
    ledger_append_hook_for_test_ = std::move(hook);
  }

  std::string GetName() const override { return "project-adopt-rom"; }
  std::string GetUsage() const override {
    return "project-adopt-rom --project <path> --rom <path> "
           "[--old-sha256 <64-hex>] [--reason <text>] [--dry-run] "
           "[--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

 private:
  LedgerAppendHook ledger_append_hook_for_test_;
};

/**
 * @brief Command handler for initializing new projects
 */
class ProjectInitCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "project-init"; }
  std::string GetDescription() const { return "Initialize a new Yaze project"; }
  std::string GetUsage() const { return "project-init --project_name <name>"; }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"project_name"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Command handler for building projects
 */
class ProjectBuildCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const { return "project-build"; }
  std::string GetDescription() const { return "Build a Yaze project"; }
  std::string GetUsage() const { return "project-build"; }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return absl::OkStatus();
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_PROJECT_COMMANDS_H_
