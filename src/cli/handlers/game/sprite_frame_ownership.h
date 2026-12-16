#ifndef YAZE_CLI_HANDLERS_GAME_SPRITE_FRAME_OWNERSHIP_H_
#define YAZE_CLI_HANDLERS_GAME_SPRITE_FRAME_OWNERSHIP_H_

#include "cli/service/resources/command_handler.h"

namespace yaze::zelda3 {
struct FrameOwnershipReport;
}

namespace yaze::cli::handlers {

// Only accepts reports produced by AnalyzeSpriteFrame or InspectSpriteFrame.
absl::Status ExportSpriteFrameComparison(const Rom& rom,
                                         const std::string& path,
                                         zelda3::FrameOwnershipReport& report);

class SpriteFrameOwnershipCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "sprite-frame-ownership"; }
  std::string GetUsage() const override {
    return "sprite-frame-ownership --room=<hex> --id=<hex> "
           "[--saved-world=0x00|0x40] [--requirements=<catalog.json>] "
           "[--tile=<9-bit hex> [--large] | "
           "--frame=<evidence.json>] [--expected=<sheet hex>] "
           "[--png=NEW.png] [--format=json|text]";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override {
    return "Sprite frame ownership";
  }
  Descriptor Describe() const override {
    Descriptor result;
    result.display_name = GetName();
    result.summary =
        "Inspect dungeon OBJ tile sheets, other room actors, and supplied OAM "
        "and writer evidence.";
    result.entries = {
        {"--room", "Dungeon room ID in hex.", ""},
        {"--id", "Sprite ID in hex. Unplaced actors are labeled.", ""},
        {"--saved-world",
         "World of entry in hex, 00 or 40. Unknown keeps base bindings for "
         "world-dependent sheets. A supplied frame can specify saved_world.",
         ""},
        {"--requirements",
         "Sprite requirements JSON overriding the project catalog.", ""},
        {"--tile", "9-bit OBJ tile in hex including the page bit.", ""},
        {"--large", "Inspect all four cells of a 16x16 OBJ.", ""},
        {"--expected", "Expected global sheet ID in hex for supplied cells.",
         ""},
        {"--frame",
         "JSON with room, id, frame, oam, optional saved_world (0 or 64), "
         "writers and rom_sha1.",
         ""},
        {"--png",
         "New PNG comparing static ROM sheets at 12x in grayscale. "
         "Requires expected sheets and excludes --frame.",
         ""},
        {"--format", "json or text.", "json"}};
    return result;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers
#endif  // YAZE_CLI_HANDLERS_GAME_SPRITE_FRAME_OWNERSHIP_H_
