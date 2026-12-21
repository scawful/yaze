#include "cli/handlers/game/overworld_copy_writer_commands.h"

#include "app/gfx/util/compression.h"
#include "cli/handlers/game/overworld_tile16_refs.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "util/hex.h"
#include "util/macro.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_tile16_bank.h"

namespace yaze {
namespace cli {
namespace handlers {

namespace {

// Tile16 quadrant word: vhopppcc cccccccc (v/h flip, o priority, ppp palette,
// 10-bit char). Only the char bits are replaced.
constexpr uint16_t kCharMask = 0x03FF;
constexpr uint16_t kKeepMask = 0xFC00;
constexpr int kPaletteShift = 10;
constexpr int kPaletteCount = 8;
constexpr int kCharCount = 0x400;
constexpr size_t kTile16Bytes = 8;
constexpr uint16_t kLyraTile16TableId = 400;

absl::StatusOr<uint16_t> ParseChar(absl::string_view text,
                                   absl::string_view rule) {
  int value = 0;
  if (!::yaze::util::ParseHexString(text, &value) || value < 0 ||
      value >= kCharCount) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--map '%s': char '%s' must be hex 000-3FF", rule, text));
  }
  return static_cast<uint16_t>(value);
}

std::string RuleText(const Tile16CharRemapRule& rule) {
  std::vector<std::string> chars;
  chars.reserve(rule.chars.size());
  for (uint16_t c : rule.chars)
    chars.push_back(absl::StrFormat("%03X", c));
  return absl::StrFormat("%d:%s=%03X", rule.palette, absl::StrJoin(chars, ","),
                         rule.new_char);
}

std::string Hex(uint64_t value, int width) {
  return absl::StrFormat("0x%0*X", width, value);
}

uint16_t ReadWord(const std::vector<uint8_t>& image, size_t pc) {
  return static_cast<uint16_t>(image[pc] | (image[pc + 1] << 8));
}

resources::CommandInvocationContext ContextFromRom(const Rom* rom) {
  resources::CommandInvocationContext context;
  if (rom != nullptr && !rom->filename().empty()) {
    context.source_rom_path = std::filesystem::path(rom->filename());
    context.active_rom_path = std::filesystem::path(rom->filename());
  }
  return context;
}

std::optional<std::string> OutputArg(const resources::ArgumentParser& parser) {
  if (auto out = parser.GetString("out"); out.has_value())
    return out;
  return parser.GetString("output");
}

// Writes header + image to a sibling .partial file, renames it over `target`
// and compares a fresh read with the intended bytes. Neither path may alias
// the source or active ROM of this invocation.
absl::Status WriteImageCopy(
    const Rom& rom, const std::vector<uint8_t>& image,
    const std::filesystem::path& target,
    const resources::CommandInvocationContext& invocation_context) {
  std::filesystem::path partial = target;
  partial += ".partial";
  RETURN_IF_ERROR(
      resources::RejectArtifactRomAliases("--out", target, invocation_context));
  RETURN_IF_ERROR(resources::RejectArtifactRomAliases("--out", partial,
                                                      invocation_context));
  std::vector<uint8_t> bytes = rom.copier_header();
  bytes.insert(bytes.end(), image.begin(), image.end());
  std::error_code ec;
  {
    std::ofstream out(partial, std::ios::binary | std::ios::trunc);
    if (!out) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot open %s for writing", partial.string()));
    }
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out) {
      std::filesystem::remove(partial, ec);
      return absl::DataLossError(
          absl::StrFormat("Write failed for %s", partial.string()));
    }
  }
  std::filesystem::rename(partial, target, ec);
  if (ec) {
    std::error_code remove_ec;
    std::filesystem::remove(partial, remove_ec);
    return absl::InternalError(absl::StrFormat("Cannot move %s to %s: %s",
                                               partial.string(),
                                               target.string(), ec.message()));
  }
  std::ifstream in(target, std::ios::binary);
  const std::vector<uint8_t> readback{std::istreambuf_iterator<char>(in),
                                      std::istreambuf_iterator<char>()};
  if (readback != bytes) {
    return absl::DataLossError(absl::StrFormat(
        "Readback of %s does not match the staged image", target.string()));
  }
  return absl::OkStatus();
}

void AddCrcEntry(resources::OutputFormatter& formatter,
                 const rom::LyraCrcEntry& entry) {
  formatter.BeginObject();
  formatter.AddField("index", static_cast<int>(entry.index));
  formatter.AddField("id", static_cast<int>(entry.id));
  formatter.AddField("pc", Hex(entry.pc_address, 6));
  formatter.AddField("length", static_cast<int>(entry.length));
  formatter.AddField("stored", Hex(entry.stored, 8));
  formatter.AddField("computed", Hex(entry.computed, 8));
  formatter.EndObject();
}

void AddCrcReport(resources::OutputFormatter& formatter,
                  const rom::LyraCrcReport& report) {
  formatter.AddField("revision", static_cast<int>(report.revision));
  formatter.AddField("entry_count", static_cast<int>(report.entries.size()));
  formatter.AddField("stale", report.stale());
  formatter.BeginObject("descriptor");
  formatter.AddField("pc", std::string("0x147000"));
  formatter.AddField("stored", Hex(report.descriptor_stored, 8));
  formatter.AddField("computed", Hex(report.descriptor_computed, 8));
  formatter.AddField("stale", report.descriptor_stale());
  formatter.EndObject();
  formatter.AddField("stale_entry_count",
                     static_cast<int>(report.stale_entry_count()));
  formatter.BeginArray("stale_entries");
  for (const auto& entry : report.entries) {
    if (entry.stale())
      AddCrcEntry(formatter, entry);
  }
  formatter.EndArray();
}

struct Tile16Table {
  size_t pc = 0;
  size_t hi_pc = 0;
  bool split_16k = false;
  int count = zelda3::NumberOfMap16Ex;
  int world = 0;
  std::string source;
  bool lyra = false;

  size_t EntryOffset(int id) const {
    if (split_16k && id >= 0x800) {
      return hi_pc + static_cast<size_t>(id - 0x800) * kTile16Bytes;
    }
    return pc + static_cast<size_t>(id) * kTile16Bytes;
  }

