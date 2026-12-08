#include "cli/handlers/graphics/gfx_source_import_commands.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "cli/handlers/game/overworld_structure_audits.h"
#include "cli/handlers/graphics/kit_page_import_commands.h"
#include "core/gfx_sheet_source.h"
#include "nlohmann/json.hpp"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld.h"

namespace yaze {
namespace cli {
namespace handlers {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::ordered_json;

constexpr char kSpec[] = "Data/graphics/source_sprite_sheets.json";
constexpr char kD4Spec[] = "Data/graphics/d4_zora_sprite_sheets.json";
constexpr char kClaims[] = "Data/graphics/window_sheet_claims.json";
constexpr int kSheetPixels = 128 * 32;
constexpr int kSheetChars = 64;

absl::StatusOr<std::string> ReadText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return absl::NotFoundError("Cannot read " + path.string());
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

absl::Status WriteAtomic(const fs::path& path, const std::string& bytes) {
  const fs::path temp = path.string() + ".yaze-tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())))
      return absl::InternalError("Cannot write " + temp.string());
  }
  std::error_code ec;
  fs::rename(temp, path, ec);
  if (ec)
    return absl::InternalError("Cannot replace " + path.string() + ": " +
                               ec.message());
  ASSIGN_OR_RETURN(const auto readback, ReadText(path));
  if (readback != bytes)
    return absl::DataLossError("Readback differs: " + path.string());
  return absl::OkStatus();
}

absl::StatusOr<int> ParseHexByte(std::string_view text, const char* what) {
  text = absl::StripAsciiWhitespace(text);
  if (!absl::ConsumePrefix(&text, "0x") && !absl::ConsumePrefix(&text, "0X"))
    absl::ConsumePrefix(&text, "$");
  if (text.empty() || text.size() > 2)
    return absl::InvalidArgumentError(absl::StrCat("Invalid ", what));
  int value = 0;
  for (char c : text) {
    if (!absl::ascii_isxdigit(static_cast<unsigned char>(c)))
      return absl::InvalidArgumentError(absl::StrCat(what, " is hex: ", text));
    value = value * 16 + (absl::ascii_isdigit(static_cast<unsigned char>(c))
                              ? c - '0'
                              : absl::ascii_tolower(c) - 'a' + 10);
  }
  return value;
}

absl::StatusOr<int> JsonSheetId(const Json& value) {
  if (value.is_number_integer())
    return value.get<int>();
  if (value.is_string())
    return ParseHexByte(value.get<std::string>(), "global_sheet");
  return absl::InvalidArgumentError("global_sheet must be a number or string");
}

std::string Hex2(int value) {
  return absl::StrFormat("%02X", value);
}

std::string ClaimKey(int world, int sheet) {
  return absl::StrFormat("W%d $%02X", world, sheet);
}

std::vector<int> AllChars() {
  std::vector<int> all(kSheetChars);
  for (int i = 0; i < kSheetChars; ++i)
    all[i] = i;
  return all;
}

bool CharDiffers(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b,
                 int c) {
  const int ox = (c % 16) * 8, oy = (c / 16) * 8;
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x)
      if (a[(oy + y) * 128 + ox + x] != b[(oy + y) * 128 + ox + x])
        return true;
  return false;
}

absl::StatusOr<std::vector<uint8_t>> HexBytes(const std::string& hex) {
  if (hex.size() != 128)
    return absl::InvalidArgumentError("collision_attributes_hex must be 128");
  std::vector<uint8_t> out;
  for (size_t i = 0; i < hex.size(); i += 2) {
    ASSIGN_OR_RETURN(const int b,
                     ParseHexByte(hex.substr(i, 2), "collision byte"));
    out.push_back(static_cast<uint8_t>(b));
  }
  return out;
}

// Source paths stay under Data/graphics: relative, no "..", a .txt sheet.
absl::StatusOr<fs::path> CheckNewSource(const fs::path& spec_dir,
                                        const std::string& name) {
  const fs::path relative(name);
  if (name.empty() || relative.is_absolute())
    return absl::InvalidArgumentError("--source must be relative");
  for (const auto& part : relative)
    if (part == "..")
      return absl::InvalidArgumentError("--source must not contain ..");
  if (relative.extension() != ".txt")
    return absl::InvalidArgumentError("--source must be a .txt sheet");
  std::error_code ec;
  const fs::path full = spec_dir / relative;
  if (fs::exists(full, ec))
    return absl::AlreadyExistsError(
        "--source already exists; pick a new file: " + full.string());
  return full;
}

}  // namespace

