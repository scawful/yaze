#ifndef YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_PREVIEW_PACK_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_PREVIEW_PACK_COMMANDS_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"
#include "nlohmann/json.hpp"
#include "zelda3/overworld/graphics_preview.h"

namespace yaze::core {
struct CompiledBuildIdentity;
}

namespace yaze {
namespace cli {
namespace handlers {

// Write a separate preview-v1 directory for an authenticated area. These
// sparse transfers capture frame zero and are never selected for compilation.
absl::Status ExportCompiledAreaPreview(
    const std::filesystem::path& directory, const std::vector<int>& screens,
    const zelda3::OverworldGraphicsPreview& characters,
    const zelda3::OverworldGraphicsDisplayOverrides& display,
    const core::CompiledBuildIdentity& build);

// An overworld graphics-preview pack: one area's resident 4bpp characters
// (`resident.4bpp`) and its `metadata.json` (palette, display_words,
// animation). In manifest mode the pack is located through the preview
// manifest's area entry, which also holds `compile_resident` and
// `compile_palette_indices` and the resident transfer's byte_count.
//
// JSON keeps insertion order. A file the edit leaves unchanged is written back
// byte for byte; a changed file is written with 2-space indent and the
// trailing-newline state it was read with.
struct PreviewPackFile {
  std::filesystem::path path;  // absolute path it was read from
  std::string relative;        // path relative to the pack/manifest root
  std::string original_text;
  nlohmann::ordered_json json;
  bool trailing_newline = false;
};

struct PreviewPack {
  // Directory every relative path resolves against: the pack directory, or
  // the manifest's directory in manifest mode.
  std::filesystem::path root;
  std::string resident_relative;  // e.g. "recovered-90/resident.4bpp"
  std::vector<uint8_t> resident;
  std::vector<uint8_t> original_resident;
  PreviewPackFile metadata;
  // Manifest mode only.
  std::optional<PreviewPackFile> manifest;
  int area_index = -1;
  int parent_map = -1;
  // First VRAM character of resident.4bpp ((transfer word - BG base) / 16).
  int base_char = 0;
};

// Per-pixel palette indices (0-127) of one 8x8 character, row-major.
using PackTile8Indices = std::array<uint8_t, 64>;

absl::StatusOr<PreviewPack> LoadPreviewPackDirectory(
    const std::filesystem::path& directory, int base_char);
absl::StatusOr<PreviewPack> LoadPreviewPackFromManifest(
    const std::filesystem::path& manifest_path, int parent_map);

// SNES 4bpp character <-> 64 pixel values (0-15).
std::array<uint8_t, 64> DecodePackTile8(const uint8_t* bytes);
void EncodePackTile8(const std::array<uint8_t, 64>& pixels, uint8_t* bytes);

// Home palette row (0-7) for each VRAM character any display word uses: the
// row it is drawn with most often, the lowest on a tie. Characters nobody
// references are absent.
std::map<int, int> PackCharacterRows(const nlohmann::ordered_json& metadata);

// Serialized text of a pack JSON file in the style it was read in.
std::string SerializePackJson(const PreviewPackFile& file);

// SHA-256 of the pack: sha256("<resident name>:<sha>\n<metadata name>:<sha>\n").
std::string PreviewPackSha256(const std::string& resident_sha,
                              const std::string& metadata_sha);

// Parses "32-127", "32,33,40-47" or "none" into a sorted list.
absl::StatusOr<std::vector<int>> ParsePackIndexList(const std::string& text);

/**
 * @brief Export a graphics-preview pack to editable files: resident.png
 * (indexed, 128 colors = the pack palette, each character drawn in its home
 * row), animation.png (one 8x24 column per slot, frames stacked),
 * palette.tsv and display_words.tsv. These are what
 * overworld-preview-pack-edit reads back.
 */
class OverworldPreviewPackExportCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "overworld-preview-pack-export";
  }
  std::string GetUsage() const override {
    return "overworld-preview-pack-export (--pack <dir> [--base-char <n>] | "
           "--manifest <preview.json> --map <id>) --out-dir <new dir> "
           "[--default-row <0-7>]";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Preview Pack Export"; }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Edit a graphics-preview pack through typed flags: pixels from an
 * indexed PNG or Tile8 edits (each pixel must be an index in its character's
 * palette row), palette rows, display words, animation slots and frames, and
 * (manifest mode) compile_resident / compile_palette_indices. --dry-run
 * prints the diff and writes nothing; --out writes a new copy (the whole
 * manifest directory in manifest mode); --in-place must be asked for. Every
 * written file is read back and compared, and the manifest is reloaded
 * through the preview loader.
 */
class OverworldPreviewPackEditCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-preview-pack-edit"; }
  std::string GetUsage() const override {
    return "overworld-preview-pack-edit (--pack <dir> [--base-char <n>] | "
           "--manifest <preview.json> --map <id>) "
           "[--char-count <n>] [--png <file> [--at-char <n>]] "
           "[--tile8 <char>=<128 hex>]... [--default-row <0-7>] "
           "[--palette-row <r>=<16 words>]... [--palette-color <i>=<word>]... "
           "[--palette-tsv <file>] "
           "[--display-word <tile16>=<w0>,<w1>,<w2>,<w3>]... "
           "[--remove-display-word <tile16>]... [--display-words-tsv <file>] "
           "[--anim-slots <list>|none] [--anim-png <file>] "
           "[--compile-resident on|off] "
           "[--compile-palette-indices <list>|none] "
           "(--dry-run | --out <new dir> | --in-place)";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Preview Pack Edit"; }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Import a finished PNG formation into a graphics-preview pack as the
 * display art of hand-listed Tile16 ids.
 *
 * The art keeps its exact BGR555 colors. Transparent pixels show a named
 * backing Tile16 (its pack display words), so a gate can stand in this area's
 * own water. Each 8x8 quadrant must fit one palette row; characters already in
 * the pack are reused, flipped ones included. Only display art changes: the
 * global Tile16 definition, and so the collision, stays with the chosen id.
 */
class OverworldPreviewPackImportFormationCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "overworld-preview-pack-import-formation";
  }
  std::string GetUsage() const override {
    return "overworld-preview-pack-import-formation (--pack <dir> "
           "[--base-char <n>] | --manifest <preview.json> --map <id>) "
           "--png <RGBA or indexed png> [--clear <x>,<y>,<w>,<h>]... "
           "[--layer <png>@<x>,<y>]... [--color <bgr555>=<bgr555>]... "
           "--cell <x>,<y>=<tile16>[/<backing tile16>]... "
           "[--backing <tile16>] [--priority-cell <x>,<y>[:<quadrants>]]... "
           "[--rows <list, default 2-7>] [--char-limit <n, default 448>] "
           "[--replace] (--dry-run | --out <new dir> | --in-place)";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override {
    return "Preview Pack Formation Import";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_PREVIEW_PACK_COMMANDS_H_