  absl::Status ValidateBounds(size_t image_size) const {
    if (split_16k) {
      const size_t lo_count = static_cast<size_t>(std::min(count, 0x800));
      const size_t hi_count =
          count > 0x800 ? static_cast<size_t>(count - 0x800) : 0;
      const size_t lo_end = pc + lo_count * kTile16Bytes;
      const size_t hi_end = hi_pc + hi_count * kTile16Bytes;
      if (lo_end > image_size || hi_end > image_size) {
        return absl::OutOfRangeError(absl::StrFormat(
            "Split Tile16 table 0x%06X..0x%06X / 0x%06X..0x%06X lies outside "
            "the %zu-byte image",
            pc, lo_end, hi_pc, hi_end, image_size));
      }
      return absl::OkStatus();
    }
    const size_t table_end = pc + static_cast<size_t>(count) * kTile16Bytes;
    if (table_end > image_size) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Tile16 table 0x%06X..0x%06X lies outside the %zu-byte image", pc,
          table_end, image_size));
    }
    return absl::OkStatus();
  }

  bool OverlapsSpan(size_t span_pc, size_t span_len) const {
    const size_t span_end = span_pc + span_len;
    if (split_16k) {
      const size_t lo_end =
          pc + static_cast<size_t>(std::min(count, 0x800)) * kTile16Bytes;
      const size_t hi_count =
          count > 0x800 ? static_cast<size_t>(count - 0x800) : 0;
      const size_t hi_end = hi_pc + hi_count * kTile16Bytes;
      const bool hit_lo = span_pc < lo_end && span_end > pc;
      const bool hit_hi = hi_count > 0 && span_pc < hi_end && span_end > hi_pc;
      return hit_lo || hit_hi;
    }
    const size_t table_end = pc + static_cast<size_t>(count) * kTile16Bytes;
    return span_pc < table_end && span_end > pc;
  }
};

absl::StatusOr<int> ParseOptionalWorldArg(
    const resources::ArgumentParser& parser) {
  const auto raw = parser.GetString("world");
  if (!raw.has_value() || raw->empty())
    return 0;
  const std::string lower = absl::AsciiStrToLower(*raw);
  if (lower == "0" || lower == "lw" || lower == "light" || lower == "shared") {
    return 0;
  }
  if (lower == "1" || lower == "dw" || lower == "dark" || lower == "abyss") {
    return 1;
  }
  if (lower == "2" || lower == "sw" || lower == "special") {
    return 2;
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("--world must be 0|1|2|lw|dw|sw (got '%s')", *raw));
}

// Admits the image for a tile16 table write and finds the table: OOST v1
// per-world bank when --world=1|2 is requested, otherwise Lyra directory entry
// 400 on a native OOSOW192 image or the expanded map16 table. An image loaded
// as Lyra stays protected even if its descriptor was damaged in memory
// (Rom::InspectLyraLayout reports kInvalid).
absl::StatusOr<Tile16Table> ResolveTile16Table(
    Rom* rom, const resources::ArgumentParser& parser,
    absl::string_view command) {
  ASSIGN_OR_RETURN(const int world, ParseOptionalWorldArg(parser));
  if (parser.HasLyraWriteAdmission()) {
    rom->EnableExperimentalPageTile16();
  }
  const auto layout = rom->InspectLyraLayout();
  if (layout.presence == rom::LyraLayoutPresence::kInvalid) {
    if (layout.revision == 5 && !rom->experimental_page_tile16()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Lyra revision-5 layout writes require --allow-lyra-layout-writes "
          "(or --experimental-page-tile16): %s",
          layout.error));
    }
    return absl::FailedPreconditionError(absl::StrFormat(
        "Lyra layout is invalid (%s). Run `z3ed lyra-crc-check --rom=<image>`; "
        "if only CRCs are stale, `z3ed lyra-crc-refresh --rom=<image> "
        "--out=<copy>` writes a copy to edit instead.",
        layout.error));
  }
  // The table CRC refresh below assumes every stale CRC comes from this edit.
  if (layout.has_stale_crcs()) {
    return absl::FailedPreconditionError(
        "Lyra layout has stale CRCs. Run `z3ed lyra-crc-check --rom=<image>`, "
        "then `z3ed lyra-crc-refresh --rom=<image> --out=<copy>` and edit the "
        "copy.");
  }
  Tile16Table table;
  table.lyra = layout.presence == rom::LyraLayoutPresence::kValid;
  table.world = world;
  if (world == 1 || world == 2) {
    ASSIGN_OR_RETURN(const auto oost, zelda3::InspectOostHeader(*rom));
    if (!oost.has_value()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "%s --world=%d requires an OOST v1 header at $0F:FF10", command,
          world));
    }
    if (world == 1) {
      if (!oost->world1_active()) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "%s --world=1 requested, but OOST World 1 bank is inactive",
            command));
      }
      table.pc = oost->world1_pc;
      table.split_16k = oost->world1_split_16k();
      table.hi_pc = table.split_16k ? oost->world1_hi_pc : 0;
      table.count = oost->tile16_count;
      table.source = table.split_16k ? "oost_world1_split_16k" : "oost_world1";
      return table;
    }
    if (!oost->world2_active()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "%s --world=2 requested, but OOST World 2 bank is inactive",
          command));
    }
    table.pc = oost->world2_pc;
    table.split_16k = oost->world2_split_16k();
    table.hi_pc = table.split_16k ? oost->world2_hi_pc : 0;
    table.count = oost->tile16_count;
    table.source = table.split_16k ? "oost_world2_split_16k" : "oost_world2";
    return table;
  }
  if (rom::IsNativeSpecialOverworldLayout(layout)) {
    // The descriptor owns table addresses; ROM settings are not consulted.
    const auto entry =
        std::find_if(layout.entries.begin(), layout.entries.end(),
                     [](const auto& e) { return e.id == kLyraTile16TableId; });
    if (entry == layout.entries.end() || entry->stride != kTile16Bytes) {
      return absl::FailedPreconditionError(
          "Lyra directory has no 8-byte tile16 table (entry 400)");
    }
    table.pc = entry->pc_address;
    table.count = entry->count;
    table.source = "lyra_directory_entry_400";
    return table;
  }
  const auto profile = zelda3::DetectOverworldRomProfile(*rom);
  if (!profile.has_expanded_tile16) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "%s needs expanded tile16 definitions (ZSCustomOverworld v3 or the "
        "expanded tile16 flag)",
        command));
  }
  table.pc = static_cast<size_t>(zelda3::GetMap16TilesExpanded());
  table.source = "expanded_map16";
  return table;
}

