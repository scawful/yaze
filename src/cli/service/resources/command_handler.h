#ifndef YAZE_SRC_CLI_SERVICE_RESOURCES_COMMAND_HANDLER_H_
#define YAZE_SRC_CLI_SERVICE_RESOURCES_COMMAND_HANDLER_H_

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "cli/service/resources/command_context.h"
#include "core/asar_wrapper.h"  // For AsarWrapper
#include "core/compiled_build_receipt.h"
#include "core/project.h"  // For YazeProject
#include "rom/rom.h"

namespace yaze {
namespace cli {
namespace resources {

struct RenderBaselinePcRange {
  uint32_t begin = 0;  // Inclusive headerless PC offset.
  uint32_t end = 0;    // Exclusive headerless PC offset.
};

// Proof emitted when --baseline-of verifies a read-only private draft clone
// against the project's expected saved ROM.
struct RenderBaselineProof {
  std::string baseline_path;
  std::string baseline_sha256;
  std::string draft_sha256;
  std::string scope = "room_sprites";
  int room_id = 0;
  uint32_t changed_bytes = 0;
  std::vector<RenderBaselinePcRange> allowed_ranges;
  const Rom* baseline_rom = nullptr;
};

// Immutable ROM path identity captured for one CommandHandler::Run invocation.
// The source path remains the caller's ROM when sandbox mode swaps the active
// path to a command-local copy.
struct CommandInvocationContext {
  std::optional<std::filesystem::path> source_rom_path;
  std::optional<std::filesystem::path> active_rom_path;
  bool sandbox_enabled = false;
  // Set when --compiled-build-receipt authenticated the active ROM as the
  // compiled output of the --project-context project.
  const core::CompiledBuildIdentity* compiled_build = nullptr;
  // Set when --baseline-of proved the active draft ROM differs from a saved
  // ROM matching project expected_hash only in the requested room's sprites.
  const RenderBaselineProof* baseline_proof = nullptr;
};

// Proves `draft_rom` differs from `baseline_rom` only in `room_id`'s sprite
// stream bytes (or its 2-byte sprite pointer slot + relocated stream on a
// copy-on-write sprite save) while `baseline_rom` matches `project`'s
// expected_hash. Fails closed on any mismatch or unauthorized byte diff.
absl::StatusOr<RenderBaselineProof> VerifyRenderDraftBaseline(
    const Rom& draft_rom, const Rom& baseline_rom,
    const std::string& baseline_path, const project::YazeProject& project,
    int room_id);

// Resolve an artifact destination once and reject aliases of either ROM used
// by the invocation, including the original source when sandboxing is enabled.
absl::StatusOr<std::filesystem::path> ResolveStableArtifactPath(
    const std::filesystem::path& path);
absl::StatusOr<bool> PathsAlias(const std::filesystem::path& lhs,
                                const std::filesystem::path& rhs);
absl::Status RejectArtifactRomAliases(
    absl::string_view option_name, const std::filesystem::path& artifact_path,
    const CommandInvocationContext& invocation_context);

/**
 * @class CommandHandler
 * @brief Base class for CLI command handlers
 *
 * Provides a consistent structure for implementing CLI commands with:
 * - Automatic argument parsing
 * - ROM context management
 * - Output formatting
 * - Error handling
 *
 * Example usage:
 * ```cpp
 * class MyCommandHandler : public CommandHandler {
 *  protected:
 *   absl::Status ValidateArgs(const ArgumentParser& parser) override {
 *     return parser.RequireArgs({"required_arg"});
 *   }
 *
 *   absl::Status Execute(Rom* rom, const ArgumentParser& parser,
 *                        OutputFormatter& formatter) override {
 *     auto value = parser.GetString("required_arg").value();
 *     // ... business logic ...
 *     formatter.AddField("result", value);
 *     return absl::OkStatus();
 *   }
 * };
 * ```
 */
class CommandHandler {
 public:
  virtual ~CommandHandler() = default;

  struct DescriptorEntry {
    std::string name;
    std::string description;
    std::string todo_reference;
  };

  struct Descriptor {
    std::string display_name;
    std::string summary;
    std::string todo_reference;
    std::vector<DescriptorEntry> entries;
  };

  /**
   * @brief Execute the command
   *
   * This is the main entry point that orchestrates:
   * 1. Argument parsing
   * 2. Validation
   * 3. Context setup
   * 4. Business logic execution
   * 5. Output formatting
   */
  absl::Status Run(const std::vector<std::string>& args, Rom* rom_context,
                   std::string* captured_output = nullptr);

  /**
   * @brief Get the command name
   *
   * Override this to provide a unique identifier for the command.
   * This is used for command registration and lookup.
   */
  virtual std::string GetName() const = 0;

  /**
   * @brief Provide metadata for TUI/help summaries.
   */
  virtual Descriptor Describe() const;

  /**
   * @brief Get the command usage string
   */
  virtual std::string GetUsage() const = 0;

  /**
   * @brief Check if the command requires a loaded ROM
   *
   * Override to return false if ROM is not needed (e.g., filesystem tools).
   */
  virtual bool RequiresRom() const { return true; }

