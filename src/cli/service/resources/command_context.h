#ifndef YAZE_SRC_CLI_SERVICE_RESOURCES_COMMAND_CONTEXT_H_
#define YAZE_SRC_CLI_SERVICE_RESOURCES_COMMAND_CONTEXT_H_

#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/emu/debug/symbol_provider.h"
#include "core/features.h"
#include "core/project.h"
#include "rom/rom.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/resource_labels.h"

namespace yaze {
namespace cli {
namespace resources {

/**
 * @class CommandContext
 * @brief Encapsulates common context for CLI command execution
 *
 * Provides unified ROM loading, argument parsing, and common options
 * management to reduce duplication across command handlers.
 */
class CommandContext {
 public:
  /**
   * @brief Configuration for command context
   */
  struct Config {
    std::optional<std::string> rom_path;
    std::optional<std::string> symbols_path;
    std::optional<std::string> project_context_path;
    bool ignore_legacy_tile_patterns = false;
    bool use_mock_rom = false;
    std::string format = "json";  // "json" or "text"
    bool verbose = false;

    // ROM context can be provided externally (e.g., from Agent class)
    Rom* external_rom_context = nullptr;
  };

  explicit CommandContext(const Config& config);
  ~CommandContext();

  /**
   * @brief Initialize the context and load ROM if needed
   */
  absl::Status Initialize();

  /**
   * @brief Initialize only project runtime context without requiring a ROM.
   */
  absl::Status InitializeProjectContextOnly();

  /**
   * @brief Get the ROM instance (loads if not already loaded)
   */
  absl::StatusOr<Rom*> GetRom();

  /**
   * @brief Get the SymbolProvider instance
   */
  emu::debug::SymbolProvider* GetSymbolProvider();

  /**
   * @brief Get the output format ("json" or "text")
   */
  const std::string& GetFormat() const { return config_.format; }

  /**
   * @brief Check if verbose mode is enabled
   */
  bool IsVerbose() const { return config_.verbose; }

  /**
   * @brief Ensure resource labels are loaded
   */
  absl::Status EnsureLabelsLoaded(Rom* rom);

  /**
   * @brief Returns loaded project context when --project-context was used.
   */
  project::YazeProject* GetProjectContext() {
    return loaded_project_.has_value() ? &loaded_project_.value() : nullptr;
  }

 private:
  absl::Status ApplyProjectRuntimeContext();
  void RestoreProjectRuntimeContext();

  Config config_;
  Rom rom_storage_;  // Owned ROM if loaded from file
  Rom* active_rom_ =
      nullptr;  // Points to either rom_storage_ or external_rom_context
  emu::debug::SymbolProvider symbol_provider_;
  std::optional<project::YazeProject> loaded_project_;
  std::optional<core::FeatureFlags::Flags> previous_feature_flags_;
  std::optional<core::RomAddressOverrides> previous_address_overrides_;
  std::optional<zelda3::ResourceLabelProvider::State> previous_label_state_;
  std::optional<zelda3::CustomObjectManager::State>
      previous_custom_object_state_;
  bool project_runtime_applied_ = false;
  bool initialized_ = false;
};

/**
 * @class ArgumentParser
 * @brief Utility for parsing common CLI argument patterns
 */
class ArgumentParser {
 public:
  explicit ArgumentParser(const std::vector<std::string>& args);

  /**
   * @brief Parse a named argument (e.g., --format=json or --format json)
   */
  std::optional<std::string> GetString(const std::string& name) const;

  /**
   * @brief Every value of a repeatable named argument, in command-line order
   */
  std::vector<std::string> GetStrings(const std::string& name) const;

  /**
   * @brief Parse an integer argument (supports hex with 0x prefix)
   */
  absl::StatusOr<int> GetInt(const std::string& name) const;

  /**
   * @brief Parse a hex integer argument
   */
  absl::StatusOr<int> GetHex(const std::string& name) const;

  /**
   * @brief Check if a flag is present
   */
  bool HasFlag(const std::string& name) const;

  /**
   * @brief Check if an argument was passed with an explicit `--name=...` value
   */
  bool HasExplicitValue(const std::string& name) const;

  /**
   * @brief Admit revision-5 Lyra layout writes.
   *
   * `--experimental-page-tile16` remains the historical name. Prefer
   * `--allow-lyra-layout-writes` for non-page-tile16 edits (dungeon rooms,
   * sprites, tiles); both flags enable the same admission bit.
   */
  bool HasLyraWriteAdmission() const;

  /**
   * @brief Get all remaining positional arguments
   */
  std::vector<std::string> GetPositional() const;

  /**
   * @brief Validate that required arguments are present
   */
  absl::Status RequireArgs(const std::vector<std::string>& required) const;

 private:
  std::vector<std::string> args_;

  std::optional<std::string> FindArgValue(const std::string& name) const;
};

/**
 * @class OutputFormatter
 * @brief Utility for consistent output formatting across commands
 */
class OutputFormatter {
 public:
  enum class Format { kJson, kText };

  explicit OutputFormatter(Format format) : format_(format) {}

  /**
   * @brief Create formatter from string ("json" or "text")
   */
  static absl::StatusOr<OutputFormatter> FromString(const std::string& format);

  /**
   * @brief Start a JSON object or text section
   */
  void BeginObject(const std::string& title = "");

  /**
   * @brief End a JSON object or text section
   */
  void EndObject();

  /**
   * @brief Add a key-value pair
   */
  void AddField(const std::string& key, const std::string& value);
  void AddField(const std::string& key, const char* value);
  void AddField(const std::string& key, int value);
  void AddField(const std::string& key, uint64_t value);
  void AddField(const std::string& key, bool value);

  /**
   * @brief Add a hex-formatted field
   */
  void AddHexField(const std::string& key, uint64_t value, int width = 2);

  /**
   * @brief Begin an array
   */
  void BeginArray(const std::string& key);

  /**
   * @brief End an array
   */
  void EndArray();

  /**
   * @brief Add an item to current array
   */
  void AddArrayItem(const std::string& item);

  /**
   * @brief Add an already-serialized JSON value to the current array.
   * Unlike AddArrayItem, the text is not quoted or escaped.
   */
  void AddRawJsonArrayItem(const std::string& json);

  /**
   * @brief Add a field whose value is already-serialized JSON (numbers,
   * nested arrays, null). Ignored in text mode.
   */
  void AddRawJsonField(const std::string& key, const std::string& json);

  /**
   * @brief Append preformatted text (for example an aligned table). Ignored
   * in JSON mode.
   */
  void AddRawText(const std::string& text);

  /**
   * @brief Get the formatted output
   */
  std::string GetOutput() const;

  /**
   * @brief Print the formatted output to stdout
   */
  void Print() const;

  /**
   * @brief Check if using JSON format
   */
  bool IsJson() const { return format_ == Format::kJson; }

  /**
   * @brief Check if using text format
   */
  bool IsText() const { return format_ == Format::kText; }

 private:
  struct JsonContext {
    enum class Type { kObject, kArray };
    Type type;
    bool first = true;
    int item_count = 0;
  };

  Format format_;
  std::string buffer_;
  int indent_level_ = 0;
  std::vector<JsonContext> json_stack_;

  void AddIndent();
  void AddJsonValueSeparator();
  void AddJsonFieldPrefix(const std::string& key);
  std::string EscapeJson(const std::string& str) const;
};

}  // namespace resources
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_SERVICE_RESOURCES_COMMAND_CONTEXT_H_