// The input passed the strict validator, so every stale CRC in `staged` comes
// from the table edit. Refreshes through the shared writer, proves the result
// validates, and requires every refreshed entry to overlap the table.
absl::Status RefreshTile16TableCrcs(std::vector<uint8_t>& staged,
                                    const Tile16Table& table,
                                    std::vector<rom::LyraCrcEntry>* refreshed) {
  if (!table.lyra)
    return absl::OkStatus();
  rom::LyraCrcReport before;
  ASSIGN_OR_RETURN(staged, rom::RefreshLyraLayoutCrcs(staged, &before));
  ASSIGN_OR_RETURN(const auto after,
                   rom::CheckLyraLayoutCrcs(staged.data(), staged.size()));
  if (after.stale()) {
    return absl::InternalError(
        "Edited Lyra image still has stale directory CRCs");
  }
  for (const auto& entry : before.entries) {
    if (!entry.stale())
      continue;
    if (!table.OverlapsSpan(entry.pc_address, entry.length)) {
      return absl::InternalError(absl::StrFormat(
          "Tile16 edit staled Lyra entry %d outside the tile16 table",
          entry.id));
    }
    refreshed->push_back(entry);
  }
  return absl::OkStatus();
}

}  // namespace

// ---------------------------------------------------------------------------
// Pure tile16 remap
// ---------------------------------------------------------------------------

absl::StatusOr<Tile16CharRemapRule> ParseTile16CharRemapRule(
    const std::string& text) {
  const size_t colon = text.find(':');
  const size_t equals = text.find('=');
  if (colon == std::string::npos || equals == std::string::npos ||
      equals < colon || text.find(':', colon + 1) != std::string::npos ||
      text.find('=', equals + 1) != std::string::npos) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--map '%s' must be PAL:CHAR[,CHAR..]=NEWCHAR", text));
  }
  Tile16CharRemapRule rule;
  int palette = -1;
  const absl::string_view palette_text =
      absl::StripAsciiWhitespace(absl::string_view(text).substr(0, colon));
  if (!absl::SimpleAtoi(palette_text, &palette) || palette < 0 ||
      palette >= kPaletteCount) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--map '%s': palette must be 0-7", text));
  }
  rule.palette = static_cast<uint8_t>(palette);
  const absl::string_view chars_text =
      absl::string_view(text).substr(colon + 1, equals - colon - 1);
  for (absl::string_view part : absl::StrSplit(chars_text, ',')) {
    part = absl::StripAsciiWhitespace(part);
    ASSIGN_OR_RETURN(const uint16_t c, ParseChar(part, text));
    rule.chars.push_back(c);
  }
  ASSIGN_OR_RETURN(rule.new_char,
                   ParseChar(absl::string_view(text).substr(equals + 1), text));
  return rule;
}

absl::StatusOr<std::pair<int, int>> ParseTile16Range(const std::string& text,
                                                     int count) {
  const std::vector<std::string> parts = absl::StrSplit(text, '-');
  int first = -1;
  int last = -1;
  if (parts.empty() || parts.size() > 2 ||
      !::yaze::util::ParseHexString(parts.front(), &first) ||
      !::yaze::util::ParseHexString(parts.back(), &last) || first > last ||
      last >= count) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--tiles '%s' must be hex A-B within 0-%X", text, count - 1));
  }
  return std::make_pair(first, last);
}

absl::StatusOr<std::vector<Tile16CharRemapChange>> RemapTile16Chars(
    std::vector<uint8_t>& image, size_t table_pc, int first, int last,
    const std::vector<Tile16CharRemapRule>& rules) {
  if (first < 0 || last < first) {
    return absl::InvalidArgumentError("Tile16 range is empty or negative");
  }
  const size_t end = table_pc + (static_cast<size_t>(last) + 1) * kTile16Bytes;
  if (table_pc > image.size() || end > image.size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Tile16 table 0x%06X..0x%06X lies outside the %d-byte image", table_pc,
        end, image.size()));
  }
  std::array<int, kPaletteCount * kCharCount> target;
  target.fill(-1);
  for (const auto& rule : rules) {
    if (rule.palette >= kPaletteCount || rule.new_char >= kCharCount) {
      return absl::InvalidArgumentError(
          "Remap rule outside palette/char range");
    }
    for (uint16_t c : rule.chars) {
      if (c >= kCharCount) {
        return absl::InvalidArgumentError("Remap rule char outside 000-3FF");
      }
      int& slot = target[rule.palette * kCharCount + c];
      if (slot >= 0 && slot != rule.new_char) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Remap rules overlap: palette %d char %03X maps to both %03X and "
            "%03X",
            rule.palette, c, slot, rule.new_char));
      }
      slot = rule.new_char;
    }
  }
  std::vector<Tile16CharRemapChange> changes;
  for (int tile = first; tile <= last; ++tile) {
    const size_t base = table_pc + static_cast<size_t>(tile) * kTile16Bytes;
    Tile16CharRemapChange change;
    change.tile16 = tile;
    bool changed = false;
    for (size_t quadrant = 0; quadrant < 4; ++quadrant) {
      const uint16_t word = ReadWord(image, base + quadrant * 2);
      const int palette = (word >> kPaletteShift) & (kPaletteCount - 1);
      const int to = target[palette * kCharCount + (word & kCharMask)];
      const uint16_t next =
          to < 0 ? word : static_cast<uint16_t>((word & kKeepMask) | to);
      change.old_words[quadrant] = word;
      change.new_words[quadrant] = next;
      changed = changed || next != word;
    }
    if (!changed)
      continue;
    for (size_t quadrant = 0; quadrant < 4; ++quadrant) {
      image[base + quadrant * 2] =
          static_cast<uint8_t>(change.new_words[quadrant]);
      image[base + quadrant * 2 + 1] =
          static_cast<uint8_t>(change.new_words[quadrant] >> 8);
    }
    changes.push_back(change);
  }
  return changes;
}

// ---------------------------------------------------------------------------
// overworld-tile16-remap
// ---------------------------------------------------------------------------

