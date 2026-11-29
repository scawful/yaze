#ifndef YAZE_CLI_HANDLERS_GAME_DUNGEON_ROOM_PATTERNS_H_
#define YAZE_CLI_HANDLERS_GAME_DUNGEON_ROOM_PATTERNS_H_
#include "cli/service/resources/command_handler.h"
namespace yaze::cli::handlers {
class DungeonRoomPatterns : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-room-patterns"; }
  std::string GetUsage() const override {
    return "dungeon-room-patterns --rom=<rom> (--rooms=<hex,...>|--all) "
           "[--assembly=x,y,w,h] [--summary-only] [--oracle-rails] "
           "--format=json";
  }
  Descriptor Describe() const override {
    Descriptor d;
    d.summary =
        "Collect native room assemblies, furnishings, terrain and distances to "
        "rail footprints in Tile8 coordinates.";
    d.entries = {
        {"--rooms", "Comma-separated donor room IDs in hex", ""},
        {"--assembly", "Capture one explicit donor crop and relative offsets",
         ""},
        {"--all", "Inspect every declared room", ""},
        {"--summary-only",
         "Return corpus distributions and donor rooms without individual "
         "records",
         ""},
        {"--oracle-rails",
         "Decode Oracle track subtypes, resizable track and collision cells",
         ""}};
    return d;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& p) override {
    if (p.HasFlag("assembly") && !p.GetString("assembly"))
      return absl::InvalidArgumentError("--assembly requires x,y,width,height");
    if (p.HasFlag("all") == p.GetString("rooms").has_value())
      return absl::InvalidArgumentError("Select --rooms or --all");
    for (const auto* flag : {"all", "summary-only", "oracle-rails"})
      if (p.HasExplicitValue(flag))
        return absl::InvalidArgumentError("Boolean switches take no value");
    return absl::OkStatus();
  }
  absl::Status Execute(Rom*, const resources::ArgumentParser&,
                       resources::OutputFormatter&) override;

 private:
  std::string GetOutputTitle() const override { return ""; }
  std::string GetDefaultFormat() const override { return "json"; }
};
}  // namespace yaze::cli::handlers
#endif