absl::StatusOr<RgbColor> ParseRgb(std::string_view text) {
  text = absl::StripAsciiWhitespace(text);
  absl::ConsumePrefix(&text, "#");
  if (text.size() != 6)
    return absl::InvalidArgumentError(absl::StrCat("Color is #rrggbb: ", text));
  RgbColor rgb{};
  for (int i = 0; i < 3; ++i) {
    ASSIGN_OR_RETURN(const int v, ParseHexByte(text.substr(i * 2, 2), "color"));
    rgb[i] = static_cast<uint8_t>(v);
  }
  return rgb;
}

absl::StatusOr<std::array<std::optional<RgbColor>, 8>> ParseRowColors(
    const std::string& text) {
  std::array<std::optional<RgbColor>, 8> colors{};
  const std::vector<std::string> parts = absl::StrSplit(text, ',');
  if (parts.size() != 7)
    return absl::InvalidArgumentError(
        "--colors lists 7 colors for indices 1-7 (\"-\" skips an index)");
  for (int i = 0; i < 7; ++i) {
    if (absl::StripAsciiWhitespace(parts[i]) == "-")
      continue;
    ASSIGN_OR_RETURN(colors[i + 1], ParseRgb(parts[i]));
  }
  return colors;
}

absl::StatusOr<RowRemap> RemapToRowColors(
    const util::PngImage& png,
    const std::array<std::optional<RgbColor>, 8>& colors,
    const std::optional<RgbColor>& transparent, int max_error) {
  RowRemap out;
  const size_t count = static_cast<size_t>(png.width) * png.height;
  out.indices.assign(count, 0);
  double total = 0;
  int opaque = 0;
  for (size_t p = 0; p < count; ++p) {
    std::array<int, 4> rgba{};
    if (png.indexed) {
      const uint8_t i = png.indices[p];
      if (i >= png.palette.size())
        return absl::InvalidArgumentError("PNG index outside its palette");
      for (int k = 0; k < 4; ++k)
        rgba[k] = png.palette[i][k];
    } else {
      for (int k = 0; k < 4; ++k)
        rgba[k] = png.rgba[p * 4 + k];
    }
    if (rgba[3] < 128)
      continue;
    if (transparent.has_value() && rgba[0] == (*transparent)[0] &&
        rgba[1] == (*transparent)[1] && rgba[2] == (*transparent)[2])
      continue;
    int best = -1, best_distance = 0;
    for (int i = 1; i < 8; ++i) {
      if (!colors[i])
        continue;
      int distance = 0;
      for (int k = 0; k < 3; ++k)
        distance = std::max(distance, std::abs(rgba[k] - (*colors[i])[k]));
      if (best < 0 || distance < best_distance) {
        best = i;
        best_distance = distance;
      }
    }
    if (best < 0)
      return absl::InvalidArgumentError("--colors names no color");
    out.indices[p] = static_cast<uint8_t>(best);
    out.max_error = std::max(out.max_error, best_distance);
    if (best_distance > max_error)
      ++out.pixels_over;
    total += best_distance;
    ++opaque;
  }
  out.mean_error = opaque ? static_cast<int>(total / opaque + 0.5) : 0;
  return out;
}