resources::CommandHandler::Descriptor
OverworldTile16RemapCommandHandler::Describe() const {
  Descriptor descriptor;
  descriptor.display_name = "Overworld Tile16 Char Remap";
  descriptor.summary =
      "Replace the char of matching tile16 quadrant words (palette + char "
      "rules), keeping flip, priority and palette. Dry run by default; "
      "--out writes a copy, never the input. Lyra images keep valid CRCs.";
  descriptor.todo_reference = "todo#oracle-z3ed-behavior";
  descriptor.entries = {
      {"--map", "Repeatable rule PAL:CHAR[,CHAR..]=NEWCHAR (hex chars)", ""},
      {"--tiles", "Optional hex tile16 range A-B (default: whole table)", ""},
      {"--pins", "Reject changes to IDs in an overlay Tile16 pin ledger", ""},
      {"--out", "Write the remapped image to this new file", ""},
      {"--allow-lyra-layout-writes",
       "Admit revision-5 Lyra layout writes; alias of "
       "--experimental-page-tile16",
       ""},
  };
  return descriptor;
}

absl::Status OverworldTile16RemapCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto maps = parser.GetStrings("map");
  if (maps.empty()) {
    return absl::InvalidArgumentError(
        "At least one --map=PAL:CHAR[,CHAR..]=NEWCHAR is required");
  }
  for (const auto& map : maps) {
    RETURN_IF_ERROR(ParseTile16CharRemapRule(map).status());
  }
  if (const auto tiles = parser.GetString("tiles"); tiles.has_value()) {
    RETURN_IF_ERROR(ParseTile16Range(*tiles, zelda3::NumberOfMap16Ex).status());
  }
  if (const auto out = OutputArg(parser); out.has_value() && out->empty()) {
    return absl::InvalidArgumentError("--out must name a file");
  }
  return absl::OkStatus();
}

absl::Status OverworldTile16RemapCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  return ExecuteWithContext(rom, parser, formatter, ContextFromRom(rom));
}

absl::Status OverworldTile16RemapCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  std::vector<Tile16CharRemapRule> rules;
  for (const auto& map : parser.GetStrings("map")) {
    ASSIGN_OR_RETURN(auto rule, ParseTile16CharRemapRule(map));
    rules.push_back(std::move(rule));
  }
  std::optional<std::filesystem::path> output;
  if (const auto out = OutputArg(parser); out.has_value()) {
    ASSIGN_OR_RETURN(output, resources::ResolveStableArtifactPath(*out));
    RETURN_IF_ERROR(resources::RejectArtifactRomAliases("--out", *output,
                                                        invocation_context));
  }

  ASSIGN_OR_RETURN(const Tile16Table table,
                   ResolveTile16Table(rom, parser, "overworld-tile16-remap"));
  const bool lyra = table.lyra;
  const size_t table_pc = table.pc;
  const int tile_count = table.count;
  const std::string& table_source = table.source;
  int first = 0;
  int last = tile_count - 1;
  if (const auto tiles = parser.GetString("tiles"); tiles.has_value()) {
    ASSIGN_OR_RETURN(const auto range, ParseTile16Range(*tiles, tile_count));
    first = range.first;
    last = range.second;
  }

  std::vector<uint8_t> staged = rom->vector();
  ASSIGN_OR_RETURN(const auto changes,
                   RemapTile16Chars(staged, table_pc, first, last, rules));

  overworld::Tile16Users protected_ids;
  if (project_) {
    ASSIGN_OR_RETURN(protected_ids,
                     overworld::LoadProjectTile16Protection(*project_, *rom));
  }
  if (const auto raw_pins = parser.GetStrings("pins"); !raw_pins.empty()) {
    ASSIGN_OR_RETURN(const auto pins, overworld::LoadTile16PinFiles(raw_pins));
    for (const auto& [id, users] : pins) {
      protected_ids[id].insert(users.begin(), users.end());
    }
  }
  for (const auto& change : changes) {
    if (protected_ids.contains(change.tile16)) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Tile16 $%03X is protected by the overlay pin policy",
                          change.tile16));
    }
  }

  std::vector<rom::LyraCrcEntry> refreshed;
  RETURN_IF_ERROR(RefreshTile16TableCrcs(staged, table, &refreshed));

  bool verified = false;
  if (output.has_value()) {
    RETURN_IF_ERROR(WriteImageCopy(*rom, staged, *output, invocation_context));
    verified = true;
  }

  formatter.AddField("mode", std::string(output ? "copy" : "dry-run"));
  formatter.AddField("tile16_table_pc", Hex(table_pc, 6));
  formatter.AddField("tile16_table_source", table_source);
  formatter.AddField("tile_range",
                     absl::StrFormat("0x%03X-0x%03X", first, last));
  formatter.BeginArray("rules");
  for (const auto& rule : rules)
    formatter.AddArrayItem(RuleText(rule));
  formatter.EndArray();
  formatter.AddField("lyra_layout", std::string(lyra ? "valid" : "absent"));
  formatter.AddField("changed_tile16_count", static_cast<int>(changes.size()));
  formatter.BeginArray("changes");
  for (const auto& change : changes) {
    formatter.BeginObject();
    formatter.AddField("tile16", Hex(change.tile16, 3));
    formatter.BeginArray("old");
    for (uint16_t word : change.old_words)
      formatter.AddArrayItem(Hex(word, 4));
    formatter.EndArray();
    formatter.BeginArray("new");
    for (uint16_t word : change.new_words)
      formatter.AddArrayItem(Hex(word, 4));
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.BeginArray("lyra_crc_refreshed");
  for (const auto& entry : refreshed)
    AddCrcEntry(formatter, entry);
  formatter.EndArray();
  if (output.has_value()) {
    formatter.AddField("output", output->string());
    formatter.AddField("verified_reload", verified);
  }
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// overworld-tile16-define
// ---------------------------------------------------------------------------

namespace {

constexpr uint16_t kPaletteMask = (kPaletteCount - 1) << kPaletteShift;
constexpr uint16_t kPriorityBit = 0x2000;
constexpr uint16_t kHFlipBit = 0x4000;
constexpr uint16_t kVFlipBit = 0x8000;

using QuadWords = std::array<uint16_t, 4>;

struct Tile16Define {
  int index = 0;
  std::string name;
  bool auto_id = false;
  int id = -1;
  QuadWords words{};
  std::optional<QuadWords> before;
  QuadWords old_words{};
};

absl::StatusOr<int> DefsHexInt(const nlohmann::json& value,
                               const std::string& what) {
  if (value.is_number_integer()) {
    if (value < 0 || value > std::numeric_limits<int>::max()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s must fit a nonnegative integer", what));
    }
    return value.get<int>();
  }
  int parsed = 0;
  if (value.is_string() &&
      ::yaze::util::ParseHexString(value.get<std::string>(), &parsed)) {
    return parsed;
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("%s must be a hex string or an integer", what));
}

absl::StatusOr<bool> DefsFlag(const nlohmann::json& quad,
                              std::initializer_list<const char*> keys,
                              const std::string& what) {
  for (const char* key : keys) {
    if (!quad.contains(key))
      continue;
    const auto& value = quad[key];
    if (value.is_boolean())
      return value.get<bool>();
    if (value.is_number_integer() && (value == 0 || value == 1)) {
      return value.get<int>() == 1;
    }
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.%s must be true/false or 0/1", what, key));
  }
  return false;
}

// A quadrant is a raw word (number or hex string) or
// {char, pal|palette, pri|priority, h|hflip, v|vflip}.
absl::StatusOr<uint16_t> ParseQuadWord(const nlohmann::json& quad,
                                       const std::string& what) {
  if (!quad.is_object()) {
    ASSIGN_OR_RETURN(const int word, DefsHexInt(quad, what));
    if (word < 0 || word > 0xFFFF) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s word must be 0000-FFFF", what));
    }
    return static_cast<uint16_t>(word);
  }
  if (!quad.contains("char")) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s needs \"char\" (hex tile8 id)", what));
  }
  ASSIGN_OR_RETURN(const int tile8, DefsHexInt(quad["char"], what + ".char"));
  if (tile8 < 0 || tile8 >= kCharCount) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.char must be 000-3FF", what));
  }
  int palette = 0;
  for (const char* key : {"pal", "palette"}) {
    if (!quad.contains(key))
      continue;
    if (!quad[key].is_number_integer() || quad[key] < 0 ||
        quad[key] >= kPaletteCount) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.%s must be an integer 0-7", what, key));
    }
    palette = quad[key].get<int>();
  }
  ASSIGN_OR_RETURN(const bool priority,
                   DefsFlag(quad, {"pri", "priority"}, what));
  ASSIGN_OR_RETURN(const bool hflip, DefsFlag(quad, {"h", "hflip"}, what));
  ASSIGN_OR_RETURN(const bool vflip, DefsFlag(quad, {"v", "vflip"}, what));
  return static_cast<uint16_t>(
      tile8 | (palette << kPaletteShift) | (priority ? kPriorityBit : 0) |
      (hflip ? kHFlipBit : 0) | (vflip ? kVFlipBit : 0));
}