  /**
   * @brief Check if the command requires a loaded ROM for parsed arguments.
   */
  virtual bool RequiresRomForArgs(const ArgumentParser& /*parser*/) const {
    return RequiresRom();
  }

  /**
   * @brief Whether the command accepts a ROM if supplied but can run without one.
   */
  virtual bool OptionalRom() const { return false; }

  /**
   * @brief Check if the command requires ROM labels
   *
   * Override to return false if labels are not needed.
   */
  virtual bool RequiresLabels() const { return false; }

  /**
   * @brief Whether --compiled-build-receipt may select a compiled ROM.
   *
   * Only read-only handlers may return true: the active ROM stays read-only
   * and --write/--sandbox are refused with the receipt.
   */
  virtual bool AcceptsCompiledBuildReceipt() const { return false; }

  /**
   * @brief Whether --baseline-of may admit a private draft clone for preview.
   *
   * Only read-only room renderers may return true: the active ROM stays
   * read-only and --write/--sandbox/--compiled-build-receipt are refused.
   */
  virtual bool AcceptsBaselineOf() const { return false; }

  /**
   * @brief Set the YazeProject context.
   * Binds the loaded project for inspection metadata and write policy checks.
   */
  virtual void SetProjectContext(project::YazeProject* project) {
    project_ = project;
  }

  /**
   * @brief Set the AsarWrapper context.
   * Default implementation does nothing, override if tool needs Asar access.
   */
  virtual void SetAsarWrapper(core::AsarWrapper* asar_wrapper) {
    asar_wrapper_ = asar_wrapper;
  }

  /**
   * @brief Set the ROM context for tools that need ROM access.
   * Default implementation stores the ROM pointer for subclass use.
   */
  virtual void SetRomContext(Rom* rom) { rom_ = rom; }

  /**
   * @brief Optional Asar symbol table for assembly-aware tools.
   */
  virtual void SetAssemblySymbolTable(
      const std::map<std::string, core::AsarSymbol>* table) {
    assembly_symbol_table_ = table;
  }

  /**
   * @brief Set the SymbolProvider context.
   */
  virtual void SetSymbolProvider(emu::debug::SymbolProvider* provider) {
    symbol_provider_ = provider;
  }

 protected:
  /**
   * @brief Validate command arguments
   */
  virtual absl::Status ValidateArgs(const ArgumentParser& parser) = 0;

  /**
   * @brief Execute the command business logic
   *
   * Override this to implement command-specific functionality.
   * The ROM is guaranteed to be loaded and labels initialized.
   */
  virtual absl::Status Execute(Rom* rom, const ArgumentParser& parser,
                               OutputFormatter& formatter) = 0;

  /**
   * @brief Execute with immutable, invocation-scoped ROM path identity.
   *
   * Handlers that protect filesystem outputs from aliasing a source or
   * sandbox ROM can override this hook. Existing handlers continue through
   * Execute() without carrying mutable state on singleton handler instances.
   */
  virtual absl::Status ExecuteWithContext(
      Rom* rom, const ArgumentParser& parser, OutputFormatter& formatter,
      const CommandInvocationContext& invocation_context) {
    return Execute(rom, parser, formatter);
  }

  /**
   * @brief Get the default output format ("json" or "text")
   */
  virtual std::string GetDefaultFormat() const { return "json"; }

  /**
   * @brief Whether boolean `--json` flag selects JSON output format.
   */
  virtual bool SupportsJsonFlag() const { return false; }

  /**
   * @brief Get the output title for formatting
   */
  virtual std::string GetOutputTitle() const { return "Result"; }

  Rom* rom_ = nullptr;
  emu::debug::SymbolProvider* symbol_provider_ = nullptr;
  project::YazeProject* project_ = nullptr;
  core::AsarWrapper* asar_wrapper_ = nullptr;
  const std::map<std::string, core::AsarSymbol>* assembly_symbol_table_ =
      nullptr;
};

/**
 * @brief Helper macro for creating simple command handlers
 *
 * Usage:
 * ```cpp
 * DEFINE_COMMAND_HANDLER(ResourceList,
 *   "agent resource-list --type <type> [--format <table|json>]",
 *   { return parser.RequireArgs({"type"}); },
 *   {
 *     auto type = parser.GetString("type").value();
 *     ResourceContextBuilder builder(rom);
 *     auto labels = builder.GetLabels(type);
 *     for (const auto& [key, value] : *labels) {
 *       formatter.AddField(key, value);
 *     }
 *     return absl::OkStatus();
 *   }
 * )
 * ```
 */
#define DEFINE_COMMAND_HANDLER(name, usage_str, validate_body, execute_body) \
  class name##CommandHandler : public CommandHandler {                       \
   public:                                                                   \
    std::string GetName() const override { return #name; }                   \
    std::string GetUsage() const override { return usage_str; }              \
                                                                             \
   protected:                                                                \
    absl::Status ValidateArgs(const ArgumentParser& parser) override         \
        validate_body absl::Status                                           \
        Execute(Rom* rom, const ArgumentParser& parser,                      \
                OutputFormatter& formatter) override execute_body            \
  };

}  // namespace resources
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_SERVICE_RESOURCES_COMMAND_HANDLER_H_