std::vector<uint8_t> DecodeSnes3bppSheet(const std::vector<uint8_t>& snes) {
  std::vector<uint8_t> pixels(kSheetPixels, 0);
  for (int t = 0;
       t < kSheetChars && (t + 1) * 24 <= static_cast<int>(snes.size()); ++t) {
    const uint8_t* tile = snes.data() + t * 24;
    const int ox = (t % 16) * 8, oy = (t / 16) * 8;
    for (int y = 0; y < 8; ++y) {
      const uint8_t p0 = tile[y * 2], p1 = tile[y * 2 + 1], p2 = tile[16 + y];
      for (int x = 0; x < 8; ++x) {
        const int bit = 7 - x;
        pixels[(oy + y) * 128 + ox + x] =
            static_cast<uint8_t>(((p0 >> bit) & 1) | (((p1 >> bit) & 1) << 1) |
                                 (((p2 >> bit) & 1) << 2));
      }
    }
  }
  return pixels;
}

std::string FormatWindowSheetClaims(
    const std::string& why,
    const std::map<std::string, std::vector<std::string>>& claims) {
  std::vector<std::pair<std::string, std::vector<std::string>>> rows(
      claims.begin(), claims.end());
  // "W0 $E3" sorts by world, then sheet, already as text.
  std::string out = "{\n  \"why\": " + Json(why).dump() + ",\n  \"claims\": {";
  for (size_t i = 0; i < rows.size(); ++i) {
    std::vector<std::string> quoted;
    for (const auto& map : rows[i].second)
      quoted.push_back(Json(map).dump());
    out +=
        absl::StrCat(i == 0 ? "\n" : ",\n", "    ", Json(rows[i].first).dump(),
                     ": [", absl::StrJoin(quoted, ", "), "]");
  }
  out += rows.empty() ? "}\n}\n" : "\n  }\n}\n";
  return out;
}

absl::StatusOr<std::map<int, std::string>> ParseExpectedTileTypes(
    const std::string& text) {
  static const std::set<std::string> kClasses = {
      "walkable", "shallow_water", "deep_water", "ledge",
      "pit",      "interactive",   "solid"};
  std::map<int, std::string> expected;
  for (std::string_view group : absl::StrSplit(text, ',')) {
    const auto eq = group.find('=');
    if (eq == std::string_view::npos)
      return absl::InvalidArgumentError(
          "--expect-types groups are <chars>=<class>");
    const std::string cls(absl::StripAsciiWhitespace(group.substr(eq + 1)));
    if (!kClasses.contains(cls))
      return absl::InvalidArgumentError("Unknown tile class: " + cls);
    const std::string_view chars = group.substr(0, eq);
    const auto dash = chars.find('-');
    ASSIGN_OR_RETURN(const int lo, ParseHexByte(chars.substr(0, dash),
                                                "--expect-types char"));
    int hi = lo;
    if (dash != std::string_view::npos) {
      ASSIGN_OR_RETURN(
          hi, ParseHexByte(chars.substr(dash + 1), "--expect-types char"));
    }
    if (hi < lo || hi >= kSheetChars)
      return absl::InvalidArgumentError("--expect-types chars are 00-3F");
    for (int c = lo; c <= hi; ++c) {
      if (expected.contains(c))
        return absl::InvalidArgumentError("Repeated char in --expect-types");
      expected[c] = cls;
    }
  }
  return expected;
}

bool GfxSourceImportCommandHandler::RequiresRomForArgs(
    const resources::ArgumentParser& parser) const {
  // --slot reads the ROM's type table only when the row has no
  // collision_attributes, so it loads the ROM only when --rom is given.
  return parser.GetString("base-sheet").has_value() ||
         parser.GetString("rom").has_value();
}

resources::CommandHandler::Descriptor GfxSourceImportCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "gfx-source-import";
  desc.summary =
      "Write one world's OOSG per-world sheet row ($DF-$FE) from an indexed "
      "PNG: source text, decoded_sha256 and map claims, with protected chars, "
      "collision-type checks, dry-run and readback.";
  return desc;
}

