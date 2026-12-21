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

#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "cli/handlers/game/overworld_structure_audits.h"
#include "cli/handlers/graphics/kit_page_import_commands.h"
#include "core/custom_gfx_manifest.h"
#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld.h"

ABSL_DECLARE_FLAG(std::string, rom);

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

// Strict decimal flag value in [lo, hi]: "3x" or "" is an error, not 3 or 0.
absl::StatusOr<int> ParseDecimalFlag(std::string_view text, const char* flag,
                                     int lo, int hi) {
  int value = 0;
  if (!absl::SimpleAtoi(absl::StripAsciiWhitespace(text), &value))
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be a decimal number (got '%s')", flag, text));
  if (value < lo || value > hi)
    return absl::OutOfRangeError(
        absl::StrFormat("%s must be %d-%d (got %d)", flag, lo, hi, value));
  return value;
}

// Checked JSON access: a hand-edited spec or claims file reports which field
// is wrong instead of throwing from get<>().
absl::StatusOr<std::string> JsonString(const Json& object, const char* key,
                                       const std::string& where) {
  if (!object.is_object() || !object.contains(key) ||
      !object.at(key).is_string())
    return absl::DataLossError(
        absl::StrFormat("%s: \"%s\" must be a string", where, key));
  return object.at(key).get<std::string>();
}

