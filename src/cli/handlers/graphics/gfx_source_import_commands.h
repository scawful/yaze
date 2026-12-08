#ifndef YAZE_SRC_CLI_HANDLERS_GRAPHICS_GFX_SOURCE_IMPORT_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GRAPHICS_GFX_SOURCE_IMPORT_COMMANDS_H_

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {
namespace handlers {

// 0x600-byte SNES 3bpp sheet -> 4096 indices (128x32, tile t at
// (t % 16 * 8, t / 16 * 8)), the layout of OOSG source text sheets.
std::vector<uint8_t> DecodeSnes3bppSheet(const std::vector<uint8_t>& snes);

// Re-serializes Data/graphics/window_sheet_claims.json in its own style:
// two-space indent, one "W<world> $<sheet>": [maps] row per line.
std::string FormatWindowSheetClaims(
    const std::string& why,
    const std::map<std::string, std::vector<std::string>>& claims);

// Parses "10-1F=walkable,30=solid" into local Tile8 index -> class name.
absl::StatusOr<std::map<int, std::string>> ParseExpectedTileTypes(
    const std::string& text);

/**
 * @brief Write one world's row of an OOSG per-world sheet ($DF..$FE) from an
 * indexed PNG: the row's source sheet text, its decoded_sha256 in
 * Data/graphics/source_sprite_sheets.json and, with --claim-maps, its row in
 * Data/graphics/window_sheet_claims.json. An absent row is created from
 * --base-sheet (a sheet read from --rom) and needs --source and --why. Only
 * --chars change (default: every changed Tile8); --protect chars must keep
 * their pixels. With --rom and --slot each changed Tile8 reports its engine
 * collision type (the row's collision_attributes when it has them), and
 * --expect-types refuses a mismatch. --dry-run reports; --write replaces the
 * files atomically and reads them back. The project's source_spec_sha1 pin is
 * refreshed by the normal Oracle reconcile, not here.
 */
class GfxSourceImportCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "gfx-source-import"; }
  std::string GetUsage() const override {
    return "gfx-source-import --project <repo|bundle|project.yaze> "
           "--sheet <DF-FE> --world <lw|dw|special|dungeon> --png <indexed "
           "PNG> [--chars <hex,...>] [--protect <hex,...>] [--base-sheet <id> "
           "--source <Data/graphics/...txt> --why <text>] [--claim-maps "
           "<0B,0C,...>] [--slot <0-7> [--expect-types <10-1F=walkable,...>]] "
           "[--rom <rom>] (--dry-run | --write)";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Gfx Source Import"; }
  bool RequiresRom() const override { return false; }
  bool RequiresRomForArgs(
      const resources::ArgumentParser& parser) const override;
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GRAPHICS_GFX_SOURCE_IMPORT_COMMANDS_H_
