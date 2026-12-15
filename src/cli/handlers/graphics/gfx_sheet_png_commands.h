#ifndef YAZE_CLI_HANDLERS_GRAPHICS_GFX_SHEET_PNG_COMMANDS_H_
#define YAZE_CLI_HANDLERS_GRAPHICS_GFX_SHEET_PNG_COMMANDS_H_

#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {

class GfxCatalogPlaceCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "gfx-catalog-place"; }
  std::string GetUsage() const override {
    return "gfx-catalog-place --catalog <file.json> --asset <id> --sheet <id> "
           "--first <0-63|best> [--crop x,y,width,height] [--world <world>] "
           "[--palette <gfx-export palette>] [--png <new.png> --scale 1..8] "
           "[--format json|text]";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override {
    return "Catalog placement preview";
  }
  Descriptor Describe() const override {
    Descriptor desc;
    desc.display_name = GetName();
    desc.summary =
        "Preview a catalog crop on a loaded 3bpp sheet, report "
        "shared users and flip reuse, and optionally export a diff. Read only.";
    desc.entries = {
        {"--catalog", "Local indexed or MCGFX catalog JSON.", ""},
        {"--asset", "Exact asset ID returned by gfx-catalog-search.", ""},
        {"--sheet", "Destination 3bpp sheet.", ""},
        {"--first",
         "First Tile8 index 0..63, or best for fewest occupied tiles changed.",
         ""},
        {"--crop", "Aligned x,y,width,height in assembled pixels.", ""},
        {"--world", "Graphics window, if present.", ""},
        {"--palette", "Same palette specification as gfx-export.", "gray"},
        {"--png", "New before/after/difference sheet.", ""},
        {"--scale", "Integer magnification of the comparison PNG (1..8).", "6"},
        {"--format", "json or text.", "json"}};
    return desc;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

// Palette specs shared by gfx-export and gfx-import:
//   gray                      8-step grayscale (default)
//   rgb:#RRGGBB,...           exactly 8 colors for indices 0-7
//   room-bg:<room>:<row>      explicit LEFT half of background CGRAM row 0-7
//   room-slot:<room>:<slot>:<row>  loaded slot's palette half (single sheet)
//   room-sprite:<room>:<row>  dungeon room sprite palette (OAM row 0-7);
//                             the high half for sheets vanilla loads there
//   ow-area:<map>:<row>[:<slot>|low|high]  overworld area BG row 0-7 as the
//                             map composes it (--project-context overrides
//                             apply); the half follows the BG slot that loads
//                             --sheet on that map unless a slot/half is given

/**
 * @brief Export 16x16 blocks of a 3bpp graphics sheet to an indexed PNG.
 */
class GfxExportCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "gfx-export"; }
  std::string GetUsage() const override {
    return "gfx-export --sheet <id> --png <file> "
           "[--world <lw|dw|special|dungeon|0-3>] [--block <0-15>] "
           "[--count <n>] [--palette gray|rgb:...|room-bg:<room>:<row>|"
           "room-sprite:<room>:<row>|room-slot:<room>:<slot>:<row>|"
           "ow-area:<map>:<row>[:<slot>|low|high]] [--json <file>]";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Graphics Export"; }
  bool RequiresRom() const override { return true; }
  Descriptor Describe() const override {
    Descriptor desc;
    desc.display_name = "gfx-export";
    desc.summary =
        "Export a graphics sheet (or 16x16 block range) to an "
        "indexed PNG with a chosen palette.";
    return desc;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Import an indexed PNG into a sheet at a 16x16 block. --dry-run
 * reports the blocks, tiles and ROM bytes that would change and the groups,
 * areas and rooms that load the sheet (shared_by); --diff-png writes a
 * before/after/changed-pixel image. --write saves the result through the
 * sheet writer to --out (never the input ROM). A sheet that compresses larger
 * than its current stream can move only into the free space of the hack
 * manifest loaded by --project-context. A dry run whose write would be
 * refused still prints the preview and exits nonzero.
 *
 * --src-rect <x>,<y>,<w>,<h> imports a crop of a larger donor PNG.
 * --remap-to-palette <spec> (any --palette spec, e.g. ow-area:0x23:2) maps
 * every donor pixel of any color to the nearest color of that row first
 * (index 0 stays transparent). A tile with more distinct colors than the row
 * holds, or whose distinct colors would share one index (collapsed), is
 * refused and listed, unless --allow-color-merge. The "remap" field
 * reports per-tile color error (--report lists every tile);
 * --remap-preview <png> writes donor | remapped | error panels at
 * --preview-scale (default 4). --transparent-rgb <#RRGGBB> makes a donor
 * backdrop color index 0. --write reads the sheet back from --out and
 * removes it if the readback fails. ow-area palettes need --project-context
 * on a native/expanded overworld ROM and warn without one otherwise.
 */
class GfxImportCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "gfx-import"; }
  std::string GetUsage() const override {
    return "gfx-import --sheet <id> --png <file> "
           "[--world <lw|dw|special|dungeon|0-3>] [--block <0-15>] "
           "[--palette ... | --remap-to-palette <spec> [--report] "
           "[--remap-preview <png>] [--preview-scale <n>] "
           "[--transparent-rgb <#RRGGBB>] [--allow-color-merge]] "
           "[--src-rect <x>,<y>,<w>,<h>] [--diff-png <file>] "
           "[--project-context <path.yaze>] "
           "(--dry-run | --write --out <rom file>)";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Graphics Import"; }
  bool RequiresRom() const override { return true; }
  Descriptor Describe() const override {
    Descriptor desc;
    desc.display_name = "gfx-import";
    desc.summary =
        "Import an indexed PNG (or a donor crop remapped to one palette "
        "row) into a graphics sheet: preview the exact changes, then write "
        "a new ROM file.";
    return desc;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Import a whole 128x32 sheet (indexed PNG or the sheet text format)
 * into a project *source* sheet: one listed in the project's
 * Data/graphics/source_sprite_sheets.json under its code_folder (or
 * --source-root). Dry run by default: lists the Tile8 chars that change with
 * old/new per-char and sheet decoded SHA256s. --chars refuses changes outside
 * an allow-list. --write publishes through GfxSheetSource's Save plan (source
 * file, spec decoded_sha256, the .yaze source_spec_sha1) with CAS guards;
 * --expect-spec-sha1/--expect-sha256 pin the state a dry run previewed.
 * No ROM is read or written.
 */
class GfxSheetSourceImportCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "gfx-sheet-source-import"; }
  std::string GetUsage() const override {
    return "gfx-sheet-source-import --project-context <path.yaze> --sheet <id> "
           "(--png <file> | --text <file>) [--world <lw|dw|special|dungeon|"
           "0-3>] [--chars <0x24,0x28,...>] [--source-root <dir> "
           "[--rebind-project]] [--expect-spec-sha1 <sha1>] "
           "[--expect-sha256 <decoded sha256>] [--json <file>] "
           "[--dry-run | --write]";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override {
    return "Graphics Source Import";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override {
    Descriptor desc;
    desc.display_name = "gfx-sheet-source-import";
    desc.summary =
        "Import a 128x32 sheet into a project source sheet "
        "(source_sprite_sheets.json): preview changed chars, then publish "
        "the source, spec hash and project pin together.";
    return desc;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Export a dungeon room's 8 background sheets as one 128x256 indexed
 * PNG with one uniform palette, plus an optional JSON sidecar listing each
 * slot's sheet and which rooms share the main blockset, room blockset and
 * each sheet. --out-dir instead exports one PNG per slot using its resolved
 * palette half, plus manifest.json. PNGs keep raw 3bpp indices for gfx-import.
 */
class GfxRoomExportCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "gfx-room-export"; }
  std::string GetUsage() const override {
    return "gfx-room-export --room <id> (--png <file> | --out-dir <new-dir>) "
           "[--row <0-7>] "
           "[--palette ...] [--json <file>]";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override {
    return "Room Background Export";
  }
  bool RequiresRom() const override { return true; }
  Descriptor Describe() const override {
    Descriptor desc;
    desc.display_name = "gfx-room-export";
    desc.summary =
        "Export a dungeon room's background sheets to one PNG "
        "with the room palette, and list the rooms that share "
        "them.";
    return desc;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Import an edited room background PNG: only sheets whose pixels
 * changed are written, each through the sheet writer. A dry run whose write
 * would be refused still prints the preview and exits nonzero.
 */
class GfxRoomImportCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "gfx-room-import"; }
  std::string GetUsage() const override {
    return "gfx-room-import --room <id> --png <file> [--row <0-7>] "
           "[--palette ...] [--project-context <path.yaze>] "
           "(--dry-run | --write --out <rom file>)";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override {
    return "Room Background Import";
  }
  bool RequiresRom() const override { return true; }
  Descriptor Describe() const override {
    Descriptor desc;
    desc.display_name = "gfx-room-import";
    desc.summary =
        "Import an edited room background PNG into the sheets it "
        "changes.";
    return desc;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

/**
 * @brief Copy specific 8x8 3bpp Tile8 characters between sheets with optional
 * palette-index remapping, policy enforcement, and literal-donor JSON receipt.
 */
class GfxCopyCharsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "gfx-copy-chars"; }
  std::string GetUsage() const override {
    return "gfx-copy-chars --from-sheet <id> --from-chars <c0[,c1...]> "
           "--to-sheet <id> --to-chars <c0[,c1...]> [--index-map "
           "<src:dst,...>] "
           "[--world <lw|dw|special|dungeon>] [--from-world <...>] [--to-world "
           "<...>] "
           "[--palette ...] [--diff-png <file>] [--json <file>] "
           "[--project-context <path.yaze>] (--dry-run | --write --out <rom "
           "file>)";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Copy Sheet Chars"; }
  bool RequiresRom() const override { return true; }
  Descriptor Describe() const override {
    Descriptor desc;
    desc.display_name = "gfx-copy-chars";
    desc.summary =
        "Copy 3bpp Tile8 characters between graphics sheets with optional "
        "palette-index remapping.";
    return desc;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace cli
}  // namespace yaze

#endif  // YAZE_CLI_HANDLERS_GRAPHICS_GFX_SHEET_PNG_COMMANDS_H_