absl::StatusOr<QuadWords> ParseQuadWords(const nlohmann::json& value,
                                         const std::string& what) {
  if (!value.is_array() || value.size() != 4) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s must be an array of 4 quadrants (TL, TR, BL, BR)", what));
  }
  QuadWords words{};
  for (size_t q = 0; q < 4; ++q) {
    ASSIGN_OR_RETURN(
        words[q],
        ParseQuadWord(value[q],
                      absl::StrFormat("%s[%d]", what, static_cast<int>(q))));
  }
  return words;
}

absl::StatusOr<nlohmann::json> LoadDefsJson(const std::string& arg) {
  std::string text = arg;
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == std::string::npos ||
      (text[first] != '[' && text[first] != '{')) {
    std::ifstream file(arg, std::ios::binary);
    if (!file) {
      return absl::NotFoundError(
          absl::StrFormat("Cannot read --defs file: %s", arg));
    }
    text.assign(std::istreambuf_iterator<char>(file),
                std::istreambuf_iterator<char>());
  }
  nlohmann::json doc = nlohmann::json::parse(text, nullptr, false);
  if (doc.is_discarded())
    return absl::InvalidArgumentError("--defs is not valid JSON");
  if (doc.is_object() && doc.contains("tiles"))
    doc = doc["tiles"];
  if (!doc.is_array() || doc.empty()) {
    return absl::InvalidArgumentError(
        "--defs must be a non-empty array of Tile16 definitions "
        "(or an object with a \"tiles\" array)");
  }
  return doc;
}

absl::StatusOr<Tile16Define> ParseTile16Define(const nlohmann::json& entry,
                                               int index) {
  const std::string where = absl::StrFormat("defs[%d]", index);
  if (!entry.is_object()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be an object", where));
  }
  Tile16Define def;
  def.index = index;
  if (entry.contains("name") && entry["name"].is_string())
    def.name = entry["name"].get<std::string>();
  if (!entry.contains("id")) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s needs \"id\" (hex or \"auto\")", where));
  }
  if (entry["id"].is_string() &&
      absl::EqualsIgnoreCase(entry["id"].get<std::string>(), "auto")) {
    def.auto_id = true;
  } else {
    ASSIGN_OR_RETURN(def.id, DefsHexInt(entry["id"], where + ".id"));
  }
  if (entry.contains("before")) {
    ASSIGN_OR_RETURN(def.before,
                     ParseQuadWords(entry["before"], where + ".before"));
  }
  if (entry.contains("palette")) {
    if (def.auto_id || !def.before || entry.contains("quads") ||
        entry.contains("words")) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.palette needs an explicit id and before, and "
                          "excludes quads and words",
                          where));
    }
    const auto& row = entry["palette"];
    if (!row.is_number_integer() || row < 0 || row >= kPaletteCount) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.palette must be an integer 0-7", where));
    }
    const int palette_bits = row.get<int>() << kPaletteShift;
    for (size_t q = 0; q < def.words.size(); ++q) {
      def.words[q] = ((*def.before)[q] & ~kPaletteMask) | palette_bits;
    }
  } else {
    const char* quads_key = entry.contains("quads") ? "quads" : "words";
    if (!entry.contains(quads_key)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s needs four quads or a guarded palette row", where));
    }
    ASSIGN_OR_RETURN(def.words,
                     ParseQuadWords(entry[quads_key], where + "." + quads_key));
  }
  return def;
}

void AddWords(resources::OutputFormatter& formatter, const char* key,
              const QuadWords& words) {
  formatter.BeginArray(key);
  for (uint16_t word : words)
    formatter.AddArrayItem(Hex(word, 4));
  formatter.EndArray();
}

}  // namespace

