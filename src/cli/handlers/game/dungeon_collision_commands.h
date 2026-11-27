#ifndef YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_COLLISION_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_COLLISION_COMMANDS_H_

#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {
namespace handlers {

class DungeonListCustomCollisionCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "dungeon-list-custom-collision";
  }
  std::string GetDescription() const {
    return "List ZScream-style custom collision tiles for a dungeon room";
  }
  std::string GetUsage() const override {
    return "dungeon-list-custom-collision --room <room_id> "
           "[--tiles <hex,hex,...>] [--nonzero] [--all] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"room"});
  }

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class DungeonExportCustomCollisionJsonCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "dungeon-export-custom-collision-json";
  }
  std::string GetDescription() const {
    return "Export dungeon custom collision maps to JSON";
  }
  std::string GetUsage() const override {
    return "dungeon-export-custom-collision-json --out <path> "
           "[--room <room_id> | --rooms <hex,hex,...> | --all] "
           "[--report <path>] [--sandbox] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
};

class DungeonImportCustomCollisionJsonCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "dungeon-import-custom-collision-json";
  }
  std::string GetDescription() const {
    return "Validate custom collision JSON with --dry-run; otherwise import "
           "and immediately save the active ROM (--sandbox saves only its "
           "copy)";
  }
  std::string GetUsage() const override {
    return "dungeon-import-custom-collision-json --in <path> [--replace-all] "
           "[--compact] [--force] [--dry-run [--report <path>]] "
           "[--sandbox | --mock-rom] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class DungeonExportWaterFillJsonCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "dungeon-export-water-fill-json";
  }
  std::string GetDescription() const {
    return "Export dungeon water fill zones to JSON";
  }
  std::string GetUsage() const override {
    return "dungeon-export-water-fill-json --out <path> "
           "[--room <room_id> | --rooms <hex,hex,...> | --all] "
           "[--report <path>] [--sandbox] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
};

class DungeonImportWaterFillJsonCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "dungeon-import-water-fill-json";
  }
  std::string GetDescription() const {
    return "Validate water-fill JSON with --dry-run; otherwise import and "
           "immediately save the active ROM (--sandbox saves only its copy)";
  }
  std::string GetUsage() const override {
    return "dungeon-import-water-fill-json --in <path> "
           "[--dry-run [--report <path>]] [--strict-masks] "
           "[--sandbox | --mock-rom] "
           "[--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_COLLISION_COMMANDS_H_
