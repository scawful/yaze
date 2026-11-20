#ifndef YAZE_SRC_CLI_HANDLERS_TOOLS_MESSAGE_DOCTOR_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_TOOLS_MESSAGE_DOCTOR_COMMANDS_H_

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "app/editor/message/message_data.h"
#include "cli/handlers/tools/diagnostic_types.h"
#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {

struct MessageWidthLimits {
  int max_line_chars = 21;
  int max_lines_per_page = 3;
};

struct MessageWidthIssue {
  bool page_overflow = false;
  int line = 1;
  int page = 1;
  int visible_chars = 0;
  int page_lines = 1;
};

// Walk raw message bytes. Dictionary bytes (0x88+) expand, and [1]/[2]/[3]
// advance a line inside the current box. [V] and [K] open a new box.
std::vector<MessageWidthIssue> MeasureMessageBox(
    const std::vector<uint8_t>& data,
    const std::vector<editor::DictionaryEntry>& dictionary,
    const MessageWidthLimits& limits);

// Scan .asm files for ShowMessage, ShowUnconditionalMessage, and STA $1CF0.
// message_count is the number of vanilla messages. empty_ids are empty slots.
std::vector<DiagnosticFinding> ScanAsmMessageReferences(
    const std::filesystem::path& code_dir, int message_count,
    const std::vector<int>& empty_ids);

class MessageDoctorCommandHandler : public resources::CommandHandler {
 public:
  MessageDoctorCommandHandler() = default;
  ~MessageDoctorCommandHandler() override = default;

  std::string GetName() const override { return "message-doctor"; }
  std::string GetUsage() const override {
    return "message-doctor [--check-width] [--max-line-chars <n>] "
           "[--max-lines-per-page <n>] [--check-expanded] "
           "[--check-asm-refs <code_dir>] [--check-vanilla-leaks] "
           "[--verbose] [--format <json|text>]";
  }

  resources::CommandHandler::Descriptor Describe() const override {
    resources::CommandHandler::Descriptor desc;
    desc.summary =
        "Scan and validate in-game messages, box width, expanded banks, "
        "and assembly message references";
    return desc;
  }

  bool RequiresRom() const override { return true; }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return absl::OkStatus();
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& args,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_TOOLS_MESSAGE_DOCTOR_COMMANDS_H_