resources::CommandHandler::Descriptor
OverworldTile16DefineCommandHandler::Describe() const {
  Descriptor descriptor;
  descriptor.display_name = "Overworld Tile16 Define";
  descriptor.summary =
      "Define four Tile8 quadrants or set one palette row on a guarded Tile16. "
      "Dry run by default. --out writes a verified copy.";
  descriptor.todo_reference = "todo#oracle-z3ed-behavior";
  descriptor.entries = {
      {"--defs",
       "JSON entries: {id, quads[4], before?, name?} or {id, before[4], "
       "palette: 0..7}",
       ""},
      {"--world",
       "Target Tile16 table world: 0|lw (shared, default), 1|dw (OOST World "
       "1), "
       "or 2|sw (OOST World 2)",
       ""},
      {"--out", "Write the edited image to this new file", ""},
      {"--pins",
       "Repeatable or comma-separated Tile16 pin manifest path(s) (also "
       "auto-discovered from --project-context/--project/--asm-root)",
       ""},
      {"--project",
       "Optional project/code path to auto-discover Data/*tile16_pins.json",
       ""},
      {"--asm-root",
       "Exclude ASM Tile16 constants/defines/tables and auto-discover "
       "Data/*tile16_pins.json under this directory",
       ""},
      {"--alloc-from", "Lowest hex ID \"auto\" may take (default 0)", ""},
      {"--allow-pinned",
       "Allow explicit IDs to overwrite pinned or event-overlay Tile16 slots",
       ""},
      {"--allow-lyra-layout-writes",
       "Admit revision-5 Lyra layout writes; alias of "
       "--experimental-page-tile16",
       ""},
  };
  return descriptor;
}

absl::Status OverworldOverlayGridCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& p,
    resources::OutputFormatter& result) {
  RETURN_IF_ERROR(ValidateArgs(p));
  if (!rom || !rom->is_loaded() || !p.HasLyraWriteAdmission())
    return absl::FailedPreconditionError("Requires admitted native ROM");
  int id = 0;
  if (!util::ParseHexString(*p.GetString("overlay"), &id) || id < 0x90 ||
      id > 0x9F)
    return absl::InvalidArgumentError("Expected overlay 90-9F");
  auto image = rom->vector();
  constexpr size_t base = 0x2EE000, end = base + 0x7C0;
  ASSIGN_OR_RETURN(auto header, zelda3::InspectOosvHeader(*rom));
  if (!header || image.size() < end || image[base + 14] != 'Y' ||
      image[base + 15] != 'A' || header->map32_high_ptrs_pc != base + 32 ||
      header->map32_low_ptrs_pc != base + 80 || header->base_overlay_id != 0x90)
    return absl::FailedPreconditionError("Requires Yaze-owned OOSV v1 storage");
  auto* target = header->FindEntry(id);
  if (!target || !std::any_of(header->entries.begin(), header->entries.end(),
                              [&](const auto& e) {
                                return e.populated && e.overlay_id != id &&
                                       e.high_pc == target->high_pc &&
                                       e.low_pc == target->low_pc;
                              }))
    return absl::FailedPreconditionError(
        "Only a shared populated stream pair can be detached");
  ASSIGN_OR_RETURN(auto grid, LoadDefsJson(*p.GetString("grid")));
  if (grid.size() != 16)
    return absl::InvalidArgumentError("Expected 16 rows");
  Rom model(*rom);
  model.AdoptExperimentalPageTile16(*rom);
  zelda3::Overworld world(&model);
  RETURN_IF_ERROR(world.Load(&model));
  const auto count = world.tiles32_unique().size();
  std::array<uint16_t, 256> cells{};
  size_t i = 0;
  for (const auto& row : grid) {
    if (!row.is_array() || row.size() != 16)
      return absl::InvalidArgumentError("Expected 16 columns");
    for (const auto& value : row) {
      int n = 0;
      if (!value.is_string() ||
          !util::ParseHexString(value.get<std::string>(), &n) || n < 0 ||
          static_cast<size_t>(n) >= count)
        return absl::InvalidArgumentError("Invalid Map32 hex ID");
      cells[i++] = n;
    }
  }
  size_t cursor = end;
  while (cursor > base + 256 && !image[cursor - 1])
    --cursor;
  for (const auto& e : header->entries)
    if (e.populated && (e.high_pc < base + 256 || e.low_pc < base + 256 ||
                        e.high_pc >= cursor || e.low_pc >= cursor))
      return absl::FailedPreconditionError("Stream outside authored pool");
  const size_t start = cursor;
  for (int plane = 0; plane < 2; ++plane) {
    std::array<uint8_t, 256> raw{};
    for (size_t k = 0; k < cells.size(); ++k)
      raw[k] = plane ? cells[k] & 255 : cells[k] >> 8;
    int size = 0;
    auto packed = gfx::HyruleMagicCompress(raw.data(), 256, &size, 1);
    if (packed.empty() || packed.size() + cursor > end || packed.back() != 255)
      return absl::ResourceExhaustedError(
          "Overlay exceeds free OOSV stream space");
    const auto ptr = base + 32 + plane * 48 + 3 * (id - 0x90);
    const uint32_t snes = 0x5DE000 + cursor - base;
    for (int b = 0; b < 3; ++b)
      image[ptr + b] = (snes >> (8 * b)) & 255;
    std::copy(packed.begin(), packed.end(), image.begin() + cursor);
    cursor += packed.size();
  }
  ASSIGN_OR_RETURN(auto next, zelda3::InspectOosvHeader(image));
  if (!next)
    return absl::DataLossError("Lost OOSV header");
  for (const auto& e : header->entries) {
    if (!e.populated)
      continue;
    const auto* after = next->FindEntry(e.overlay_id);
    if (!after)
      return absl::DataLossError("Lost OOSV entry");
    ASSIGN_OR_RETURN(auto old, zelda3::DecodeOosvOverlayTile32(*rom, e));
    ASSIGN_OR_RETURN(auto decoded,
                     zelda3::DecodeOosvOverlayTile32(image, *after));
    if (decoded != (e.overlay_id == id ? cells : old))
      return absl::DataLossError("OOSV layout roundtrip failed");
  }
  result.AddField("stream_bytes", static_cast<int>(cursor - start));
  result.AddField("remaining_bytes", static_cast<int>(end - cursor));
  if (auto out = p.GetString("out")) {
    ASSIGN_OR_RETURN(auto path, resources::ResolveStableArtifactPath(*out));
    if (std::filesystem::exists(path) ||
        std::filesystem::exists(path.string() + ".partial"))
      return absl::AlreadyExistsError("Choose a new output path");
    RETURN_IF_ERROR(WriteImageCopy(*rom, image, path, ContextFromRom(rom)));
    result.AddField("output", path.string());
  }
  return absl::OkStatus();
}