absl::Status GfxSourceImportCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"project", "sheet", "world", "png"}));
  if (parser.HasFlag("dry-run") == parser.HasFlag("write"))
    return absl::InvalidArgumentError(
        "Pass exactly one of --dry-run or --write");
  if (parser.GetString("expect-types").has_value() &&
      !parser.GetString("slot").has_value())
    return absl::InvalidArgumentError("--expect-types needs --slot");
  return absl::OkStatus();
}

absl::Status GfxSourceImportCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const fs::path root,
                   ResolveKitCodeRoot(*parser.GetString("project")));
  const fs::path spec_path = root / kSpec;
  const fs::path spec_dir = spec_path.parent_path();
  std::error_code ec;
  if (fs::exists(root / kD4Spec, ec))
    return absl::FailedPreconditionError(
        "A D4 sheet spec exists; gfx-source-import does not edit both specs");

  ASSIGN_OR_RETURN(const int sheet,
                   ParseHexByte(*parser.GetString("sheet"), "--sheet"));
  if (sheet < 0xDF || sheet > 0xFE)
    return absl::OutOfRangeError("--sheet must be an OOSG row $DF-$FE");
  ASSIGN_OR_RETURN(const auto world_enum, zelda3::ParseGfxSheetWindowWorld(
                                              *parser.GetString("world")));
  const int world = static_cast<int>(world_enum);

  ASSIGN_OR_RETURN(const std::string spec_bytes, ReadText(spec_path));
  Json spec;
  try {
    spec = Json::parse(spec_bytes);
  } catch (const std::exception& e) {
    return absl::DataLossError(absl::StrCat("Invalid spec: ", e.what()));
  }
  if (spec.dump(2) + "\n" != spec_bytes)
    return absl::FailedPreconditionError(
        "Spec is not in canonical 2-space JSON; rewriting it would reformat "
        "unrelated rows");

  // Find this (sheet, world) row. A row shared with other worlds, an unscoped
  // row or a flagged variant is refused: editing it would reach other maps.
  Json* entry = nullptr;
  for (auto& e : spec["sheets"]) {
    if (!e.contains("global_sheet"))
      continue;
    ASSIGN_OR_RETURN(const int id, JsonSheetId(e["global_sheet"]));
    if (id != sheet)
      continue;
    if (!e.contains("worlds"))
      return absl::FailedPreconditionError(absl::StrFormat(
          "$%02X has an unscoped row for every world; split it first", sheet));
    std::vector<int> worlds = e["worlds"].get<std::vector<int>>();
    if (std::find(worlds.begin(), worlds.end(), world) == worlds.end())
      continue;
    if (e.contains("flag"))
      return absl::FailedPreconditionError(
          absl::StrFormat("W%d $%02X is a flagged variant (%s); not supported",
                          world, sheet, e["flag"].get<std::string>()));
    if (worlds.size() != 1)
      return absl::FailedPreconditionError(absl::StrFormat(
          "W%d $%02X shares its source with worlds [%s]; split it first", world,
          sheet, absl::StrJoin(worlds, ",")));
    if (entry != nullptr)
      return absl::DataLossError("Duplicate spec rows for this world");
    entry = &e;
  }

  std::vector<uint8_t> before;
  fs::path source_path;
  std::string source_before;
  std::string row_state;
  if (entry != nullptr) {
    if (parser.GetString("base-sheet").has_value() ||
        parser.GetString("source").has_value())
      return absl::InvalidArgumentError(
          "Row exists; --base-sheet and --source only create rows");
    source_path = spec_dir / (*entry)["source"].get<std::string>();
    if (source_path.extension() != ".txt")
      return absl::FailedPreconditionError(
          "gfx-source-import edits .txt source sheets only");
    ASSIGN_OR_RETURN(source_before, ReadText(source_path));
    ASSIGN_OR_RETURN(before, core::GfxSheetSource::DecodeText(source_before));
    if (core::GfxSheetSource::DecodedSha256(before) !=
        (*entry)["decoded_sha256"].get<std::string>())
      return absl::DataLossError(
          "Source pixels disagree with decoded_sha256: " +
          source_path.string());
    row_state = "existing";
  } else {
    const auto base = parser.GetString("base-sheet");
    const auto source = parser.GetString("source");
    const auto why = parser.GetString("why");
    if (!base || !source || !why || why->empty())
      return absl::NotFoundError(absl::StrFormat(
          "No W%d $%02X row; create it with --base-sheet, --source and --why",
          world, sheet));
    if (why->find_first_of("\r\n") != std::string::npos)
      return absl::InvalidArgumentError("--why must be one line");
    if (rom == nullptr || !rom->is_loaded())
      return absl::FailedPreconditionError("--base-sheet needs --rom");
    ASSIGN_OR_RETURN(const int base_id, ParseHexByte(*base, "--base-sheet"));
    if (base_id >= 0xDF)
      return absl::InvalidArgumentError(
          "--base-sheet must be a global ROM sheet below $DF");
    ASSIGN_OR_RETURN(
        const auto snes,
        zelda3::ReadGfxSheetData(*rom, static_cast<uint16_t>(base_id),
                                 zelda3::ResolveActiveGfxSheetTables(
                                     *rom, static_cast<uint16_t>(base_id))));
    if (snes.size() < 0x600)
      return absl::DataLossError("Base sheet is not a 3bpp sheet");
    before = DecodeSnes3bppSheet(snes);
    ASSIGN_OR_RETURN(source_path, CheckNewSource(spec_dir, *source));
    row_state = absl::StrFormat("new (from $%02X)", base_id);
  }

  // PNG: the whole sheet (128 px wide, at least 32 rows) or exactly --chars
  // cells, left to right then down.
  std::vector<int> chars = AllChars();
  if (const auto text = parser.GetString("chars")) {
    ASSIGN_OR_RETURN(chars, ParseKitCharList(*text));
    for (int c : chars)
      if (c >= kSheetChars)
        return absl::OutOfRangeError("--chars are 00-3F");
  }
  std::set<int> protect;
  if (const auto text = parser.GetString("protect")) {
    ASSIGN_OR_RETURN(const auto list, ParseKitCharList(*text));
    protect.insert(list.begin(), list.end());
  }
  ASSIGN_OR_RETURN(const auto png_bytes,
                   util::ReadBinaryFile(*parser.GetString("png")));
  ASSIGN_OR_RETURN(auto png, util::DecodePng(png_bytes));
  if (const auto colors_text = parser.GetString("colors")) {
    ASSIGN_OR_RETURN(const auto colors, ParseRowColors(*colors_text));
    std::optional<RgbColor> clear;
    if (const auto text = parser.GetString("transparent")) {
      ASSIGN_OR_RETURN(clear, ParseRgb(*text));
    }
    int max_error = 24;
    if (const auto text = parser.GetString("max-error"))
      max_error = std::atoi(text->c_str());
    ASSIGN_OR_RETURN(const auto remap,
                     RemapToRowColors(png, colors, clear, max_error));
    png.indices = remap.indices;
    png.indexed = true;
    formatter.AddField("remap_max_error", remap.max_error);
    formatter.AddField("remap_mean_error", remap.mean_error);
    formatter.AddField("remap_pixels_over", remap.pixels_over);
    if (remap.pixels_over > 0)
      return absl::FailedPreconditionError(absl::StrFormat(
          "%d pixels are farther than --max-error %d from every row color "
          "(worst %d); pick another row or redraw them",
          remap.pixels_over, max_error, remap.max_error));
  } else if (!png.indexed) {
    return absl::InvalidArgumentError(
        "PNG must be indexed (indices 0-7), or pass --colors");
  }
  const bool whole = png.width == 128 && png.height >= 32;
  const int columns = png.width / 8;
  if (!whole && (png.width % 8 || png.height % 8 ||
                 columns * (png.height / 8) != static_cast<int>(chars.size())))
    return absl::InvalidArgumentError(absl::StrFormat(
        "PNG must be the whole 128x32 sheet or exactly %d cells for --chars",
        chars.size()));
  std::vector<uint8_t> after = before;
  int bad_index = 0;
  for (size_t i = 0; i < chars.size(); ++i) {
    const int c = chars[i];
    const int cell = whole ? c : static_cast<int>(i);
    const int cols = whole ? 16 : columns;
    const int sx = (cell % cols) * 8, sy = (cell / cols) * 8;
    const int dx = (c % 16) * 8, dy = (c / 16) * 8;
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x) {
        const uint8_t v = png.indices[(sy + y) * png.width + sx + x];
        if (v > 7)
          ++bad_index;
        after[(dy + y) * 128 + dx + x] = v & 7;
      }
  }
  if (bad_index > 0)
    return absl::InvalidArgumentError(absl::StrFormat(
        "%d pixels use an index above 7 (3bpp sheets hold 0-7)", bad_index));
  std::vector<int> changed;
  std::vector<std::string> protected_hits;
  for (int c : chars) {
    if (!CharDiffers(before, after, c))
      continue;
    if (protect.contains(c))
      protected_hits.push_back(Hex2(c));
    changed.push_back(c);
  }
  if (!protected_hits.empty())
    return absl::FailedPreconditionError("PNG changes protected chars: " +
                                         absl::StrJoin(protected_hits, ","));

  // Collision: per char of the row's slot. Row attributes win over the
  // ROM's OverworldTileTypes table, as in the compiled game.
  Json types = Json::array();
  std::vector<std::string> type_mismatches;
  if (const auto slot_text = parser.GetString("slot")) {
    const int slot = std::atoi(slot_text->c_str());
    if (slot < 0 || slot > 7)
      return absl::OutOfRangeError("--slot is 0-7");
    std::vector<uint8_t> table(kSheetChars);
    std::string type_source;
    if (entry != nullptr && entry->contains("collision_attributes_hex")) {
      ASSIGN_OR_RETURN(
          table,
          HexBytes((*entry)["collision_attributes_hex"].get<std::string>()));
      type_source = "row collision_attributes";
    } else {
      if (rom == nullptr || !rom->is_loaded())
        return absl::FailedPreconditionError("--slot needs --rom");
      const size_t base =
          static_cast<size_t>(zelda3::overworldTilesType) + slot * kSheetChars;
      if (base + kSheetChars > rom->vector().size())
        return absl::OutOfRangeError("ROM has no OverworldTileTypes table");
      std::copy_n(rom->vector().begin() + base, kSheetChars, table.begin());
      type_source = "ROM OverworldTileTypes";
    }
    std::map<int, std::string> expected;
    if (const auto text = parser.GetString("expect-types")) {
      ASSIGN_OR_RETURN(expected, ParseExpectedTileTypes(*text));
    }
    std::set<int> report(changed.begin(), changed.end());
    for (const auto& [c, cls] : expected)
      report.insert(c);
    for (int c : report) {
      const std::string cls =
          TileTerrainClassName(ClassifyOverworldTileType(table[c]));
      Json row = {{"char", Hex2(c)},
                  {"tile_type", absl::StrFormat("0x%02X", table[c])},
                  {"class", cls}};
      if (auto it = expected.find(c); it != expected.end()) {
        row["expected"] = it->second;
        if (it->second != cls)
          type_mismatches.push_back(
              absl::StrFormat("%s is %s, not %s", Hex2(c), cls, it->second));
      }
      types.push_back(row);
    }
    formatter.AddField("slot", slot);
    formatter.AddField("type_source", type_source);
  }
  if (!type_mismatches.empty())
    return absl::FailedPreconditionError("Collision type mismatch: " +
                                         absl::StrJoin(type_mismatches, "; "));

  // Spec: update the row's hash or append the new row.
  const std::string digest_after = core::GfxSheetSource::DecodedSha256(after);
  if (entry != nullptr) {
    (*entry)["decoded_sha256"] = digest_after;
  } else {
    Json row;
    row["global_sheet"] = absl::StrFormat("0x%02X", sheet);
    row["source"] = *parser.GetString("source");
    row["decoded_sha256"] = digest_after;
    row["worlds"] = Json::array({world});
    row["why"] = *parser.GetString("why");
    spec["sheets"].push_back(row);
  }
  const std::string spec_after = spec.dump(2) + "\n";
  const std::string source_after = core::GfxSheetSource::EncodeText(after);

  // Claims: merge --claim-maps into "W<world> $<sheet>".
  const fs::path claims_path = root / kClaims;
  std::string claims_before, claims_after;
  if (const auto maps_text = parser.GetString("claim-maps")) {
    ASSIGN_OR_RETURN(claims_before, ReadText(claims_path));
    Json claims_json;
    try {
      claims_json = Json::parse(claims_before);
    } catch (const std::exception& e) {
      return absl::DataLossError(absl::StrCat("Invalid claims: ", e.what()));
    }
    std::map<std::string, std::vector<std::string>> claims;
    for (const auto& [key, maps] : claims_json["claims"].items())
      claims[key] = maps.get<std::vector<std::string>>();
    const std::string why = claims_json["why"].get<std::string>();
    if (FormatWindowSheetClaims(why, claims) != claims_before)
      return absl::FailedPreconditionError(
          "Claims file is not in its one-row-per-line style; not rewriting");
    auto& row = claims[ClaimKey(world, sheet)];
    std::set<std::string> merged(row.begin(), row.end());
    for (std::string_view m : absl::StrSplit(*maps_text, ',')) {
      ASSIGN_OR_RETURN(const int map, ParseHexByte(m, "--claim-maps map"));
      merged.insert(Hex2(map));
    }
    row.assign(merged.begin(), merged.end());
    claims_after = FormatWindowSheetClaims(why, claims);
  }

  std::vector<std::string> changed_names;
  for (int c : changed)
    changed_names.push_back(Hex2(c));
  formatter.AddField("sheet", absl::StrFormat("$%02X", sheet));
  formatter.AddField("world", world);
  formatter.AddField("row", row_state);
  formatter.AddField("source", source_path.string());
  formatter.AddField("changed_chars", absl::StrJoin(changed_names, ","));
  formatter.AddField("changed_char_count", static_cast<int>(changed.size()));
  formatter.AddField("decoded_sha256_before",
                     core::GfxSheetSource::DecodedSha256(before));
  formatter.AddField("decoded_sha256_after", digest_after);
  formatter.AddField("spec_sha1_before",
                     core::GfxSheetSource::SpecSha1(spec_bytes));
  formatter.AddField("spec_sha1_after",
                     core::GfxSheetSource::SpecSha1(spec_after));
  formatter.AddField("claims_changed",
                     !claims_after.empty() && claims_after != claims_before);
  if (!types.empty())
    formatter.AddField("types", types.dump());

  if (parser.HasFlag("dry-run")) {
    formatter.AddField("written", false);
    return absl::OkStatus();
  }
  if (source_after != source_before) {
    // A new row may name a new folder under Data/graphics.
    fs::create_directories(source_path.parent_path(), ec);
    if (ec)
      return absl::InternalError("Cannot create " +
                                 source_path.parent_path().string());
    RETURN_IF_ERROR(WriteAtomic(source_path, source_after));
  }
  if (spec_after != spec_bytes)
    RETURN_IF_ERROR(WriteAtomic(spec_path, spec_after));
  if (!claims_after.empty() && claims_after != claims_before)
    RETURN_IF_ERROR(WriteAtomic(claims_path, claims_after));
  ASSIGN_OR_RETURN(const auto readback_text, ReadText(source_path));
  ASSIGN_OR_RETURN(const auto readback,
                   core::GfxSheetSource::DecodeText(readback_text));
  if (readback != after)
    return absl::DataLossError("Source readback differs");
  formatter.AddField("written", true);
  formatter.AddField("readback_verified", true);
  formatter.AddField("next",
                     "Rebuild (sheet_overrides) and refresh the project's "
                     "source_spec_sha1 pin through the Oracle reconcile.");
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