absl::StatusOr<std::vector<int>> JsonWorlds(const Json& entry,
                                            const std::string& where) {
  const Json& worlds = entry.at("worlds");
  if (!worlds.is_array())
    return absl::DataLossError(where + ": \"worlds\" must be an array");
  std::vector<int> out;
  for (const auto& w : worlds) {
    if (!w.is_number_integer() || w.get<int>() < 0 || w.get<int>() > 4)
      return absl::DataLossError(where + ": \"worlds\" holds integers 0-4");
    out.push_back(w.get<int>());
  }
  return out;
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

// True when `path` (already resolved) lies inside `dir` (already resolved).
bool InsideDir(const fs::path& path, const fs::path& dir) {
  const fs::path rel = path.lexically_relative(dir);
  return !rel.empty() && *rel.begin() != "..";
}

// Source paths stay under Data/graphics, for new and existing rows alike and
// as GfxSheetSource::Load requires: relative, no NUL, no "..", and the path
// with symlinks followed must not escape the spec directory or alias the
// spec. An existing row's source must be a regular file; a new row's target
// must not exist at all (not even as a dangling link), and its nearest
// existing folder must resolve inside the spec directory.
absl::StatusOr<fs::path> CheckSourcePath(const fs::path& spec_dir,
                                         const fs::path& spec_path,
                                         const std::string& name,
                                         bool must_exist) {
  const char* what = must_exist ? "Row source" : "--source";
  const fs::path relative(name);
  if (name.empty() || name.find('\0') != std::string::npos ||
      relative.is_absolute() || relative.has_root_name() ||
      relative.has_root_directory())
    return absl::InvalidArgumentError(
        absl::StrCat(what, " must be a relative path: ", name));
  for (const auto& part : relative)
    if (part == "..")
      return absl::InvalidArgumentError(
          absl::StrCat(what, " must not contain ..: ", name));
  std::error_code ec;
  const fs::path dir = fs::canonical(spec_dir, ec);
  if (ec)
    return absl::FailedPreconditionError("Cannot resolve " + spec_dir.string());
  const fs::path full = spec_dir / relative;
  if (must_exist) {
    const fs::path resolved = fs::canonical(full, ec);
    if (ec || !fs::is_regular_file(resolved, ec))
      return absl::NotFoundError("Row source is missing: " + full.string());
    if (!InsideDir(resolved, dir))
      return absl::FailedPreconditionError(
          "Row source escapes Data/graphics through a link: " + name);
    if (fs::equivalent(resolved, spec_path, ec) || ec)
      return absl::FailedPreconditionError("Row source aliases the spec");
    return full;
  }
  const auto status = fs::symlink_status(full, ec);
  if (!ec && status.type() != fs::file_type::not_found)
    return absl::AlreadyExistsError(
        "--source already exists; pick a new file: " + full.string());
  fs::path probe = full.parent_path();
  while (!fs::exists(probe, ec) && probe.has_parent_path() &&
         probe != probe.parent_path())
    probe = probe.parent_path();
  const fs::path resolved = fs::canonical(probe, ec);
  if (ec || !InsideDir(resolved, dir))
    return absl::FailedPreconditionError(
        "--source folder escapes Data/graphics through a link: " + name);
  return full;
}

// The .yaze descriptor --project names, if any, by the same rules
// ResolveKitCodeRoot follows (a file, or a bundle's project.yaze).
std::optional<fs::path> ProjectDescriptorOf(const fs::path& project) {
  const fs::path manifest = core::CustomGfxManifest::kDefaultRelativePath;
  std::error_code ec;
  if (fs::is_regular_file(project, ec))
    return project;
  if (!fs::exists(project / manifest, ec) &&
      fs::is_regular_file(project / "project.yaze", ec))
    return project / "project.yaze";
  return std::nullopt;
}

// Overworld tile behaviors 0x00-0x81, from usdasm bank_07 (TileBehavior_*
// handlers, the "OW" half of the table at $07:DA2A).
constexpr const char* kOverworldBehaviors[] = {"NothingOW",
                                               "StandardCollision",
                                               "StandardCollision",
                                               "StandardCollision",
                                               "ThickGrass",
                                               "NothingOW",
                                               "NothingOW",
                                               "NothingOW",
                                               "DeepWater",
                                               "ShallowWater",
                                               "ShortWaterLadder",
                                               "UnusedDeepWater",
                                               "OverlayMask_0C",
                                               "SpikeFloor",
                                               "GanonIce",
                                               "PalaceIce",
                                               "Slope",
                                               "Slope",
                                               "Slope",
                                               "Slope",
                                               "NothingOW",
                                               "NothingOW",
                                               "NothingOW",
                                               "NothingOW",
                                               "SlopeOuter",
                                               "SlopeOuter",
                                               "SlopeOuter",
                                               "SlopeOuter",
                                               "OverlayMask_1C",
                                               "NorthSingleLayerStairs",
                                               "NorthSwapLayerStairs",
                                               "NorthSwapLayerStairs",
                                               "Pit",
                                               "NothingOW",
                                               "ManualStairs",
                                               "NothingOW",
                                               "NothingOW",
                                               "NothingOW",
                                               "StandardCollision",
                                               "Hookshottables",
                                               "Ledge_North",
                                               "Ledge_South",
                                               "Ledge_EastWest",
                                               "Ledge_EastWest",
                                               "Ledge_NorthDiagonal",
                                               "Ledge_SouthDiagonal",
                                               "Ledge_NorthDiagonal",
                                               "Ledge_SouthDiagonal",
                                               "ManualStairs",
                                               "ManualStairs",
                                               "ManualStairs",
                                               "ManualStairs",
                                               "ManualStairs",
                                               "ManualStairs",
                                               "ManualStairs",
                                               "ManualStairs",
                                               "NothingOW",
                                               "NothingOW",
                                               "NothingOW",
                                               "NothingOW",
                                               "NothingOW",
                                               "SouthSingleLayerStairs",
                                               "SouthSwapLayerStairs",
                                               "SouthSwapLayerStairs",
                                               "ThickGrass",
                                               "NothingOW",
                                               "GraveStone",
                                               "StandardCollision",
                                               "Spike",
                                               "NothingOW",
                                               "HylianPlaque",
                                               "NothingOW",
                                               "DiggableGround",
                                               "NothingOW",
                                               "DiggableGround",
                                               "Warp",
                                               "UnusedCornerType",
                                               "UnusedCornerType",
                                               "EasternRuinsCorner",
                                               "EasternRuinsCorner",
                                               "Liftable",
                                               "Liftable",
                                               "Liftable",
                                               "Liftable",
                                               "Liftable",
                                               "Liftable",
                                               "Liftable",
                                               "BonkRocks",
                                               "Chest",
                                               "Chest",
                                               "Chest",
                                               "Chest",
                                               "Chest",
                                               "Chest",
                                               "NothingOW",
                                               "NothingOW",
                                               "NothingOW",
                                               "NothingOW",
                                               "NothingOW",
                                               "MinigameChest",
                                               "NothingOW",
                                               "NothingOW",
                                               "NothingOW",
                                               "CrystalPeg_Up",
                                               "Conveyor_Upwards",
                                               "Conveyor_Downwards",
                                               "Conveyor_Leftwards",
                                               "Conveyor_Rightwards",
                                               "NothingOW",
                                               "NothingOW",
                                               "NothingOW",
                                               "NothingOW",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "ManipulablyReplaced",
                                               "Door",
                                               "Door"};

std::string BehaviorName(uint8_t type) {
  return type < std::size(kOverworldBehaviors) ? kOverworldBehaviors[type]
                                               : "unknown";
}

// "wall" and "floor" name exact behaviors: a wall is StandardCollision, a
// floor does nothing. The coarse classes (solid, walkable, ...) also accept
// slopes, spikes, stairs and corner types.
bool MatchesExpected(const std::string& expected, uint8_t type,
                     const std::string& coarse) {
  const std::string behavior = BehaviorName(type);
  if (expected == "wall")
    return behavior == "StandardCollision";
  if (expected == "floor")
    return behavior == "NothingOW";
  return expected == coarse;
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
    const std::vector<RgbColor>& transparent, int max_error,
    const std::map<RgbColor, uint8_t>& fixed) {
  RowRemap out;
  std::map<RgbColor, int> over_colors;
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
    const RgbColor rgb{static_cast<uint8_t>(rgba[0]),
                       static_cast<uint8_t>(rgba[1]),
                       static_cast<uint8_t>(rgba[2])};
    if (std::find(transparent.begin(), transparent.end(), rgb) !=
        transparent.end())
      continue;
    if (const auto it = fixed.find(rgb); it != fixed.end()) {
      out.indices[p] = it->second;
      continue;
    }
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
    if (best_distance > max_error) {
      ++out.pixels_over;
      ++over_colors[rgb];
    }
    total += best_distance;
    ++opaque;
  }
  out.mean_error = opaque ? static_cast<int>(total / opaque + 0.5) : 0;
  std::vector<std::pair<int, RgbColor>> ranked;
  for (const auto& [rgb, n] : over_colors)
    ranked.push_back({-n, rgb});
  std::sort(ranked.begin(), ranked.end());
  for (size_t i = 0; i < ranked.size() && i < 6; ++i)
    out.unmatched.push_back(absl::StrFormat(
        "#%02x%02x%02x x%d", ranked[i].second[0], ranked[i].second[1],
        ranked[i].second[2], -ranked[i].first));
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
      "walkable",    "shallow_water", "deep_water", "ledge", "pit",
      "interactive", "solid",         "wall",       "floor"};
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
  // z3ed's main reads --rom into the global flag, so check both.
  return parser.GetString("base-sheet").has_value() ||
         parser.GetString("rom").has_value() ||
         !absl::GetFlag(FLAGS_rom).empty();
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
  const bool canonical = spec.dump(2) + "\n" == spec_bytes;
  if (!spec.is_object() || !spec.contains("sheets") ||
      !spec.at("sheets").is_array())
    return absl::DataLossError("Spec has no \"sheets\" array");

  // Pin the spec bytes this run reads: a write after a dry run refuses if the
  // spec changed in between.
  const std::string spec_sha1_before =
      core::GfxSheetSource::SpecSha1(spec_bytes);
  if (const auto expect = parser.GetString("expect-spec-sha1");
      expect.has_value() && absl::AsciiStrToLower(absl::StripAsciiWhitespace(
                                *expect)) != spec_sha1_before)
    return absl::FailedPreconditionError(absl::StrFormat(
        "Spec SHA1 changed since the preview (expected %s, now %s); nothing "
        "written",
        *expect, spec_sha1_before));

  // Find this (sheet, world) row. A row shared with other worlds, an unscoped
  // row or a flagged variant is refused: editing it would reach other maps.
  Json* entry = nullptr;
  int row_number = -1;
  for (auto& e : spec["sheets"]) {
    ++row_number;
    const std::string where = absl::StrFormat("Spec row %d", row_number);
    if (!e.is_object())
      return absl::DataLossError(where + " is not an object");
    if (!e.contains("global_sheet"))
      continue;
    ASSIGN_OR_RETURN(const int id, JsonSheetId(e.at("global_sheet")));
    if (id != sheet)
      continue;
    if (!e.contains("worlds"))
      return absl::FailedPreconditionError(absl::StrFormat(
          "$%02X has an unscoped row for every world; split it first", sheet));
    ASSIGN_OR_RETURN(const std::vector<int> worlds, JsonWorlds(e, where));
    if (std::find(worlds.begin(), worlds.end(), world) == worlds.end())
      continue;
    if (e.contains("flag")) {
      const auto flag = JsonString(e, "flag", where);
      return absl::FailedPreconditionError(absl::StrFormat(
          "W%d $%02X is a flagged variant (%s); not supported", world, sheet,
          flag.ok() ? *flag : std::string("invalid flag")));
    }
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
  // Pin the source bytes too ("absent" for a new row's file), checked before
  // any decoding so every change since the preview refuses the same way.
  std::string source_sha256_before = "absent";
  const auto check_source_pin = [&]() -> absl::Status {
    const auto expect = parser.GetString("expect-sha256");
    if (expect.has_value() && absl::AsciiStrToLower(absl::StripAsciiWhitespace(
                                  *expect)) != source_sha256_before)
      return absl::FailedPreconditionError(absl::StrFormat(
          "Source %s changed since the preview (expected SHA256 %s, now %s); "
          "nothing written",
          source_path.string(), *expect, source_sha256_before));
    return absl::OkStatus();
  };
  if (entry != nullptr) {
    if (parser.GetString("base-sheet").has_value() ||
        parser.GetString("source").has_value())
      return absl::InvalidArgumentError(
          "Row exists; --base-sheet and --source only create rows");
    const std::string where = absl::StrFormat("W%d $%02X row", world, sheet);
    ASSIGN_OR_RETURN(const std::string source_name,
                     JsonString(*entry, "source", where));
    ASSIGN_OR_RETURN(const std::string recorded_digest,
                     JsonString(*entry, "decoded_sha256", where));
    if (fs::path(source_name).extension() != ".txt")
      return absl::FailedPreconditionError(
          "gfx-source-import edits .txt source sheets only");
    ASSIGN_OR_RETURN(source_path,
                     CheckSourcePath(spec_dir, spec_path, source_name,
                                     /*must_exist=*/true));
    // Another row naming the same file (directly or through a link) would
    // change with this one.
    for (const auto& other : spec.at("sheets")) {
      if (&other == entry || !other.is_object() || !other.contains("source") ||
          !other.at("source").is_string())
        continue;
      const fs::path other_path =
          spec_dir / other.at("source").get<std::string>();
      if (fs::equivalent(other_path, source_path, ec))
        return absl::FailedPreconditionError(
            "Another spec row shares this source file: " +
            other.at("source").get<std::string>());
    }
    ASSIGN_OR_RETURN(source_before, ReadText(source_path));
    source_sha256_before = core::ComputeSourceArtifactSha256(source_before);
    RETURN_IF_ERROR(check_source_pin());
    ASSIGN_OR_RETURN(before, core::GfxSheetSource::DecodeText(source_before));
    if (core::GfxSheetSource::DecodedSha256(before) != recorded_digest)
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
    // Other specs in Data/graphics (snowpeak_sheet.json, ...) also claim
    // window rows; the build refuses a second claim on (world, sheet).
    for (const auto& file : fs::directory_iterator(spec_dir, ec)) {
      if (file.path().extension() != ".json" ||
          file.path().filename() == fs::path(kSpec).filename())
        continue;
      auto text = ReadText(file.path());
      if (!text.ok())
        continue;
      const Json other = Json::parse(*text, nullptr, false);
      if (!other.is_object() || !other.contains("sheets") ||
          !other["sheets"].is_array())
        continue;
      for (const auto& e : other["sheets"]) {
        if (!e.is_object() || !e.contains("global_sheet"))
          continue;
        const auto id = JsonSheetId(e["global_sheet"]);
        if (!id.ok() || *id != sheet)
          continue;
        bool reaches = !e.contains("worlds");
        if (e.contains("worlds") && e["worlds"].is_array())
          for (const auto& w : e["worlds"])
            reaches =
                reaches || (w.is_number_integer() && w.get<int>() == world);
        if (reaches)
          return absl::AlreadyExistsError(
              absl::StrFormat("W%d $%02X is already claimed by %s", world,
                              sheet, file.path().filename().string()));
      }
    }
    if (fs::path(*source).extension() != ".txt")
      return absl::InvalidArgumentError("--source must be a .txt sheet");
    ASSIGN_OR_RETURN(source_path, CheckSourcePath(spec_dir, spec_path, *source,
                                                  /*must_exist=*/false));
    row_state = absl::StrFormat("new (from $%02X)", base_id);
    RETURN_IF_ERROR(check_source_pin());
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
  // Select literal 8x8 cells before color conversion. Unselected pixels
  // must not affect palette error checks or a donor sheet's transparency.
  if (const auto cells = parser.GetString("source-cells")) {
    if (png.width % 8 || png.height % 8 || !png.width || !png.height)
      return absl::InvalidArgumentError("Expected a grid of 8x8 donor cells");
    const int stride = png.indexed ? 1 : 4;
    auto& pixels = png.indexed ? png.indices : png.rgba;
    std::vector<uint8_t> selected(chars.size() * 64 * stride);
    size_t dest = 0;
    for (std::string_view part : absl::StrSplit(*cells, ',')) {
      if (dest >= chars.size())
        return absl::InvalidArgumentError("Too many donor cells");
      ASSIGN_OR_RETURN(
          int index, ParseDecimalFlag(part, "--source-cells", 0,
                                      (png.width / 8) * (png.height / 8) - 1));
      const int x = index % (png.width / 8) * 8;
      const int y = index / (png.width / 8) * 8;
      for (int row = 0; row < 8; ++row)
        std::copy_n(pixels.begin() + ((y + row) * png.width + x) * stride,
                    8 * stride,
                    selected.begin() + (dest * 64 + row * 8) * stride);
      ++dest;
    }
    if (dest != chars.size())
      return absl::InvalidArgumentError("Missing donor cells");
    pixels = std::move(selected);
    png.width = 8;
    png.height = 8 * dest;
  }
  if (const auto colors_text = parser.GetString("colors")) {
    ASSIGN_OR_RETURN(const auto colors, ParseRowColors(*colors_text));
    std::vector<RgbColor> clear;
    if (const auto text = parser.GetString("transparent")) {
      for (std::string_view part : absl::StrSplit(*text, ',')) {
        ASSIGN_OR_RETURN(const auto rgb, ParseRgb(part));
        clear.push_back(rgb);
      }
    }
    std::map<RgbColor, uint8_t> fixed;
    if (const auto text = parser.GetString("map")) {
      for (std::string_view part : absl::StrSplit(*text, ',')) {
        const auto eq = part.find('=');
        if (eq == std::string_view::npos)
          return absl::InvalidArgumentError("--map entries are #rrggbb=<0-7>");
        ASSIGN_OR_RETURN(const auto rgb, ParseRgb(part.substr(0, eq)));
        ASSIGN_OR_RETURN(
            const int index,
            ParseDecimalFlag(part.substr(eq + 1), "--map index", 0, 7));
        if (index > 0 && !colors[index])
          return absl::InvalidArgumentError(
              "--map index must be 0 or a --colors index");
        fixed[rgb] = static_cast<uint8_t>(index);
      }
    }
    int max_error = 24;
    if (const auto text = parser.GetString("max-error")) {
      ASSIGN_OR_RETURN(max_error,
                       ParseDecimalFlag(*text, "--max-error", 0, 255));
    }
    ASSIGN_OR_RETURN(const auto remap,
                     RemapToRowColors(png, colors, clear, max_error, fixed));
    if (const auto preview = parser.GetString("preview")) {
      std::vector<std::array<uint8_t, 4>> palette(8, {0, 0, 0, 0});
      for (int i = 1; i < 8; ++i)
        if (colors[i])
          palette[i] = {(*colors[i])[0], (*colors[i])[1], (*colors[i])[2], 255};
      ASSIGN_OR_RETURN(const auto bytes,
                       util::EncodeIndexedPng(png.width, png.height,
                                              remap.indices, palette));
      RETURN_IF_ERROR(util::WriteBinaryFile(*preview, bytes));
      formatter.AddField("preview", *preview);
    }
    png.indices = remap.indices;
    png.indexed = true;
    formatter.AddField("remap_max_error", remap.max_error);
    formatter.AddField("remap_mean_error", remap.mean_error);
    formatter.AddField("remap_pixels_over", remap.pixels_over);
    if (remap.pixels_over > 0)
      return absl::FailedPreconditionError(absl::StrFormat(
          "%d pixels are farther than --max-error %d from every row color "
          "(worst %d; colors %s); pick another row or redraw them",
          remap.pixels_over, max_error, remap.max_error,
          absl::StrJoin(remap.unmatched, ", ")));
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
    ASSIGN_OR_RETURN(const int slot,
                     ParseDecimalFlag(*slot_text, "--slot", 0, 7));
    std::vector<uint8_t> table(kSheetChars);
    std::string type_source;
    if (entry != nullptr && entry->contains("collision_attributes_hex")) {
      ASSIGN_OR_RETURN(const std::string hex,
                       JsonString(*entry, "collision_attributes_hex",
                                  "collision_attributes_hex"));
      ASSIGN_OR_RETURN(table, HexBytes(hex));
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
                  {"class", cls},
                  {"behavior", BehaviorName(table[c])}};
      if (auto it = expected.find(c); it != expected.end()) {
        row["expected"] = it->second;
        if (!MatchesExpected(it->second, table[c], cls))
          type_mismatches.push_back(
              absl::StrFormat("%s is %s (%s), not %s", Hex2(c), cls,
                              BehaviorName(table[c]), it->second));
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
  std::string spec_after = spec.dump(2) + "\n";
  if (!canonical) {
    // Retain compact project rows byte-for-byte. Only the expected
    // existing digest can change, and the parsed result must match.
    const auto old = core::GfxSheetSource::DecodedSha256(before);
    const auto pos = spec_bytes.find(old);
    if (!entry || pos == std::string::npos ||
        spec_bytes.find(old, pos + old.size()) != std::string::npos)
      return absl::FailedPreconditionError(
          "No unique source digest in compact spec");
    spec_after = spec_bytes;
    spec_after.replace(pos, old.size(), digest_after);
    if (Json::parse(spec_after, nullptr, false) != spec)
      return absl::FailedPreconditionError("Spec readback mismatch");
  }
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
    if (!claims_json.is_object() || !claims_json.contains("claims") ||
        !claims_json.at("claims").is_object())
      return absl::DataLossError("Claims file has no \"claims\" object");
    ASSIGN_OR_RETURN(const std::string why,
                     JsonString(claims_json, "why", "Claims file"));
    std::map<std::string, std::vector<std::string>> claims;
    for (const auto& [key, maps] : claims_json.at("claims").items()) {
      if (!maps.is_array())
        return absl::DataLossError("Claims row " + key + " is not an array");
      for (const auto& map : maps) {
        if (!map.is_string())
          return absl::DataLossError("Claims row " + key +
                                     " holds a non-string map");
        claims[key].push_back(map.get<std::string>());
      }
    }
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
  formatter.AddField("spec_sha1_before", spec_sha1_before);
  formatter.AddField("spec_sha1_after",
                     core::GfxSheetSource::SpecSha1(spec_after));
  formatter.AddField("source_sha256_before", source_sha256_before);
  // Pass these to the --write run so it refuses if the spec or source
  // changed since this preview.
  formatter.AddField("write_pins",
                     absl::StrFormat("--expect-spec-sha1=%s --expect-sha256=%s",
                                     spec_sha1_before, source_sha256_before));
  formatter.AddField("claims_changed",
                     !claims_after.empty() && claims_after != claims_before);
  if (!types.empty())
    formatter.AddField("types", types.dump());

  // The project's source_spec_sha1 pin moves with the spec in the same
  // transaction when --project names a .yaze that selects this spec and its
  // pin matches the spec this run read. Otherwise say why it is left alone.
  const fs::path project_arg(*parser.GetString("project"));
  std::optional<project::YazeProject> pinned_project;
  std::string pin_state;
  if (const auto descriptor = ProjectDescriptorOf(project_arg); !descriptor) {
    pin_state = "not_refreshed: --project names no .yaze descriptor";
  } else {
    project::YazeProject loaded;
    RETURN_IF_ERROR(loaded.Open(descriptor->string()));
    if (!core::GfxSheetSource::Selected(loaded)) {
      pin_state = "not_refreshed: the project selects no source_spec";
    } else if (loaded.graphics_sheets.source_spec != kSpec ||
               !fs::equivalent(
                   fs::path(loaded.GetAbsolutePath(loaded.code_folder)) / kSpec,
                   spec_path, ec)) {
      pin_state = "not_refreshed: the project selects a different spec";
    } else if (loaded.graphics_sheets.source_spec_sha1 != spec_sha1_before) {
      pin_state = absl::StrFormat(
          "not_refreshed: the project pin %s was already stale (spec is %s); "
          "reconcile it",
          loaded.graphics_sheets.source_spec_sha1, spec_sha1_before);
    } else {
      pin_state = "refreshed";
      pinned_project = std::move(loaded);
    }
  }
  formatter.AddField("source_spec_sha1_pin", pin_state);

  if (parser.HasFlag("dry-run")) {
    formatter.AddField("written", false);
    return absl::OkStatus();
  }
  if (pinned_project.has_value() && pinned_project->rom_metadata.write_policy ==
                                        project::RomWritePolicy::kReadOnly)
    return absl::PermissionDeniedError(
        "The project's read-only policy refuses graphics source writes");

  // One CAS-guarded, rollback-protected transaction: source, spec, claims and
  // (when pinned) the project descriptor all land or none do. Unchanged files
  // stay as read-only guards.
  std::vector<core::SourceArtifactUpdate> updates;
  updates.push_back({spec_path, spec_bytes, spec_after});
  updates.push_back({source_path,
                     entry != nullptr
                         ? std::optional<std::string>(source_before)
                         : std::nullopt,
                     source_after});
  if (!claims_after.empty())
    updates.push_back({claims_path, claims_before, claims_after});
  const auto changes = [](const core::SourceArtifactUpdate& u) {
    return !u.before || *u.before != u.after;
  };
  // The publisher's primary CAS entry is the first one; lead with a changed
  // file that has preflight bytes.
  std::stable_partition(updates.begin(), updates.end(),
                        [&](const core::SourceArtifactUpdate& u) {
                          return changes(u) && u.before.has_value();
                        });
  if (std::none_of(updates.begin(), updates.end(), changes)) {
    formatter.AddField("written", false);
    formatter.AddField("unchanged", true);
    return absl::OkStatus();
  }
  if (!updates.front().before.has_value())
    return absl::InternalError("No preflight bytes for the primary update");

  // A new row may name a new folder under Data/graphics; remove what this run
  // created if the transaction fails.
  fs::path created_top;
  for (fs::path dir = source_path.parent_path();
       !fs::exists(dir, ec) && dir.has_parent_path() &&
       dir != dir.parent_path();
       dir = dir.parent_path())
    created_top = dir;
  fs::create_directories(source_path.parent_path(), ec);
  if (ec)
    return absl::InternalError("Cannot create " +
                               source_path.parent_path().string());
  auto remove_created = [&] {
    if (created_top.empty())
      return;
    std::error_code rm;
    for (fs::path dir = source_path.parent_path();; dir = dir.parent_path()) {
      fs::remove(dir / core::kSourceArtifactPublicationLockBasename, rm);
      fs::remove(dir, rm);  // only removes an empty folder
      if (dir == created_top || !dir.has_parent_path())
        break;
    }
  };

  const auto validator = [&source_path, &after]() -> absl::Status {
    ASSIGN_OR_RETURN(const auto text, ReadText(source_path));
    ASSIGN_OR_RETURN(const auto pixels, core::GfxSheetSource::DecodeText(text));
    if (pixels != after)
      return absl::DataLossError("Source readback differs");
    return absl::OkStatus();
  };
  absl::Status published;
  if (pinned_project.has_value()) {
    auto candidate = *pinned_project;
    candidate.graphics_sheets.source_spec_sha1 =
        core::GfxSheetSource::SpecSha1(spec_after);
    const auto& baseline = pinned_project->loaded_descriptor_bytes();
    auto descriptor_bytes = baseline.has_value()
                                ? absl::StatusOr<std::string>(*baseline)
                                : ReadText(pinned_project->filepath);
    published = descriptor_bytes.status();
    if (published.ok()) {
      published =
          candidate
              .SaveWithSourceArtifacts(updates, validator, *descriptor_bytes)
              .status();
    }
  } else {
    std::vector<fs::path> targets, guards;
    for (const auto& u : updates)
      (changes(u) ? targets : guards).push_back(u.target);
    auto lock = core::AcquireSourceArtifactPublicationLock(
        targets, {"graphics source", "graphics source row"}, guards);
    published = lock.status();
    if (published.ok()) {
      published = core::PublishSourceArtifacts(
          **lock, updates,
          core::ComputeSourceArtifactSha256(*updates.front().before),
          validator);
    }
  }
  if (!published.ok()) {
    remove_created();
    return published;
  }
  std::vector<std::string> changed_files;
  for (const auto& u : updates)
    if (changes(u))
      changed_files.push_back(u.target.string());
  if (pinned_project.has_value())
    changed_files.push_back(pinned_project->filepath);
  formatter.AddField("changed_files", absl::StrJoin(changed_files, ","));
  formatter.AddField("written", true);
  formatter.AddField("readback_verified", true);
  formatter.AddField(
      "next", pinned_project.has_value()
                  ? "Rebuild (sheet_overrides); the project's source_spec_sha1 "
                    "pin was refreshed with the spec."
                  : "Rebuild (sheet_overrides) and refresh the project's "
                    "source_spec_sha1 pin through the Oracle reconcile.");
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