absl::Status OverworldTile16DefineCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto defs = parser.GetString("defs");
  if (!defs.has_value() || defs->empty()) {
    return absl::InvalidArgumentError("--defs=<file.json|json> is required");
  }
  if (const auto from = parser.GetString("alloc-from"); from.has_value()) {
    int value = 0;
    if (!::yaze::util::ParseHexString(*from, &value)) {
      return absl::InvalidArgumentError("--alloc-from must be a hex ID");
    }
  }
  if (const auto out = OutputArg(parser); out.has_value() && out->empty()) {
    return absl::InvalidArgumentError("--out must name a file");
  }
  return absl::OkStatus();
}

absl::Status OverworldTile16DefineCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  return ExecuteWithContext(rom, parser, formatter, ContextFromRom(rom));
}

absl::Status OverworldTile16DefineCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  ASSIGN_OR_RETURN(const nlohmann::json doc,
                   LoadDefsJson(*parser.GetString("defs")));
  int alloc_from = 0;
  if (const auto from = parser.GetString("alloc-from"); from.has_value()) {
    ::yaze::util::ParseHexString(*from, &alloc_from);
  }
  const auto asm_root = parser.GetString("asm-root");
  const bool allow_pinned =
      parser.HasFlag("allow-pinned") || parser.HasFlag("allow-shared-redefine");
  std::optional<std::filesystem::path> output;
  if (const auto out = OutputArg(parser); out.has_value()) {
    ASSIGN_OR_RETURN(output, resources::ResolveStableArtifactPath(*out));
    RETURN_IF_ERROR(resources::RejectArtifactRomAliases("--out", *output,
                                                        invocation_context));
  }
  ASSIGN_OR_RETURN(const Tile16Table table,
                   ResolveTile16Table(rom, parser, "overworld-tile16-define"));

  ASSIGN_OR_RETURN(const overworld::Tile16Users protected_ids,
                   overworld::ResolveTile16Protection(
                       *rom, project_, parser.GetString("project"), asm_root,
                       parser.GetStrings("pins")));
  int pinned_excluded_count = 0;
  for (const auto& [pinned_id, _] : protected_ids) {
    if (pinned_id < table.count) {
      ++pinned_excluded_count;
    }
  }

  // Every problem is collected; any problem refuses the whole batch.
  std::vector<std::string> problems;
  std::vector<Tile16Define> defs;
  std::set<int> explicit_ids;
  int auto_count = 0;
  for (size_t i = 0; i < doc.size(); ++i) {
    auto parsed = ParseTile16Define(doc[i], static_cast<int>(i));
    if (!parsed.ok()) {
      problems.push_back(std::string(parsed.status().message()));
      continue;
    }
    Tile16Define def = std::move(*parsed);
    if (def.auto_id) {
      ++auto_count;
    } else if (def.id < 0 || def.id >= table.count) {
      problems.push_back(absl::StrFormat(
          "defs[%d]: id 0x%X is outside the %d-entry tile16 table", def.index,
          def.id, table.count));
      continue;
    } else if (!explicit_ids.insert(def.id).second) {
      problems.push_back(absl::StrFormat(
          "defs[%d]: id 0x%03X appears more than once", def.index, def.id));
      continue;
    }
    defs.push_back(std::move(def));
  }

  overworld::FreeTile16Stats free_stats;
  int free_candidates = 0;
  if (auto_count > 0) {
    ASSIGN_OR_RETURN(const auto free_ids, overworld::CollectFreeTile16Ids(
                                              rom, protected_ids, asm_root,
                                              table.count, &free_stats));
    auto next = free_ids.begin();
    for (auto& def : defs) {
      if (!def.auto_id)
        continue;
      while (next != free_ids.end() &&
             (*next < alloc_from || explicit_ids.count(*next))) {
        ++next;
      }
      if (next == free_ids.end()) {
        problems.push_back(absl::StrFormat(
            "defs[%d]: no free tile16 ID left at or above 0x%03X", def.index,
            alloc_from));
        continue;
      }
      def.id = *next++;
    }
    for (uint16_t id : free_ids) {
      if (id >= alloc_from && !explicit_ids.count(id))
        ++free_candidates;
    }
  }

  std::vector<uint8_t> staged = rom->vector();
  RETURN_IF_ERROR(table.ValidateBounds(staged.size()));
  int changed_count = 0;
  for (auto& def : defs) {
    if (def.id < 0)
      continue;
    const size_t base = table.EntryOffset(def.id);
    for (size_t q = 0; q < 4; ++q)
      def.old_words[q] = ReadWord(staged, base + q * 2);
    if (def.before.has_value() && *def.before != def.old_words) {
      problems.push_back(
          absl::StrFormat("defs[%d]: id 0x%03X before guard mismatch (rom has "
                          "%04X %04X %04X %04X)",
                          def.index, def.id, def.old_words[0], def.old_words[1],
                          def.old_words[2], def.old_words[3]));
    }
    if (def.old_words != def.words) {
      ++changed_count;
      if (!def.auto_id && !allow_pinned) {
        if (const auto it = protected_ids.find(static_cast<uint16_t>(def.id));
            it != protected_ids.end()) {
          problems.push_back(absl::StrFormat(
              "defs[%d]: id 0x%03X is protected by tile16_pins/event_overlay "
              "(%s); pass --allow-pinned to override",
              def.index, def.id, absl::StrJoin(it->second, ", ")));
        }
      }
    }
  }

  formatter.AddField("mode", std::string(output ? "copy" : "dry-run"));
  formatter.AddField("world", table.world);
  formatter.AddField("tile16_table_pc", Hex(table.pc, 6));
  if (table.split_16k) {
    formatter.AddField("tile16_table_hi_pc", Hex(table.hi_pc, 6));
  }
  formatter.AddField("tile16_table_source", table.source);
  formatter.AddField("tile16_table_count", table.count);
  formatter.AddField("lyra_layout",
                     std::string(table.lyra ? "valid" : "absent"));
  formatter.AddField("pinned_excluded_count", pinned_excluded_count);
  formatter.AddField("def_count", static_cast<int>(doc.size()));
  formatter.AddField("auto_count", auto_count);
  if (auto_count > 0) {
    formatter.AddField("alloc_from", Hex(alloc_from, 3));
    formatter.AddField("free_candidates", free_candidates);
    formatter.AddField("screens_scanned", free_stats.screens_scanned);
    if (asm_root.has_value()) {
      formatter.AddField("asm_root", *asm_root);
      formatter.AddField("asm_files_scanned", free_stats.asm_files_scanned);
    }
    if (free_candidates <= 16) {
      formatter.AddField(
          "allocation_pressure",
          "Tile16 free pool is tight; run overworld-tile16-workspace / "
          "overworld-tile16-reuse-audit and prefer remap/reuse before define");
    }
  }
  formatter.AddField("problem_count", static_cast<int>(problems.size()));
  if (!problems.empty()) {
    formatter.BeginArray("problems");
    for (const auto& problem : problems)
      formatter.AddArrayItem(problem);
    formatter.EndArray();
    formatter.AddField("write_status", std::string("refused"));
    return absl::FailedPreconditionError(absl::StrFormat(
        "overworld-tile16-define refused: %d problem(s); nothing written",
        static_cast<int>(problems.size())));
  }

  for (const auto& def : defs) {
    const size_t base = table.EntryOffset(def.id);
    for (size_t q = 0; q < 4; ++q) {
      staged[base + q * 2] = static_cast<uint8_t>(def.words[q]);
      staged[base + q * 2 + 1] = static_cast<uint8_t>(def.words[q] >> 8);
    }
  }
  std::vector<rom::LyraCrcEntry> refreshed;
  RETURN_IF_ERROR(RefreshTile16TableCrcs(staged, table, &refreshed));

  bool verified = false;
  if (output.has_value()) {
    RETURN_IF_ERROR(WriteImageCopy(*rom, staged, *output, invocation_context));
    verified = true;
  }

  formatter.AddField("changed_tile16_count", changed_count);
  formatter.BeginArray("tiles");
  for (const auto& def : defs) {
    formatter.BeginObject();
    formatter.AddField("index", def.index);
    if (!def.name.empty())
      formatter.AddField("name", def.name);
    formatter.AddField("tile16", Hex(def.id, 3));
    formatter.AddField("allocated", def.auto_id);
    formatter.AddField("changed", def.old_words != def.words);
    AddWords(formatter, "old", def.old_words);
    AddWords(formatter, "new", def.words);
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.BeginArray("lyra_crc_refreshed");
  for (const auto& entry : refreshed)
    AddCrcEntry(formatter, entry);
  formatter.EndArray();
  if (output.has_value()) {
    formatter.AddField("output", output->string());
    formatter.AddField("verified_reload", verified);
  }
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// lyra-crc-check
// ---------------------------------------------------------------------------

resources::CommandHandler::Descriptor LyraCrcCheckCommandHandler::Describe()
    const {
  Descriptor descriptor;
  descriptor.display_name = "Lyra CRC Check";
  descriptor.summary =
      "List stale OOSOW192 directory entry CRCs and the descriptor CRC. "
      "Nonzero exit when any CRC is stale.";
  descriptor.todo_reference = "todo#oracle-z3ed-behavior";
  return descriptor;
}

absl::Status LyraCrcCheckCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser&,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  const auto& image = rom->vector();
  ASSIGN_OR_RETURN(const auto report,
                   rom::CheckLyraLayoutCrcs(image.data(), image.size()));
  AddCrcReport(formatter, report);
  if (report.stale()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Lyra CRCs are stale: %d entr%s, descriptor %s. `z3ed "
        "lyra-crc-refresh --rom=<image> --out=<copy>` writes a refreshed copy.",
        report.stale_entry_count(),
        report.stale_entry_count() == 1 ? "y" : "ies",
        report.descriptor_stale() ? "stale" : "current"));
  }
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// lyra-crc-refresh
// ---------------------------------------------------------------------------

