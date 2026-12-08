#ifndef YAZE_CORE_GFX_SHEET_SOURCE_IMPORT_H_
#define YAZE_CORE_GFX_SHEET_SOURCE_IMPORT_H_

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze::project {
struct YazeProject;
}

namespace yaze::core {

// Imports a whole 128x32 sheet of 3bpp indices into a project source sheet
// (Data/graphics/source_sprite_sheets.json, resolved by GfxSheetSource from
// the project's code_folder). The write goes through GfxSheetSource::Prepare
// and YazeProject::SaveWithSourceArtifacts, the same plan the editor's Save
// publishes: the text or PNG source, the spec's decoded_sha256, and the
// project's source_spec_sha1, as one CAS-guarded transaction.
struct GfxSheetSourceImportRequest {
  uint16_t sheet = 0;
  // Window world 0..3; picks a world-scoped source entry. Only the entry the
  // source keeps for the sheet ID can be edited.
  std::optional<uint8_t> world;
  // 4096 indices 0..7, row-major 128x32.
  std::vector<uint8_t> pixels;
  // When set, a change to any other Tile8 char (0x00..0x3F) refuses the
  // import, so unlisted chars stay byte-identical.
  std::optional<std::set<int>> allowed_chars;
  // Compare-and-swap pins from a previous dry run. A mismatch refuses.
  std::optional<std::string> expect_spec_sha1;
  std::optional<std::string> expect_decoded_sha256;
  bool write = false;
};

struct GfxSheetSourceCharChange {
  int ch = 0;
  // SHA256 of the char's 24 planar 3bpp bytes (the per-char slice of the
  // sheet's decoded_sha256 input).
  std::string old_sha256;
  std::string new_sha256;
};

struct GfxSheetSourceImportResult {
  uint16_t sheet = 0;
  std::string code_folder;
  std::string spec_path;
  std::string source_path;
  bool source_is_png = false;
  std::vector<uint8_t> worlds;
  std::string spec_sha1_before;
  std::string spec_sha1_after;
  std::string decoded_sha256_before;
  std::string decoded_sha256_after;
  std::vector<GfxSheetSourceCharChange> changes;
  // Changed chars outside allowed_chars. Non-empty means nothing was written.
  std::vector<int> refused_chars;
  // Files whose bytes the plan changes (written only when `written`).
  std::vector<std::string> changed_files;
  std::string descriptor_path;
  bool written = false;
};

// Returns the preview (and publishes when request.write and nothing is
// refused). An allow-list refusal is reported through refused_chars with an
// OK status so callers can print the preview; every other refusal
// (binding, CAS, reserved sheet/blocks, invalid input) is an error status.
absl::StatusOr<GfxSheetSourceImportResult> ImportGfxSheetSource(
    project::YazeProject& project, const GfxSheetSourceImportRequest& request);

// Reads a sheet file by extension: .png (indexed 128x32) or text.
absl::StatusOr<std::vector<uint8_t>> ReadGfxSheetSourceFile(
    const std::string& path);

}  // namespace yaze::core

#endif  // YAZE_CORE_GFX_SHEET_SOURCE_IMPORT_H_
