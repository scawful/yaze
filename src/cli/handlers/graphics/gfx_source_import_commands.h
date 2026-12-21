#ifndef YAZE_SRC_CLI_HANDLERS_GRAPHICS_GFX_SOURCE_IMPORT_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GRAPHICS_GFX_SOURCE_IMPORT_COMMANDS_H_

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"
#include "util/indexed_png.h"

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

using RgbColor = std::array<uint8_t, 3>;

// "#rrggbb" (the # is optional).
absl::StatusOr<RgbColor> ParseRgb(std::string_view text);

// Seven comma-separated colors for indices 1-7 of one CGRAM row half, as the
// tile will show them; "-" leaves an index unused. Index 0 is empty.
absl::StatusOr<std::array<std::optional<RgbColor>, 8>> ParseRowColors(
    const std::string& text);

struct RowRemap {
  std::vector<uint8_t> indices;  // one 0-7 index per pixel
  int max_error = 0;    // worst per-channel distance to the chosen color
  int mean_error = 0;   // over opaque pixels, rounded
  int pixels_over = 0;  // pixels farther than max_error allowed
  std::vector<std::string> unmatched;  // "#rrggbb xN", most frequent first
};

// Maps every pixel of a color PNG (indexed or RGBA) to the nearest of
// `colors` by largest channel difference. Alpha below 128, or exactly one
// of `transparent`, becomes index 0. A color in `fixed` takes its index
// without a distance check (a hand-picked ramp).
absl::StatusOr<RowRemap> RemapToRowColors(
    const util::PngImage& png,
    const std::array<std::optional<RgbColor>, 8>& colors,
    const std::vector<RgbColor>& transparent, int max_error,
    const std::map<RgbColor, uint8_t>& fixed = {});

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
 * --expect-types refuses a mismatch. --colors converts a color PNG to the
 * nearest of one palette row's seven colors and refuses pixels farther than
 * --max-error (default 24 per channel). --dry-run reports, including the
 * write_pins (--expect-spec-sha1 of the spec, --expect-sha256 of the source
 * file or "absent") that make a later --write refuse if either changed.
 * --write publishes the source, spec and claims as one CAS-guarded,
 * rollback-protected transaction and reads them back. When --project names a
 * .yaze that selects this spec with a current pin, its source_spec_sha1 is
 * refreshed in the same transaction; otherwise source_spec_sha1_pin says why
 * not. Every row's source must stay inside Data/graphics (no "..", absolute
 * path or escaping link).
 */
class GfxSourceImportCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "gfx-source-import"; }
  std::string GetUsage() const override {
    return "gfx-source-import --project <repo|bundle|project.yaze> "
           "--sheet <DF-FE> --world <lw|dw|special|dungeon|minish> "
           "[--source-cells <decimal,...>] --png "
           "<indexed PNG> [--chars <hex,...>] [--protect <hex,...>] "
           "[--expect-spec-sha1 <sha1>] [--expect-sha256 <sha256|absent>] "
           "[--base-sheet <id> "
           "--source <Data/graphics/...txt> --why <text>] [--claim-maps "
           "<0B,0C,...>] [--slot <0-7> [--expect-types <10-1F=walkable,...>]] "
           "[--colors <#rgb x7> [--transparent <#rgb,...>] [--map "
           "<#rgb=i,...>] "
           "[--max-error <n>] [--preview <png>]] "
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