resources::CommandHandler::Descriptor LyraCrcRefreshCommandHandler::Describe()
    const {
  Descriptor descriptor;
  descriptor.display_name = "Lyra CRC Refresh";
  descriptor.summary =
      "Write a copy with recomputed OOSOW192 entry CRCs and descriptor CRC. "
      "Only those CRC fields change; the input is never written.";
  descriptor.todo_reference = "todo#oracle-z3ed-behavior";
  descriptor.entries = {
      {"--out", "Required: new file for the refreshed image", ""},
  };
  return descriptor;
}

absl::Status LyraCrcRefreshCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto out = OutputArg(parser);
  if (!out.has_value() || out->empty()) {
    return absl::InvalidArgumentError(
        "--out=<copy.sfc> is required; lyra-crc-refresh never writes in place");
  }
  return absl::OkStatus();
}

absl::Status LyraCrcRefreshCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  return ExecuteWithContext(rom, parser, formatter, ContextFromRom(rom));
}

absl::Status LyraCrcRefreshCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  ASSIGN_OR_RETURN(const auto output,
                   resources::ResolveStableArtifactPath(*OutputArg(parser)));
  RETURN_IF_ERROR(
      resources::RejectArtifactRomAliases("--out", output, invocation_context));
  rom::LyraCrcReport before;
  ASSIGN_OR_RETURN(const auto staged,
                   rom::RefreshLyraLayoutCrcs(rom->vector(), &before));
  ASSIGN_OR_RETURN(const auto after,
                   rom::CheckLyraLayoutCrcs(staged.data(), staged.size()));
  if (after.stale()) {
    return absl::InternalError("Refreshed Lyra image still has stale CRCs");
  }
  RETURN_IF_ERROR(WriteImageCopy(*rom, staged, output, invocation_context));

  formatter.AddField("mode", std::string("refresh"));
  formatter.AddField("unchanged", !before.stale());
  formatter.BeginObject("before");
  AddCrcReport(formatter, before);
  formatter.EndObject();
  formatter.AddField("descriptor_crc_after", Hex(after.descriptor_stored, 8));
  formatter.AddField("output", output.string());
  formatter.AddField("verified_reload", true);
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
