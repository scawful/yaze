#include "cli/handlers/game/overworld_preview_pack_commands.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>
#include <sstream>
#include <string_view>
#include <system_error>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "core/compiled_build_receipt.h"
#include "core/overworld_graphics_preview.h"
#include "core/source_artifact_publisher.h"
#include "util/indexed_png.h"
#include "util/macro.h"

namespace yaze {
namespace cli {
namespace handlers {
namespace {

namespace fs = std::filesystem;
using ojson = nlohmann::ordered_json;

constexpr int kMaxResidentBytes = 0x8000;
constexpr int kAnimFirstSlot = 448;
constexpr int kAnimSlotEnd = 480;  // exclusive
constexpr int kAnimFrames = 3;
constexpr size_t kMaxListedViolations = 24;

std::string Sha(std::string_view bytes) {
  return core::ComputeSourceArtifactSha256(bytes);
}
std::string Sha(const std::vector<uint8_t>& bytes) {
  return Sha(std::string_view(reinterpret_cast<const char*>(bytes.data()),
                              bytes.size()));
}

absl::StatusOr<std::string> ReadText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return absl::NotFoundError("Cannot read " + path.string());
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

// A relative path inside the pack root: no absolute paths, no "..".
absl::Status CheckRelative(const std::string& relative) {
  const fs::path path(relative);
  if (relative.empty() || path.is_absolute() || path.has_root_name()) {
    return absl::InvalidArgumentError("Pack path must be relative: " +
                                      relative);
  }
  for (const auto& part : path) {
    if (part == "..") {
      return absl::InvalidArgumentError("Pack path leaves its root: " +
                                        relative);
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<PreviewPackFile> ReadPackJson(const fs::path& root,
                                             const std::string& relative) {
  RETURN_IF_ERROR(CheckRelative(relative));
  PreviewPackFile file;
  file.path = root / relative;
  file.relative = relative;
  ASSIGN_OR_RETURN(file.original_text, ReadText(file.path));
  file.json = ojson::parse(file.original_text, nullptr,
                           /*allow_exceptions=*/false);
  if (file.json.is_discarded() || !file.json.is_object()) {
    return absl::InvalidArgumentError("Not a JSON object: " +
                                      file.path.string());
  }
  file.trailing_newline =
      !file.original_text.empty() && file.original_text.back() == '\n';
  return file;
}

absl::StatusOr<std::vector<uint8_t>> ReadResident(const fs::path& path) {
  ASSIGN_OR_RETURN(auto bytes, util::ReadBinaryFile(path.string()));
  if (bytes.empty() || bytes.size() % 32 != 0 ||
      bytes.size() > static_cast<size_t>(kMaxResidentBytes)) {
    return absl::InvalidArgumentError(
        "resident.4bpp must hold 1-1024 whole 32-byte characters: " +
        path.string());
  }
  return bytes;
}

absl::StatusOr<int> ParseInt(std::string_view text, const std::string& what) {
  text = absl::StripAsciiWhitespace(text);
  int base = 10;
  if (absl::ConsumePrefix(&text, "0x") || absl::ConsumePrefix(&text, "0X") ||
      absl::ConsumePrefix(&text, "$")) {
    base = 16;
  }
  if (text.empty())
    return absl::InvalidArgumentError("Empty " + what);
  int64_t value = 0;
  for (char c : text) {
    int digit;
    if (c >= '0' && c <= '9')
      digit = c - '0';
    else if (base == 16 && c >= 'a' && c <= 'f')
      digit = 10 + c - 'a';
    else if (base == 16 && c >= 'A' && c <= 'F')
      digit = 10 + c - 'A';
    else
      return absl::InvalidArgumentError(
          absl::StrCat("Invalid ", what, ": ", text));
    value = value * base + digit;
    if (value > 0x7FFFFFFF)
      return absl::InvalidArgumentError(absl::StrCat(what, " too large"));
  }
  return static_cast<int>(value);
}

absl::StatusOr<int> ParseRanged(std::string_view text, const std::string& what,
                                int lo, int hi) {
  ASSIGN_OR_RETURN(int value, ParseInt(text, what));
  if (value < lo || value > hi) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s %d outside %d-%d", what, value, lo, hi));
  }
  return value;
}

// "<key>=<rest>"
absl::StatusOr<std::pair<std::string, std::string>> SplitAssign(
    const std::string& text, const std::string& flag) {
  const auto eq = text.find('=');
  if (eq == std::string::npos || eq == 0 || eq + 1 == text.size()) {
    return absl::InvalidArgumentError("--" + flag +
                                      " needs <key>=<value>: " + text);
  }
  return std::make_pair(text.substr(0, eq), text.substr(eq + 1));
}

absl::StatusOr<std::vector<int>> ParseWordList(const std::string& text,
                                               size_t count, int max,
                                               const std::string& what) {
  std::vector<int> words;
  for (absl::string_view part : absl::StrSplit(text, ',')) {
    ASSIGN_OR_RETURN(int word, ParseRanged(part, what, 0, max));
    words.push_back(word);
  }
  if (words.size() != count) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s list needs %d values, got %d", what, count, words.size()));
  }
  return words;
}

// Whitespace-separated rows; '#' starts a comment.
absl::StatusOr<std::vector<std::vector<std::string>>> ReadTsv(
    const std::string& path) {
  ASSIGN_OR_RETURN(auto text, ReadText(path));
  std::vector<std::vector<std::string>> rows;
  for (absl::string_view line : absl::StrSplit(text, '\n')) {
    const auto hash = line.find('#');
    if (hash != absl::string_view::npos)
      line = line.substr(0, hash);
    std::vector<std::string> cells =
        absl::StrSplit(line, absl::ByAnyChar(" \t\r"), absl::SkipEmpty());
    if (!cells.empty())
      rows.push_back(std::move(cells));
  }
  return rows;
}

std::array<uint8_t, 4> SnesToRgba(int word) {
  auto c = [](int v) {
    return static_cast<uint8_t>((v << 3) | (v >> 2));
  };
  return {c(word & 31), c((word >> 5) & 31), c((word >> 10) & 31), 255};
}

std::vector<uint8_t> ResidentChar(const std::vector<uint8_t>& resident,
                                  int index) {
  return {resident.begin() + index * 32, resident.begin() + index * 32 + 32};
}

int CharCount(const PreviewPack& pack) {
  return static_cast<int>(pack.resident.size() / 32);
}

// ---------------------------------------------------------------- metadata

absl::Status ValidateMetadata(const ojson& meta) {
  if (meta.contains("palette") && !meta["palette"].is_null()) {
    const auto& palette = meta["palette"];
    if (!palette.is_array() || palette.size() != 128) {
      return absl::InvalidArgumentError("palette must hold 128 BGR555 words");
    }
    for (const auto& word : palette) {
      if (!word.is_number_integer() || word.get<int64_t>() < 0 ||
          word.get<int64_t>() > 0x7FFF) {
        return absl::InvalidArgumentError("palette word outside 0-0x7FFF");
      }
    }
  }
  if (meta.contains("display_words") && !meta["display_words"].is_null()) {
    const auto& words = meta["display_words"];
    if (!words.is_object())
      return absl::InvalidArgumentError("display_words must be an object");
    for (const auto& [key, value] : words.items()) {
      auto tile = ParseRanged(key, "display_words tile16", 0, 4095);
      if (!tile.ok() || std::to_string(*tile) != key) {
        return absl::InvalidArgumentError("display_words key invalid: " + key);
      }
      if (!value.is_array() || value.size() != 4) {
        return absl::InvalidArgumentError("display_words " + key +
                                          " needs 4 words");
      }
      for (const auto& word : value) {
        if (!word.is_number_integer() || word.get<int64_t>() < 0 ||
            word.get<int64_t>() > 0xFFFF) {
          return absl::InvalidArgumentError("display word outside 0-0xFFFF");
        }
      }
    }
  }
  if (meta.contains("animation") && !meta["animation"].is_null()) {
    const auto& anim = meta["animation"];
    if (!anim.is_object() || !anim.contains("slots") ||
        !anim["slots"].is_array() || !anim.contains("frame_payloads") ||
        !anim["frame_payloads"].is_array()) {
      return absl::InvalidArgumentError(
          "animation needs slots and frame_payloads");
    }
    std::set<int> seen;
    for (const auto& slot : anim["slots"]) {
      if (!slot.is_number_integer() || slot.get<int>() < kAnimFirstSlot ||
          slot.get<int>() >= kAnimSlotEnd ||
          !seen.insert(slot.get<int>()).second) {
        return absl::InvalidArgumentError(
            "animation slots must be unique characters 448-479");
      }
    }
    if (anim.value("frame_count", 0) != kAnimFrames ||
        anim["frame_payloads"].size() != kAnimFrames) {
      return absl::InvalidArgumentError("animation needs exactly 3 frames");
    }
    for (const auto& frame : anim["frame_payloads"]) {
      if (!frame.is_object() || !frame.contains("payload_hex") ||
          !frame["payload_hex"].is_string() ||
          frame["payload_hex"].get<std::string>().size() !=
              anim["slots"].size() * 64) {
        return absl::InvalidArgumentError(
            "animation frame payload size does not match its slots");
      }
    }
  }
  return absl::OkStatus();
}

std::vector<int> AnimSlots(const ojson& meta) {
  std::vector<int> slots;
  if (meta.contains("animation") && meta["animation"].is_object() &&
      meta["animation"].contains("slots")) {
    for (const auto& slot : meta["animation"]["slots"])
      slots.push_back(slot.get<int>());
  }
  return slots;
}

absl::StatusOr<std::vector<std::vector<uint8_t>>> AnimFrames(
    const ojson& meta) {
  std::vector<std::vector<uint8_t>> frames;
  if (!meta.contains("animation") || !meta["animation"].is_object())
    return frames;
  const size_t bytes = AnimSlots(meta).size() * 32;
  for (const auto& frame : meta["animation"]["frame_payloads"]) {
    ASSIGN_OR_RETURN(auto raw,
                     core::graphics_preview_internal::DecodeHexPayload(
                         frame["payload_hex"].get<std::string>(), bytes));
    frames.push_back(std::move(raw));
  }
  return frames;
}

std::string LowerHex(const std::vector<uint8_t>& bytes) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (uint8_t b : bytes) {
    out.push_back(kHex[b >> 4]);
    out.push_back(kHex[b & 15]);
  }
  return out;
}

// Rewrites the animation block for `slots` and `frames`, keeping the key
// order and the keys of payload objects that already exist.
void SetAnimation(ojson& meta, const std::vector<int>& slots,
                  const std::vector<std::vector<uint8_t>>& frames) {
  if (!meta.contains("animation") || !meta["animation"].is_object())
    meta["animation"] = ojson::object();
  auto& anim = meta["animation"];
  ojson slot_json = ojson::array();
  for (int slot : slots)
    slot_json.push_back(slot);
  if (anim["slots"] != slot_json)
    anim["slots"] = slot_json;
  if (!anim.contains("frame_count") || anim["frame_count"] != kAnimFrames)
    anim["frame_count"] = kAnimFrames;
  if (!anim.contains("frame_payloads") || !anim["frame_payloads"].is_array())
    anim["frame_payloads"] = ojson::array();
  auto& payloads = anim["frame_payloads"];
  while (payloads.size() > static_cast<size_t>(kAnimFrames))
    payloads.erase(payloads.size() - 1);
  for (int f = 0; f < kAnimFrames; ++f) {
    if (payloads.size() <= static_cast<size_t>(f))
      payloads.push_back(ojson::object());
    auto& payload = payloads[f];
    if (!payload.is_object())
      payload = ojson::object();
    const std::string hex = LowerHex(frames[f]);
    if (payload.value("payload_hex", std::string()) == hex &&
        payload.value("byte_count", -1) == static_cast<int>(frames[f].size())) {
      continue;  // unchanged: keep the entry as it is
    }
    payload["byte_count"] = static_cast<int>(frames[f].size());
    if (!payload.contains("format"))
      payload["format"] = "snes4bpp";
    payload["payload_hex"] = hex;
    payload["sha256"] = Sha(frames[f]);
    payload["tile_count"] = static_cast<int>(frames[f].size() / 32);
  }
}

// Display words sorted by numeric tile16 id (after --display-word adds one).
void SortDisplayWords(ojson& meta) {
  auto& words = meta["display_words"];
  std::vector<std::pair<int, ojson>> entries;
  for (const auto& [key, value] : words.items())
    entries.emplace_back(std::stoi(key), value);
  std::stable_sort(
      entries.begin(), entries.end(),
      [](const auto& a, const auto& b) { return a.first < b.first; });
  ojson sorted = ojson::object();
  for (auto& [tile, value] : entries)
    sorted[std::to_string(tile)] = std::move(value);
  words = std::move(sorted);
}

ojson& DisplayWords(ojson& meta) {
  if (!meta.contains("display_words") || !meta["display_words"].is_object())
    meta["display_words"] = ojson::object();
  return meta["display_words"];
}

// ---------------------------------------------------------------- pixels

struct PixelViolation {
  int character = 0;
  int x = 0;
  int y = 0;
  int index = 0;
  int row = 0;
};

struct PixelImport {
  std::vector<PixelViolation> violations;
  size_t violation_count = 0;
  void Add(const PixelViolation& v) {
    if (violations.size() < kMaxListedViolations)
      violations.push_back(v);
    ++violation_count;
  }
};

int RowFor(const std::map<int, int>& rows, int vram_char, int default_row) {
  const auto it = rows.find(vram_char);
  return it == rows.end() ? default_row : it->second;
}

// Validates palette indices against the row and encodes 4bpp.
void ImportTile(const PackTile8Indices& tile, int vram_char, int row,
                PixelImport& report, uint8_t* out) {
  std::array<uint8_t, 64> values{};
  for (int i = 0; i < 64; ++i) {
    if (tile[i] / 16 != row) {
      report.Add({vram_char, i % 8, i / 8, tile[i], row});
    }
    values[i] = tile[i] % 16;
  }
  EncodePackTile8(values, out);
}

absl::StatusOr<std::vector<PackTile8Indices>> PngTiles(const std::string& path,
                                                       int* columns) {
  ASSIGN_OR_RETURN(auto bytes, util::ReadBinaryFile(path));
  ASSIGN_OR_RETURN(auto png, util::DecodePng(bytes));
  if (!png.indexed) {
    return absl::InvalidArgumentError(
        "PNG must be indexed (palette indices 0-127): " + path);
  }
  if (png.width <= 0 || png.height <= 0 || png.width % 8 != 0 ||
      png.height % 8 != 0) {
    return absl::InvalidArgumentError(
        "PNG size must be a whole number of 8x8 characters: " + path);
  }
  const int cols = png.width / 8;
  const int rows = png.height / 8;
  if (columns)
    *columns = cols;
  std::vector<PackTile8Indices> tiles(cols * rows);
  for (int ty = 0; ty < rows; ++ty) {
    for (int tx = 0; tx < cols; ++tx) {
      auto& tile = tiles[ty * cols + tx];
      for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
          tile[y * 8 + x] = png.indices[(ty * 8 + y) * png.width + tx * 8 + x];
        }
      }
    }
  }
  return tiles;
}

std::vector<std::array<uint8_t, 4>> PngPalette(const ojson& meta) {
  std::vector<std::array<uint8_t, 4>> palette;
  if (meta.contains("palette") && meta["palette"].is_array()) {
    for (const auto& word : meta["palette"])
      palette.push_back(SnesToRgba(word.get<int>()));
  } else {
    for (int i = 0; i < 128; ++i) {
      const uint8_t v = static_cast<uint8_t>((i % 16) * 17);
      palette.push_back({v, v, v, 255});
    }
  }
  return palette;
}

// Draws `chars` (raw 4bpp) into an indexed image `columns` characters wide.
absl::StatusOr<std::vector<uint8_t>> EncodeCharsPng(
    const std::vector<std::vector<uint8_t>>& chars,
    const std::vector<int>& vram_chars, int columns, int rows_of_chars,
    const std::map<int, int>& rows, int default_row, const ojson& meta) {
  const int width = columns * 8;
  const int height = rows_of_chars * 8;
  std::vector<uint8_t> indices(width * height, default_row * 16);
  for (size_t i = 0; i < chars.size(); ++i) {
    const auto values = DecodePackTile8(chars[i].data());
    const int row = RowFor(rows, vram_chars[i], default_row);
    const int tx = static_cast<int>(i) % columns;
    const int ty = static_cast<int>(i) / columns;
    for (int p = 0; p < 64; ++p) {
      indices[(ty * 8 + p / 8) * width + tx * 8 + p % 8] =
          static_cast<uint8_t>(row * 16 + values[p]);
    }
  }
  return util::EncodeIndexedPng(width, height, indices, PngPalette(meta));
}

// Animation image: one 8-pixel column per slot, frames stacked vertically.
absl::StatusOr<std::vector<uint8_t>> EncodeAnimationPng(
    const std::vector<int>& slots,
    const std::vector<std::vector<uint8_t>>& frames,
    const std::map<int, int>& rows, int default_row, const ojson& meta) {
  const int width = static_cast<int>(slots.size()) * 8;
  const int height = kAnimFrames * 8;
  std::vector<uint8_t> indices(width * height, 0);
  for (int f = 0; f < kAnimFrames; ++f) {
    for (size_t s = 0; s < slots.size(); ++s) {
      const auto values = DecodePackTile8(frames[f].data() + s * 32);
      const int row = RowFor(rows, slots[s], default_row);
      for (int p = 0; p < 64; ++p) {
        indices[(f * 8 + p / 8) * width + s * 8 + p % 8] =
            static_cast<uint8_t>(row * 16 + values[p]);
      }
    }
  }
  return util::EncodeIndexedPng(width, height, indices, PngPalette(meta));
}

// A manifest copy walks the whole source directory. Check existing parents
// by identity too, so aliases and case-insensitive filesystems cannot make
// the destination a child of the source.
absl::Status CheckPackCopy(const PreviewPack& pack,
                           const fs::path& destination) {
  const auto& root = pack.root;
  std::error_code ec;
  auto cursor = fs::weakly_canonical(destination, ec);
  if (ec || cursor.empty())
    return absl::InvalidArgumentError("Cannot resolve the pack destination");
  for (;;) {
    if (fs::exists(cursor, ec) && fs::equivalent(cursor, root, ec))
      return absl::InvalidArgumentError(
          "Choose an output outside the original pack");
    if (ec)
      return absl::InvalidArgumentError("Cannot check the pack destination");
    const auto parent = cursor.parent_path();
    if (parent == cursor)
      break;
    cursor = parent;
  }
  if (pack.manifest) {
    // A standalone manifest copy must not pull another checkout or project
    // into the result. Reject links so a copy preserves every required file.
    const fs::recursive_directory_iterator end;
    for (fs::recursive_directory_iterator it(root, ec); !ec && it != end;
         it.increment(ec)) {
      const auto& p = it->path();
      const auto type = it->symlink_status(ec);
      if (ec || (!fs::is_directory(type) && !fs::is_regular_file(type)) ||
          p.filename() == ".git" || p.filename() == ".claude" ||
          p.extension() == ".yazeproj" || p.filename() == "project.yaze")
        return absl::InvalidArgumentError(
            "Use a standalone graphics pack without linked files or projects");
    }
    if (ec)
      return absl::InvalidArgumentError("Cannot inspect the graphics pack");
  }
  return absl::OkStatus();
}

absl::Status EnsureNewDirectory(const fs::path& directory) {
  std::error_code ec;
  if (fs::exists(directory, ec)) {
    if (!fs::is_directory(directory, ec) ||
        fs::directory_iterator(directory, ec) != fs::directory_iterator()) {
      return absl::AlreadyExistsError(
          "Output must be a new or empty directory: " + directory.string());
    }
  }
  fs::create_directories(directory, ec);
  if (ec) {
    return absl::InternalError("Cannot create " + directory.string() + ": " +
                               ec.message());
  }
  return absl::OkStatus();
}

absl::Status WriteAndReadBack(const fs::path& path, std::string_view bytes) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  const fs::path temp = path.string() + ".yaze-tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())))
      return absl::InternalError("Cannot write " + temp.string());
  }
  fs::rename(temp, path, ec);
  if (ec) {
    return absl::InternalError("Cannot replace " + path.string() + ": " +
                               ec.message());
  }
  ASSIGN_OR_RETURN(auto readback, ReadText(path));
  if (readback != bytes) {
    return absl::DataLossError("Readback mismatch: " + path.string());
  }
  return absl::OkStatus();
}

absl::StatusOr<PreviewPack> LoadPackArgs(
    const resources::ArgumentParser& parser) {
  if (parser.GetString("manifest").has_value()) {
    ASSIGN_OR_RETURN(int map, parser.GetInt("map"));
    return LoadPreviewPackFromManifest(*parser.GetString("manifest"), map);
  }
  int base_char = 0;
  if (parser.GetString("base-char").has_value()) {
    ASSIGN_OR_RETURN(base_char, parser.GetInt("base-char"));
  }
  return LoadPreviewPackDirectory(*parser.GetString("pack"), base_char);
}

absl::Status ValidatePackSource(const resources::ArgumentParser& parser) {
  const bool pack = parser.GetString("pack").has_value();
  const bool manifest = parser.GetString("manifest").has_value();
  if (pack == manifest) {
    return absl::InvalidArgumentError(
        "Pass exactly one of --pack <dir> or --manifest <file> --map <id>");
  }
  if (manifest && !parser.GetString("map").has_value()) {
    return absl::InvalidArgumentError("--manifest needs --map <id>");
  }
  if (manifest && parser.GetString("base-char").has_value()) {
    return absl::InvalidArgumentError(
        "--base-char comes from the manifest transfer in manifest mode");
  }
  return absl::OkStatus();
}

absl::StatusOr<int> DefaultRow(const resources::ArgumentParser& parser) {
  if (!parser.GetString("default-row").has_value())
    return 0;
  return ParseRanged(*parser.GetString("default-row"), "--default-row", 0, 7);
}

std::string IndexRanges(const std::vector<int>& values) {
  if (values.empty())
    return "none";
  std::vector<std::string> parts;
  size_t i = 0;
  while (i < values.size()) {
    size_t j = i;
    while (j + 1 < values.size() && values[j + 1] == values[j] + 1)
      ++j;
    parts.push_back(j == i ? std::to_string(values[i])
                           : absl::StrCat(values[i], "-", values[j]));
    i = j + 1;
  }
  return absl::StrJoin(parts, ",");
}

ojson* AreaOf(PreviewPack& pack) {
  return pack.manifest ? &pack.manifest->json["areas"][pack.area_index]
                       : nullptr;
}

}  // namespace

// ------------------------------------------------------------ public helpers

std::array<uint8_t, 64> DecodePackTile8(const uint8_t* bytes) {
  std::array<uint8_t, 64> pixels{};
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      uint8_t value = 0;
      for (int plane = 0; plane < 4; ++plane) {
        const uint8_t b = bytes[(plane / 2) * 16 + y * 2 + plane % 2];
        value |= ((b >> (7 - x)) & 1) << plane;
      }
      pixels[y * 8 + x] = value;
    }
  }
  return pixels;
}

void EncodePackTile8(const std::array<uint8_t, 64>& pixels, uint8_t* bytes) {
  std::fill(bytes, bytes + 32, 0);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      const uint8_t value = pixels[y * 8 + x] & 15;
      for (int plane = 0; plane < 4; ++plane) {
        if ((value >> plane) & 1) {
          bytes[(plane / 2) * 16 + y * 2 + plane % 2] |=
              static_cast<uint8_t>(1 << (7 - x));
        }
      }
    }
  }
}

std::map<int, int> PackCharacterRows(const nlohmann::ordered_json& metadata) {
  std::map<int, std::array<int, 8>> counts;
  if (metadata.contains("display_words") &&
      metadata["display_words"].is_object()) {
    for (const auto& [key, words] : metadata["display_words"].items()) {
      if (!words.is_array())
        continue;
      for (const auto& word : words) {
        if (!word.is_number_integer())
          continue;
        const int value = word.get<int>();
        counts[value & 0x3FF][(value >> 10) & 7] += 1;
      }
    }
  }
  std::map<int, int> rows;
  for (const auto& [character, row_counts] : counts) {
    rows[character] = static_cast<int>(
        std::max_element(row_counts.begin(), row_counts.end()) -
        row_counts.begin());
  }
  return rows;
}

std::string SerializePackJson(const PreviewPackFile& file) {
  // Pack files are written by Python json.dumps(indent=2) or compactly; an
  // edited file is always written with 2-space indent and the input's
  // trailing-newline state.
  std::string text = file.json.dump(2);
  if (file.trailing_newline)
    text.push_back('\n');
  return text;
}

std::string PreviewPackSha256(const std::string& resident_sha,
                              const std::string& metadata_sha) {
  return Sha(absl::StrCat("resident.4bpp:", resident_sha,
                          "\nmetadata.json:", metadata_sha, "\n"));
}

absl::StatusOr<std::vector<int>> ParsePackIndexList(const std::string& text) {
  std::vector<int> values;
  if (text == "none")
    return values;
  std::set<int> seen;
  for (absl::string_view part : absl::StrSplit(text, ',')) {
    const auto dash = part.find('-');
    int lo, hi;
    if (dash == absl::string_view::npos) {
      ASSIGN_OR_RETURN(lo, ParseInt(part, "index"));
      hi = lo;
    } else {
      ASSIGN_OR_RETURN(lo, ParseInt(part.substr(0, dash), "index"));
      ASSIGN_OR_RETURN(hi, ParseInt(part.substr(dash + 1), "index"));
    }
    if (hi < lo)
      return absl::InvalidArgumentError("Descending range: " + text);
    for (int v = lo; v <= hi; ++v) {
      if (!seen.insert(v).second)
        return absl::InvalidArgumentError("Repeated index in: " + text);
      values.push_back(v);
    }
  }
  std::sort(values.begin(), values.end());
  return values;
}

absl::Status ExportCompiledAreaPreview(
    const std::filesystem::path& directory, const std::vector<int>& screens,
    const zelda3::OverworldGraphicsPreview& characters,
    const zelda3::OverworldGraphicsDisplayOverrides& display,
    const core::CompiledBuildIdentity& build) {
  if (screens.empty() || characters.size() != screens.size() ||
      display.size() != screens.size() ||
      std::set<int>(screens.begin(), screens.end()).size() != screens.size()) {
    return absl::FailedPreconditionError(
        "Preview requires resident graphics for every physical page");
  }
  constexpr int kBaseWord = 0x2000;
  ojson areas = ojson::array();
  // Two halves can share characters but assign different words to one Tile16.
  // Share only byte-identical transfers. Keep each page's palette and rows.
  std::map<std::string, std::string> transfers;
  std::map<std::string, std::string> metadata;
  for (int page : screens) {
    if (page < 0x80 || page >= 0xC0 || !characters.contains(page) ||
        characters.at(page).empty() || !display.contains(page) ||
        !display.at(page).bg_palette_words ||
        !display.at(page).physical_pages.empty()) {
      return absl::FailedPreconditionError(
          "Missing or unresolved resident graphics for requested page");
    }
    const auto& resolved = display.at(page);
    const auto& tiles = characters.at(page);
    const std::string prefix = absl::StrFormat("page-%02X/", page);
    ojson words = ojson::object();
    for (const auto& [tile, row] : resolved.display_words) {
      words[std::to_string(tile)] = row;
    }
    const auto path = prefix + "metadata.json";
    const ojson meta = {{"palette", *resolved.bg_palette_words},
                        {"display_words", std::move(words)}};
    metadata.emplace(path, meta.dump(2) + "\n");

    // Preserve holes in VRAM (especially around the animation bank). Padding
    // them with zeroes would erase unrelated characters in the editor.
    ojson runs = ojson::array();
    for (auto it = tiles.begin(); it != tiles.end();) {
      int first = it->first;
      int next = first;
      std::string bytes;
      do {
        if (it->first >= 512 ||
            *std::max_element(it->second.begin(), it->second.end()) > 15) {
          return absl::DataLossError("Invalid resident 4bpp character");
        }
        uint8_t encoded[32];
        EncodePackTile8(it->second, encoded);
        bytes.append(reinterpret_cast<const char*>(encoded), sizeof(encoded));
        ++it;
        ++next;
      } while (it != tiles.end() && it->first == next);
      const auto file =
          transfers
              .emplace(bytes, prefix + absl::StrFormat("chr-%03X.4bpp", first))
              .first;
      runs.push_back({{"path", file->second},
                      {"format", "snes4bpp"},
                      {"source_offset", 0},
                      {"byte_count", bytes.size()},
                      {"vram_word_address", kBaseWord + first * 16}});
    }
    areas.push_back({{"parent_map", page},
                     {"bg_character_base_word", kBaseWord},
                     {"metadata_path", path},
                     {"compile_resident", false},
                     {"transfers", std::move(runs)}});
  }

  // Reserve the whole directory. Never replace an existing pack or a project
  // manifest, even if the output name points to one through a symlink.
  std::error_code ec;
  if (!fs::create_directory(directory, ec)) {
    return absl::FailedPreconditionError(
        "Preview output must be a new directory: " + directory.string());
  }
  absl::Cleanup rollback = [&] {
    fs::remove_all(directory, ec);
  };
  for (const auto& [bytes, path] : transfers) {
    RETURN_IF_ERROR(WriteAndReadBack(directory / path, bytes));
  }
  for (const auto& [path, text] : metadata) {
    RETURN_IF_ERROR(WriteAndReadBack(directory / path, text));
  }
  const ojson manifest = {{"schema_version", 1},
                          {"build_snapshot",
                           {{"animation_frame", 0},
                            {"base_rom_sha256", build.base_rom_sha256},
                            {"output_rom_sha256", build.output_rom_sha256},
                            {"receipt_sha256", build.receipt_sha256}}},
                          {"areas", std::move(areas)}};
  const auto path = directory / "preview-v1.json";
  RETURN_IF_ERROR(WriteAndReadBack(path, manifest.dump(2) + "\n"));
  zelda3::OverworldGraphicsDisplayOverrides actual;
  ASSIGN_OR_RETURN(auto decoded, core::LoadOverworldGraphicsPreview(
                                     path.string(), nullptr, &actual));
  if (decoded != characters || actual != display) {
    return absl::DataLossError("Compiled area did not round trip in Yaze");
  }
  std::move(rollback).Cancel();
  return absl::OkStatus();
}

absl::StatusOr<PreviewPack> LoadPreviewPackDirectory(
    const std::filesystem::path& directory, int base_char) {
  if (base_char < 0 || base_char >= kMaxResidentBytes / 32) {
    return absl::InvalidArgumentError("--base-char outside 0-1023");
  }
  PreviewPack pack;
  pack.root = fs::absolute(directory);
  pack.base_char = base_char;
  pack.resident_relative = "resident.4bpp";
  ASSIGN_OR_RETURN(pack.resident, ReadResident(pack.root / "resident.4bpp"));
  pack.original_resident = pack.resident;
  ASSIGN_OR_RETURN(pack.metadata, ReadPackJson(pack.root, "metadata.json"));
  RETURN_IF_ERROR(ValidateMetadata(pack.metadata.json));
  return pack;
}

absl::StatusOr<PreviewPack> LoadPreviewPackFromManifest(
    const std::filesystem::path& manifest_path, int parent_map) {
  PreviewPack pack;
  const fs::path absolute = fs::absolute(manifest_path);
  pack.root = absolute.parent_path();
  ASSIGN_OR_RETURN(auto manifest,
                   ReadPackJson(pack.root, absolute.filename().string()));
  const auto& doc = manifest.json;
  if (doc.value("schema_version", 0) != 1 || !doc.contains("areas") ||
      !doc["areas"].is_array()) {
    return absl::InvalidArgumentError(
        "Pack edits need a schema_version 1 preview manifest with areas");
  }
  for (size_t i = 0; i < doc["areas"].size(); ++i) {
    if (doc["areas"][i].value("parent_map", -1) == parent_map) {
      if (pack.area_index >= 0)
        return absl::InvalidArgumentError("Duplicate manifest parent_map");
      pack.area_index = static_cast<int>(i);
    }
  }
  if (pack.area_index < 0) {
    return absl::NotFoundError(
        absl::StrFormat("No manifest area for parent_map 0x%02X", parent_map));
  }
  const auto& area = doc["areas"][pack.area_index];
  if (!area.contains("transfers") || !area["transfers"].is_array() ||
      area["transfers"].size() != 1 || !area.contains("metadata_path") ||
      !area["metadata_path"].is_string()) {
    return absl::InvalidArgumentError(
        "Pack area needs one resident transfer and a metadata_path");
  }
  const auto& transfer = area["transfers"][0];
  if (transfer.value("format", std::string()) != "snes4bpp" ||
      transfer.value("source_offset", 0) != 0 || !transfer.contains("path") ||
      !transfer["path"].is_string()) {
    return absl::InvalidArgumentError(
        "Pack transfer must be a whole snes4bpp file");
  }
  const int base = area.value("bg_character_base_word", -1);
  const int word = transfer.value("vram_word_address", -1);
  if (base < 0 || word < base || (word - base) % 16 != 0) {
    return absl::InvalidArgumentError("Pack transfer VRAM address invalid");
  }
  pack.parent_map = parent_map;
  pack.base_char = (word - base) / 16;
  pack.resident_relative = transfer["path"].get<std::string>();
  RETURN_IF_ERROR(CheckRelative(pack.resident_relative));
  ASSIGN_OR_RETURN(pack.resident,
                   ReadResident(pack.root / pack.resident_relative));
  if (static_cast<int>(pack.resident.size()) !=
      transfer.value("byte_count", -1)) {
    return absl::InvalidArgumentError(
        "resident file size differs from the manifest byte_count");
  }
  pack.original_resident = pack.resident;
  ASSIGN_OR_RETURN(
      pack.metadata,
      ReadPackJson(pack.root, area["metadata_path"].get<std::string>()));
  RETURN_IF_ERROR(ValidateMetadata(pack.metadata.json));
  pack.manifest = std::move(manifest);
  return pack;
}

// ------------------------------------------------------------------ export

resources::CommandHandler::Descriptor
OverworldPreviewPackExportCommandHandler::Describe() const {
  Descriptor desc;
  desc.display_name = "overworld-preview-pack-export";
  desc.summary =
      "Export an overworld graphics-preview pack to an indexed PNG, an "
      "animation PNG and palette / display-word tables for editing.";
  return desc;
}

absl::Status OverworldPreviewPackExportCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(ValidatePackSource(parser));
  return parser.RequireArgs({"out-dir"});
}

absl::Status OverworldPreviewPackExportCommandHandler::Execute(
    Rom*, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(auto pack, LoadPackArgs(parser));
  ASSIGN_OR_RETURN(int default_row, DefaultRow(parser));
  const fs::path out = *parser.GetString("out-dir");
  RETURN_IF_ERROR(EnsureNewDirectory(out));
  const auto& meta = pack.metadata.json;
  const auto rows = PackCharacterRows(meta);
  const int count = CharCount(pack);

  std::vector<std::vector<uint8_t>> chars;
  std::vector<int> vram_chars;
  for (int i = 0; i < count; ++i) {
    chars.push_back(ResidentChar(pack.resident, i));
    vram_chars.push_back(pack.base_char + i);
  }
  ASSIGN_OR_RETURN(auto resident_png,
                   EncodeCharsPng(chars, vram_chars, 16, (count + 15) / 16,
                                  rows, default_row, meta));
  RETURN_IF_ERROR(
      util::WriteBinaryFile((out / "resident.png").string(), resident_png));

  const auto slots = AnimSlots(meta);
  if (!slots.empty()) {
    ASSIGN_OR_RETURN(auto frames, AnimFrames(meta));
    ASSIGN_OR_RETURN(auto anim_png, EncodeAnimationPng(slots, frames, rows,
                                                       default_row, meta));
    RETURN_IF_ERROR(
        util::WriteBinaryFile((out / "animation.png").string(), anim_png));
  }

  std::string palette_tsv = "# row w0..w15 (BGR555)\n";
  if (meta.contains("palette") && meta["palette"].is_array()) {
    for (int r = 0; r < 8; ++r) {
      absl::StrAppend(&palette_tsv, r);
      for (int c = 0; c < 16; ++c) {
        absl::StrAppendFormat(&palette_tsv, "\t0x%04X",
                              meta["palette"][r * 16 + c].get<int>());
      }
      palette_tsv.push_back('\n');
    }
  }
  RETURN_IF_ERROR(WriteAndReadBack(out / "palette.tsv", palette_tsv));

  std::string words_tsv = "# tile16 w0 w1 w2 w3\n";
  if (meta.contains("display_words") && meta["display_words"].is_object()) {
    for (const auto& [key, words] : meta["display_words"].items()) {
      absl::StrAppend(&words_tsv, key);
      for (const auto& word : words)
        absl::StrAppendFormat(&words_tsv, "\t0x%04X", word.get<int>());
      words_tsv.push_back('\n');
    }
  }
  RETURN_IF_ERROR(WriteAndReadBack(out / "display_words.tsv", words_tsv));

  const std::string resident_sha = Sha(pack.resident);
  const std::string metadata_sha = Sha(pack.metadata.original_text);
  formatter.AddField("pack_root", pack.root.string());
  if (pack.parent_map >= 0)
    formatter.AddField("parent_map",
                       absl::StrFormat("0x%02X", pack.parent_map));
  formatter.AddField("base_char", pack.base_char);
  formatter.AddField("char_count", count);
  formatter.AddField("anim_slot_count", static_cast<int>(slots.size()));
  // In the form --anim-slots takes, so an export can drive the edit.
  formatter.AddField("anim_slots", slots.empty() ? std::string("none")
                                                 : absl::StrJoin(slots, ","));
  formatter.AddField("characters_with_home_row", static_cast<int>(rows.size()));
  formatter.AddField("default_row", default_row);
  formatter.AddField("resident_sha256", resident_sha);
  formatter.AddField("metadata_sha256", metadata_sha);
  formatter.AddField("pack_sha256",
                     PreviewPackSha256(resident_sha, metadata_sha));
  formatter.AddField("out_dir", out.string());
  return absl::OkStatus();
}

namespace {

// The planned bytes of a pack's three files and which of them differ from the
// files that were read.
struct PlannedPack {
  std::string resident_text;
  std::string meta_text;
  std::string manifest_text;
  bool resident_changed = false;
  bool meta_changed = false;
  bool manifest_changed = false;
};

// Writes a planned pack ("out": a new copy, "in-place": the changed files),
// reads every file back and reloads the result through the preview loader.
absl::Status WritePack(const PreviewPack& pack, const std::string& mode,
                       const std::string& out, const PlannedPack& planned,
                       resources::OutputFormatter& formatter) {
  fs::path out_root = pack.root;
  if (mode == "out") {
    out_root = fs::absolute(out);
    std::error_code ec;
    RETURN_IF_ERROR(CheckPackCopy(pack, out_root));
    RETURN_IF_ERROR(EnsureNewDirectory(out_root));
    if (pack.manifest) {
      // The whole manifest directory, so the copy loads on its own.
      fs::copy(pack.root, out_root,
               fs::copy_options::recursive | fs::copy_options::skip_symlinks,
               ec);
      if (ec) {
        return absl::InternalError("Cannot copy pack root: " + ec.message());
      }
    }
  }
  std::vector<std::string> written;
  if (mode == "out" || planned.resident_changed) {
    RETURN_IF_ERROR(WriteAndReadBack(out_root / pack.resident_relative,
                                     planned.resident_text));
    written.push_back(pack.resident_relative);
  }
  if (mode == "out" || planned.meta_changed) {
    RETURN_IF_ERROR(
        WriteAndReadBack(out_root / pack.metadata.relative, planned.meta_text));
    written.push_back(pack.metadata.relative);
  }
  if (pack.manifest && (mode == "out" || planned.manifest_changed)) {
    RETURN_IF_ERROR(WriteAndReadBack(out_root / pack.manifest->relative,
                                     planned.manifest_text));
    written.push_back(pack.manifest->relative);
  }
  // Reload: the written pack must parse to what was planned.
  PreviewPack reloaded;
  if (pack.manifest) {
    ASSIGN_OR_RETURN(reloaded,
                     LoadPreviewPackFromManifest(
                         out_root / pack.manifest->relative, pack.parent_map));
    zelda3::OverworldGraphicsDisplayOverrides overrides;
    ASSIGN_OR_RETURN(auto preview,
                     core::LoadOverworldGraphicsPreview(
                         (out_root / pack.manifest->relative).string(), nullptr,
                         &overrides));
    const auto& tiles = preview.at(pack.parent_map);
    for (int i = 0; i < CharCount(pack); ++i) {
      const auto it = tiles.find(static_cast<uint16_t>(pack.base_char + i));
      if (it == tiles.end() ||
          it->second != DecodePackTile8(pack.resident.data() + i * 32)) {
        return absl::DataLossError(absl::StrFormat(
            "Preview loader readback differs at character %d", i));
      }
    }
  } else {
    ASSIGN_OR_RETURN(reloaded,
                     LoadPreviewPackDirectory(out_root, pack.base_char));
  }
  if (reloaded.resident != pack.resident ||
      reloaded.metadata.json != pack.metadata.json) {
    return absl::DataLossError("Pack reload differs from the planned edit");
  }
  formatter.AddField("written", true);
  formatter.AddField("out_root", out_root.string());
  formatter.BeginArray("written_files");
  for (const auto& file : written)
    formatter.AddArrayItem(file);
  formatter.EndArray();
  formatter.AddField("readback_verified", true);
  return absl::OkStatus();
}

}  // namespace

// -------------------------------------------------------------------- edit

resources::CommandHandler::Descriptor
OverworldPreviewPackEditCommandHandler::Describe() const {
  Descriptor desc;
  desc.display_name = "overworld-preview-pack-edit";
  desc.summary =
      "Import pixels and edit palette, display words, animation and compile "
      "flags of an overworld graphics-preview pack; dry-run diff, copy-out "
      "and readback.";
  return desc;
}

absl::Status OverworldPreviewPackEditCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(ValidatePackSource(parser));
  const int modes = (parser.HasFlag("dry-run") ? 1 : 0) +
                    (parser.GetString("out").has_value() ? 1 : 0) +
                    (parser.HasFlag("in-place") ? 1 : 0);
  if (modes != 1) {
    return absl::InvalidArgumentError(
        "Pass exactly one of --dry-run, --out <new dir> or --in-place");
  }
  const bool manifest = parser.GetString("manifest").has_value();
  if (!manifest && (parser.GetString("compile-resident").has_value() ||
                    parser.GetString("compile-palette-indices").has_value())) {
    return absl::InvalidArgumentError(
        "--compile-resident and --compile-palette-indices live in the "
        "manifest area: use --manifest <file> --map <id>");
  }
  if (parser.GetString("at-char").has_value() &&
      !parser.GetString("png").has_value()) {
    return absl::InvalidArgumentError("--at-char needs --png");
  }
  return absl::OkStatus();
}

absl::Status OverworldPreviewPackEditCommandHandler::Execute(
    Rom*, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(auto pack, LoadPackArgs(parser));
  ASSIGN_OR_RETURN(int default_row, DefaultRow(parser));
  auto& meta = pack.metadata.json;
  const ojson original_meta = meta;
  const std::optional<ojson> original_manifest =
      pack.manifest ? std::optional<ojson>(pack.manifest->json) : std::nullopt;
  const int original_count = CharCount(pack);
  const auto original_slots = AnimSlots(meta);
  ASSIGN_OR_RETURN(const auto original_frames, AnimFrames(meta));

  // 1. Palette.
  auto palette_word = [&](int index) -> ojson& {
    return meta["palette"][index];
  };
  const bool has_palette =
      meta.contains("palette") && meta["palette"].is_array();
  if (parser.GetString("palette-tsv").has_value() ||
      !parser.GetStrings("palette-row").empty() ||
      !parser.GetStrings("palette-color").empty()) {
    if (!has_palette) {
      return absl::FailedPreconditionError(
          "Pack metadata has no 128-word palette to edit");
    }
  }
  if (auto tsv = parser.GetString("palette-tsv"); tsv.has_value()) {
    ASSIGN_OR_RETURN(auto rows, ReadTsv(*tsv));
    for (const auto& cells : rows) {
      if (cells.size() != 17) {
        return absl::InvalidArgumentError(
            "palette.tsv rows need <row> and 16 words");
      }
      ASSIGN_OR_RETURN(int row, ParseRanged(cells[0], "palette row", 0, 7));
      for (int c = 0; c < 16; ++c) {
        ASSIGN_OR_RETURN(int word,
                         ParseRanged(cells[c + 1], "palette word", 0, 0x7FFF));
        palette_word(row * 16 + c) = word;
      }
    }
  }
  for (const auto& spec : parser.GetStrings("palette-row")) {
    ASSIGN_OR_RETURN(auto kv, SplitAssign(spec, "palette-row"));
    ASSIGN_OR_RETURN(int row, ParseRanged(kv.first, "palette row", 0, 7));
    ASSIGN_OR_RETURN(auto words,
                     ParseWordList(kv.second, 16, 0x7FFF, "palette word"));
    for (int c = 0; c < 16; ++c)
      palette_word(row * 16 + c) = words[c];
  }
  for (const auto& spec : parser.GetStrings("palette-color")) {
    ASSIGN_OR_RETURN(auto kv, SplitAssign(spec, "palette-color"));
    ASSIGN_OR_RETURN(int index, ParseRanged(kv.first, "palette index", 0, 127));
    ASSIGN_OR_RETURN(int word,
                     ParseRanged(kv.second, "palette word", 0, 0x7FFF));
    palette_word(index) = word;
  }

  // 2. Display words.
  if (auto tsv = parser.GetString("display-words-tsv"); tsv.has_value()) {
    ASSIGN_OR_RETURN(auto rows, ReadTsv(*tsv));
    ojson replacement = ojson::object();
    for (const auto& cells : rows) {
      if (cells.size() != 5) {
        return absl::InvalidArgumentError(
            "display_words.tsv rows need <tile16> and 4 words");
      }
      ASSIGN_OR_RETURN(int tile, ParseRanged(cells[0], "tile16", 0, 4095));
      ojson words = ojson::array();
      for (int q = 0; q < 4; ++q) {
        ASSIGN_OR_RETURN(int word,
                         ParseRanged(cells[q + 1], "display word", 0, 0xFFFF));
        words.push_back(word);
      }
      if (replacement.contains(std::to_string(tile))) {
        return absl::InvalidArgumentError(
            absl::StrCat("display_words.tsv repeats tile16 ", tile));
      }
      replacement[std::to_string(tile)] = std::move(words);
    }
    // The file's row order is kept: export writes the pack's own key order,
    // so export -> import is byte-identical whatever order the pack used.
    DisplayWords(meta) = std::move(replacement);
  }
  bool added_display_word = false;
  for (const auto& spec : parser.GetStrings("display-word")) {
    ASSIGN_OR_RETURN(auto kv, SplitAssign(spec, "display-word"));
    ASSIGN_OR_RETURN(int tile, ParseRanged(kv.first, "tile16", 0, 4095));
    ASSIGN_OR_RETURN(auto words,
                     ParseWordList(kv.second, 4, 0xFFFF, "display word"));
    auto& all = DisplayWords(meta);
    const std::string key = std::to_string(tile);
    if (!all.contains(key))
      added_display_word = true;
    all[key] = ojson(words);
  }
  for (const auto& spec : parser.GetStrings("remove-display-word")) {
    ASSIGN_OR_RETURN(int tile, ParseRanged(spec, "tile16", 0, 4095));
    auto& all = DisplayWords(meta);
    if (all.erase(std::to_string(tile)) == 0) {
      return absl::NotFoundError(
          absl::StrCat("No display_words entry for tile16 ", tile));
    }
  }
  if (added_display_word)
    SortDisplayWords(meta);

  // 3. Animation slots (frames follow in step 6).
  std::vector<int> slots = original_slots;
  std::vector<std::vector<uint8_t>> frames = original_frames;
  bool remove_animation = false;
  if (auto spec = parser.GetString("anim-slots"); spec.has_value()) {
    if (*spec == "none") {
      remove_animation = true;
      slots.clear();
      frames.clear();
    } else {
      std::vector<int> parsed;
      std::set<int> seen;
      for (absl::string_view part : absl::StrSplit(*spec, ',')) {
        ASSIGN_OR_RETURN(int slot,
                         ParseRanged(part, "animation slot", kAnimFirstSlot,
                                     kAnimSlotEnd - 1));
        if (!seen.insert(slot).second)
          return absl::InvalidArgumentError("Repeated animation slot");
        parsed.push_back(slot);
      }
      if (parsed.size() != slots.size() &&
          !parser.GetString("anim-png").has_value()) {
        return absl::InvalidArgumentError(
            "Changing the animation slot count needs --anim-png with the new "
            "frames");
      }
      slots = std::move(parsed);
    }
  }

  // 4. Manifest compile flags.
  if (ojson* area = AreaOf(pack)) {
    if (auto flag = parser.GetString("compile-resident"); flag.has_value()) {
      if (*flag != "on" && *flag != "off")
        return absl::InvalidArgumentError("--compile-resident takes on|off");
      (*area)["compile_resident"] = *flag == "on";
    }
    if (auto list = parser.GetString("compile-palette-indices");
        list.has_value()) {
      ASSIGN_OR_RETURN(auto indices, ParsePackIndexList(*list));
      for (int index : indices) {
        if (index < 32 || index > 127) {
          return absl::InvalidArgumentError(
              "compile_palette_indices must be within 32-127");
        }
      }
      if (indices.empty()) {
        area->erase("compile_palette_indices");
      } else {
        (*area)["compile_palette_indices"] = ojson(indices);
      }
    }
  }

  // 5. Resident size.
  if (auto spec = parser.GetString("char-count"); spec.has_value()) {
    ASSIGN_OR_RETURN(int count, ParseRanged(*spec, "--char-count", 1,
                                            kMaxResidentBytes / 32));
    pack.resident.resize(static_cast<size_t>(count) * 32, 0);
  }
  const int count = CharCount(pack);
  if ((pack.base_char + count) * 32 > kMaxResidentBytes) {
    return absl::InvalidArgumentError("Resident characters run past VRAM");
  }

  // 6. Pixels: rows come from the edited display words.
  const auto rows = PackCharacterRows(meta);
  PixelImport pixels;
  if (auto png = parser.GetString("png"); png.has_value()) {
    ASSIGN_OR_RETURN(auto tiles, PngTiles(*png, nullptr));
    int first = 0;
    const bool partial = parser.GetString("at-char").has_value();
    if (partial) {
      ASSIGN_OR_RETURN(first, ParseRanged(*parser.GetString("at-char"),
                                          "--at-char", 0, count - 1));
    } else if (static_cast<int>(tiles.size()) < count) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "PNG holds %d characters; the pack has %d (use --at-char for a "
          "partial import or --char-count to shrink)",
          tiles.size(), count));
    }
    for (size_t i = 0; i < tiles.size(); ++i) {
      const int index = first + static_cast<int>(i);
      if (index >= count) {
        if (partial) {
          return absl::InvalidArgumentError(
              "PNG runs past the last resident character");
        }
        // Sheet padding past the last character must stay color 0.
        for (int p = 0; p < 64; ++p) {
          if (tiles[i][p] % 16 != 0) {
            return absl::InvalidArgumentError(absl::StrFormat(
                "PNG padding character %d is not empty (use --char-count)",
                index));
          }
        }
        continue;
      }
      const int vram = pack.base_char + index;
      ImportTile(tiles[i], vram, RowFor(rows, vram, default_row), pixels,
                 pack.resident.data() + index * 32);
    }
  }
  for (const auto& spec : parser.GetStrings("tile8")) {
    ASSIGN_OR_RETURN(auto kv, SplitAssign(spec, "tile8"));
    ASSIGN_OR_RETURN(int index,
                     ParseRanged(kv.first, "--tile8 character", 0, count - 1));
    ASSIGN_OR_RETURN(
        auto raw,
        core::graphics_preview_internal::DecodeHexPayload(kv.second, 64));
    PackTile8Indices tile{};
    std::copy(raw.begin(), raw.end(), tile.begin());
    const int vram = pack.base_char + index;
    ImportTile(tile, vram, RowFor(rows, vram, default_row), pixels,
               pack.resident.data() + index * 32);
  }
  if (auto png = parser.GetString("anim-png"); png.has_value()) {
    if (slots.empty()) {
      return absl::InvalidArgumentError(
          "--anim-png needs animation slots (--anim-slots)");
    }
    int columns = 0;
    ASSIGN_OR_RETURN(auto tiles, PngTiles(*png, &columns));
    if (columns != static_cast<int>(slots.size()) ||
        tiles.size() != slots.size() * kAnimFrames) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--anim-png must be %d x 24 pixels (one column per slot)",
          slots.size() * 8));
    }
    frames.assign(kAnimFrames, std::vector<uint8_t>(slots.size() * 32));
    for (int f = 0; f < kAnimFrames; ++f) {
      for (size_t s = 0; s < slots.size(); ++s) {
        ImportTile(tiles[f * slots.size() + s], slots[s],
                   RowFor(rows, slots[s], default_row), pixels,
                   frames[f].data() + s * 32);
      }
    }
  }
  if (pixels.violation_count > 0) {
    nlohmann::json listed = nlohmann::json::array();
    for (const auto& v : pixels.violations) {
      listed.push_back({{"character", v.character},
                        {"x", v.x},
                        {"y", v.y},
                        {"index", v.index},
                        {"row", v.row}});
    }
    formatter.AddField("pixel_violation_count",
                       static_cast<int>(pixels.violation_count));
    formatter.AddRawJsonField("pixel_violations", listed.dump());
    return absl::InvalidArgumentError(absl::StrFormat(
        "%d pixels use a palette index outside their character's row "
        "(first: character %d at %d,%d index %d, row %d)",
        pixels.violation_count, pixels.violations[0].character,
        pixels.violations[0].x, pixels.violations[0].y,
        pixels.violations[0].index, pixels.violations[0].row));
  }
  if (remove_animation) {
    meta.erase("animation");
  } else if (!slots.empty() &&
             (slots != original_slots || frames != original_frames)) {
    SetAnimation(meta, slots, frames);
  }

  // 7. Validate the result.
  RETURN_IF_ERROR(ValidateMetadata(meta));
  for (int slot : slots) {
    if (slot >= pack.base_char && slot < pack.base_char + count) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Animation slot %d overlaps the resident characters", slot));
    }
  }
  if (ojson* area = AreaOf(pack)) {
    (*area)["transfers"][0]["byte_count"] =
        static_cast<int>(pack.resident.size());
    if ((*area).value("compile_resident", false) &&
        (*area).contains("compile_palette_indices") &&
        !(meta.contains("palette") && meta["palette"].is_array())) {
      return absl::FailedPreconditionError(
          "compile_palette_indices needs a 128-word palette");
    }
  }

  // 8. Diff.
  const bool meta_changed = meta != original_meta;
  const bool manifest_changed =
      pack.manifest && pack.manifest->json != *original_manifest;
  const bool resident_changed = pack.resident != pack.original_resident;
  const std::string meta_text = meta_changed ? SerializePackJson(pack.metadata)
                                             : pack.metadata.original_text;
  const std::string manifest_text = !pack.manifest ? std::string()
                                    : manifest_changed
                                        ? SerializePackJson(*pack.manifest)
                                        : pack.manifest->original_text;
  const std::string resident_text(pack.resident.begin(), pack.resident.end());

  nlohmann::json diff;
  std::vector<int> changed_chars;
  for (int i = 0; i < std::max(count, original_count); ++i) {
    const bool before = i < original_count;
    const bool after = i < count;
    if (before != after ||
        !std::equal(pack.resident.begin() + i * 32,
                    pack.resident.begin() + i * 32 + 32,
                    pack.original_resident.begin() + i * 32)) {
      changed_chars.push_back(i);
    }
  }
  diff["char_count"] = {{"before", original_count}, {"after", count}};
  diff["changed_characters"] = changed_chars;
  std::vector<int> palette_changed;
  if (original_meta.contains("palette") && meta.contains("palette") &&
      original_meta["palette"].is_array() && meta["palette"].is_array()) {
    for (int i = 0; i < 128; ++i) {
      if (original_meta["palette"][i] != meta["palette"][i])
        palette_changed.push_back(i);
    }
  }
  diff["palette_indices_changed"] = palette_changed;
  std::vector<int> words_added, words_removed, words_changed;
  const ojson empty = ojson::object();
  const ojson& old_words = original_meta.contains("display_words")
                               ? original_meta["display_words"]
                               : empty;
  const ojson& new_words =
      meta.contains("display_words") ? meta["display_words"] : empty;
  for (const auto& [key, value] : new_words.items()) {
    if (!old_words.contains(key))
      words_added.push_back(std::stoi(key));
    else if (old_words[key] != value)
      words_changed.push_back(std::stoi(key));
  }
  for (const auto& [key, value] : old_words.items()) {
    if (!new_words.contains(key))
      words_removed.push_back(std::stoi(key));
  }
  diff["display_words"] = {{"added", words_added},
                           {"removed", words_removed},
                           {"changed", words_changed}};
  std::vector<int> frames_changed;
  for (int f = 0; f < kAnimFrames; ++f) {
    const bool had = static_cast<size_t>(f) < original_frames.size();
    const bool has = static_cast<size_t>(f) < frames.size();
    if (had != has || (had && original_frames[f] != frames[f]))
      frames_changed.push_back(f);
  }
  diff["animation"] = {{"slots_before", original_slots},
                       {"slots_after", slots},
                       {"frames_changed", frames_changed}};
  if (pack.manifest) {
    const auto& old_area = (*original_manifest)["areas"][pack.area_index];
    const auto& new_area = *AreaOf(pack);
    auto indices = [](const ojson& a) {
      std::vector<int> v;
      if (a.contains("compile_palette_indices"))
        for (const auto& i : a["compile_palette_indices"])
          v.push_back(i.get<int>());
      return v;
    };
    diff["manifest"] = {
        {"compile_resident_before", old_area.value("compile_resident", false)},
        {"compile_resident_after", new_area.value("compile_resident", false)},
        {"compile_palette_indices_before", IndexRanges(indices(old_area))},
        {"compile_palette_indices_after", IndexRanges(indices(new_area))},
        {"byte_count_before", old_area["transfers"][0].value("byte_count", 0)},
        {"byte_count_after", new_area["transfers"][0].value("byte_count", 0)}};
  }
  // Display words that point past the resident characters (and not at an
  // animation slot) draw characters this pack does not supply.
  std::set<int> supplied(slots.begin(), slots.end());
  int outside = 0;
  for (const auto& [key, words] : new_words.items()) {
    for (const auto& word : words) {
      const int character = word.get<int>() & 0x3FF;
      if ((character < pack.base_char || character >= pack.base_char + count) &&
          !supplied.contains(character)) {
        ++outside;
      }
    }
  }
  diff["display_word_quadrants_outside_pack"] = outside;

  const std::string resident_before = Sha(pack.original_resident);
  const std::string meta_before = Sha(pack.metadata.original_text);
  const std::string resident_after = Sha(resident_text);
  const std::string meta_after = Sha(meta_text);

  std::string mode = parser.HasFlag("dry-run")    ? "dry-run"
                     : parser.HasFlag("in-place") ? "in-place"
                                                  : "out";
  formatter.AddField("mode", mode);
  formatter.AddField("pack_root", pack.root.string());
  if (pack.parent_map >= 0)
    formatter.AddField("parent_map",
                       absl::StrFormat("0x%02X", pack.parent_map));
  formatter.AddField("resident_changed", resident_changed);
  formatter.AddField("metadata_changed", meta_changed);
  formatter.AddField("manifest_changed", manifest_changed);
  formatter.AddField("changed_character_count",
                     static_cast<int>(changed_chars.size()));
  formatter.AddField("resident_sha256_before", resident_before);
  formatter.AddField("resident_sha256_after", resident_after);
  formatter.AddField("metadata_sha256_before", meta_before);
  formatter.AddField("metadata_sha256_after", meta_after);
  formatter.AddField("pack_sha256_before",
                     PreviewPackSha256(resident_before, meta_before));
  formatter.AddField("pack_sha256_after",
                     PreviewPackSha256(resident_after, meta_after));
  if (pack.manifest) {
    formatter.AddField("manifest_sha256_before",
                       Sha(pack.manifest->original_text));
    formatter.AddField("manifest_sha256_after", Sha(manifest_text));
  }
  formatter.AddRawJsonField("diff", diff.dump());
  if (mode == "dry-run") {
    formatter.AddField("written", false);
    return absl::OkStatus();
  }

  // 9. Write and read back.
  return WritePack(pack, mode, parser.GetString("out").value_or(""),
                   {resident_text, meta_text, manifest_text, resident_changed,
                    meta_changed, manifest_changed},
                   formatter);
}

// ---------------------------------------------------------- import formation

namespace {

constexpr int kClear = -1;  // no art here: the backing shows through

// A PNG as BGR555 words, kClear where alpha is 0.
struct ColorCanvas {
  int width = 0;
  int height = 0;
  std::vector<int> pixels;
  int& at(int x, int y) { return pixels[y * width + x]; }
  int at(int x, int y) const { return pixels[y * width + x]; }
};

using ColorTile8 = std::array<int, 64>;

absl::StatusOr<ColorCanvas> ReadColorPng(const std::string& path) {
  ASSIGN_OR_RETURN(auto bytes, util::ReadBinaryFile(path));
  ASSIGN_OR_RETURN(auto png, util::DecodePng(bytes));
  ColorCanvas canvas{png.width, png.height, {}};
  canvas.pixels.reserve(png.width * png.height);
  for (int i = 0; i < png.width * png.height; ++i) {
    std::array<uint8_t, 4> c{};
    if (png.indexed) {
      if (png.indices[i] >= png.palette.size())
        return absl::InvalidArgumentError("PNG index past its palette: " +
                                          path);
      c = png.palette[png.indices[i]];
    } else {
      std::copy_n(png.rgba.begin() + i * 4, 4, c.begin());
    }
    if (c[3] != 0 && c[3] != 255) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s has a half-transparent pixel at %d,%d; use alpha 0 or 255", path,
          i % png.width, i / png.width));
    }
    canvas.pixels.push_back(c[3] == 0 ? kClear
                                      : (c[0] >> 3) | ((c[1] >> 3) << 5) |
                                            ((c[2] >> 3) << 10));
  }
  return canvas;
}

absl::StatusOr<std::vector<int>> ParseInts(std::string_view text, size_t count,
                                           const std::string& what) {
  std::vector<int> values;
  for (std::string_view part : absl::StrSplit(text, ',')) {
    ASSIGN_OR_RETURN(int value, ParseInt(part, what));
    values.push_back(value);
  }
  if (values.size() != count) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s needs %d comma-separated values: %s", what, count,
                        std::string(text)));
  }
  return values;
}

struct FormationCell {
  int x = 0;
  int y = 0;
  int tile16 = 0;
  int backing = -1;
  int priority_mask = 0;  // bit q: quadrant q draws over Link
};

// Colors one display word draws: kClear where the character has index 0.
ColorTile8 WordColors(const std::vector<uint8_t>& resident, int base_char,
                      const std::vector<int>& palette, int word) {
  const auto pixels =
      DecodePackTile8(resident.data() + ((word & 0x3FF) - base_char) * 32);
  const int row = (word >> 10) & 7;
  ColorTile8 colors{};
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      const int value = pixels[((word & 0x8000) ? 7 - y : y) * 8 +
                               ((word & 0x4000) ? 7 - x : x)];
      colors[y * 8 + x] = value == 0 ? kClear : palette[row * 16 + value];
    }
  }
  return colors;
}

}  // namespace

resources::CommandHandler::Descriptor
OverworldPreviewPackImportFormationCommandHandler::Describe() const {
  Descriptor desc;
  desc.display_name = "overworld-preview-pack-import-formation";
  desc.summary =
      "Import a PNG formation over a named backing Tile16 as the display art "
      "of hand-listed Tile16 ids in a graphics-preview pack: exact colors, "
      "character reuse, dry-run, copy-out and readback.";
  return desc;
}

absl::Status OverworldPreviewPackImportFormationCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(ValidatePackSource(parser));
  const int modes = (parser.HasFlag("dry-run") ? 1 : 0) +
                    (parser.GetString("out").has_value() ? 1 : 0) +
                    (parser.HasFlag("in-place") ? 1 : 0);
  if (modes != 1) {
    return absl::InvalidArgumentError(
        "Pass exactly one of --dry-run, --out <new dir> or --in-place");
  }
  if (!parser.GetString("png").has_value())
    return absl::InvalidArgumentError("--png <file> is required");
  if (parser.GetStrings("cell").empty()) {
    return absl::InvalidArgumentError(
        "List every Tile16 to draw: --cell <x>,<y>=<tile16>[/<backing>]");
  }
  return absl::OkStatus();
}

absl::Status OverworldPreviewPackImportFormationCommandHandler::Execute(
    Rom*, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(auto pack, LoadPackArgs(parser));
  auto& meta = pack.metadata.json;
  if (!meta.contains("palette") || !meta["palette"].is_array()) {
    return absl::FailedPreconditionError(
        "Pack metadata has no 128-word palette to match colors against");
  }
  const auto palette = meta["palette"].get<std::vector<int>>();
  const auto slots = AnimSlots(meta);
  auto& words = DisplayWords(meta);
  const ojson original_words = words;

  // 1. The art: PNG, minus cleared boxes, plus layers, with listed recolors.
  ASSIGN_OR_RETURN(auto canvas, ReadColorPng(*parser.GetString("png")));
  if (canvas.width % 16 != 0 || canvas.height % 16 != 0) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--png is %dx%d; it must be whole 16x16 cells",
                        canvas.width, canvas.height));
  }
  for (const auto& spec : parser.GetStrings("clear")) {
    ASSIGN_OR_RETURN(auto box, ParseInts(spec, 4, "--clear"));
    if (box[0] < 0 || box[1] < 0 || box[2] <= 0 || box[3] <= 0 ||
        box[0] + box[2] > canvas.width || box[1] + box[3] > canvas.height) {
      return absl::InvalidArgumentError("--clear box is outside the PNG: " +
                                        spec);
    }
    for (int y = box[1]; y < box[1] + box[3]; ++y) {
      for (int x = box[0]; x < box[0] + box[2]; ++x)
        canvas.at(x, y) = kClear;
    }
  }
  for (const auto& spec : parser.GetStrings("layer")) {
    const size_t split = spec.rfind('@');
    if (split == std::string::npos)
      return absl::InvalidArgumentError("--layer needs <png>@<x>,<y>: " + spec);
    ASSIGN_OR_RETURN(auto layer, ReadColorPng(spec.substr(0, split)));
    ASSIGN_OR_RETURN(auto at, ParseInts(spec.substr(split + 1), 2, "--layer"));
    if (at[0] < 0 || at[1] < 0 || at[0] + layer.width > canvas.width ||
        at[1] + layer.height > canvas.height) {
      return absl::InvalidArgumentError("--layer does not fit the PNG: " +
                                        spec);
    }
    for (int y = 0; y < layer.height; ++y) {
      for (int x = 0; x < layer.width; ++x) {
        if (layer.at(x, y) != kClear)
          canvas.at(at[0] + x, at[1] + y) = layer.at(x, y);
      }
    }
  }
  std::map<int, int> recolor;
  for (const auto& spec : parser.GetStrings("color")) {
    ASSIGN_OR_RETURN(auto parts, SplitAssign(spec, "--color"));
    ASSIGN_OR_RETURN(int from, ParseRanged(parts.first, "--color", 0, 0x7FFF));
    ASSIGN_OR_RETURN(int to, ParseRanged(parts.second, "--color", 0, 0x7FFF));
    recolor[from] = to;
  }
  int recolored = 0;
  for (int& pixel : canvas.pixels) {
    if (const auto it = recolor.find(pixel); it != recolor.end()) {
      pixel = it->second;
      ++recolored;
    }
  }

  // 2. Cells.
  int default_backing = -1;
  if (parser.GetString("backing").has_value()) {
    ASSIGN_OR_RETURN(default_backing, ParseRanged(*parser.GetString("backing"),
                                                  "--backing", 0, 0xFFF));
  }
  std::vector<FormationCell> cells;
  std::set<int> targets;
  for (const auto& spec : parser.GetStrings("cell")) {
    ASSIGN_OR_RETURN(auto parts, SplitAssign(spec, "--cell"));
    ASSIGN_OR_RETURN(auto at, ParseInts(parts.first, 2, "--cell"));
    FormationCell cell{at[0], at[1], 0, default_backing, 0};
    const std::vector<std::string> ids = absl::StrSplit(parts.second, '/');
    if (ids.size() > 2)
      return absl::InvalidArgumentError("--cell has too many ids: " + spec);
    ASSIGN_OR_RETURN(cell.tile16, ParseRanged(ids[0], "--cell", 0, 0xFFF));
    if (ids.size() == 2) {
      ASSIGN_OR_RETURN(cell.backing, ParseRanged(ids[1], "--cell", 0, 0xFFF));
    }
    if (cell.x < 0 || cell.y < 0 || cell.x >= canvas.width / 16 ||
        cell.y >= canvas.height / 16) {
      return absl::InvalidArgumentError("--cell is outside the PNG: " + spec);
    }
    if (!targets.insert(cell.tile16).second) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Tile16 0x%03X is listed twice", cell.tile16));
    }
    if (words.contains(std::to_string(cell.tile16)) &&
        !parser.HasFlag("replace")) {
      return absl::AlreadyExistsError(absl::StrFormat(
          "Tile16 0x%03X already has display art; pass --replace to change it",
          cell.tile16));
    }
    cells.push_back(cell);
  }
  for (const auto& cell : cells) {
    if (targets.contains(cell.backing)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Tile16 0x%03X is both a target and a backing", cell.backing));
    }
  }
  for (const auto& spec : parser.GetStrings("priority-cell")) {
    const std::vector<std::string> parts = absl::StrSplit(spec, ':');
    ASSIGN_OR_RETURN(auto at, ParseInts(parts[0], 2, "--priority-cell"));
    int mask = parts.size() == 1 ? 15 : 0;
    if (parts.size() > 2)
      return absl::InvalidArgumentError("Bad --priority-cell: " + spec);
    if (parts.size() == 2) {
      ASSIGN_OR_RETURN(auto quadrants, ParsePackIndexList(parts[1]));
      for (int q : quadrants) {
        if (q > 3)
          return absl::InvalidArgumentError("Quadrants are 0-3: " + spec);
        mask |= 1 << q;
      }
    }
    const auto it = std::find_if(cells.begin(), cells.end(), [&](auto& c) {
      return c.x == at[0] && c.y == at[1];
    });
    if (it == cells.end()) {
      return absl::InvalidArgumentError(
          "--priority-cell names a cell without --cell: " + spec);
    }
    it->priority_mask = mask;
  }
  ASSIGN_OR_RETURN(
      auto rows, ParsePackIndexList(parser.GetString("rows").value_or("2-7")));
  if (rows.empty() || rows.back() > 7)
    return absl::InvalidArgumentError("--rows takes palette rows 0-7");
  int char_limit = 448;  // the animation slots start here
  if (parser.GetString("char-limit").has_value()) {
    ASSIGN_OR_RETURN(char_limit, ParseRanged(*parser.GetString("char-limit"),
                                             "--char-limit", 1, 1024));
  }

  // 3. Compose, match and add characters.
  const int original_count = CharCount(pack);
  int reused = 0;
  int kept_backing = 0;
  nlohmann::json placed = nlohmann::json::array();
  nlohmann::json misfits = nlohmann::json::array();
  std::map<std::vector<int>, int> seen_tiles;
  for (const auto& [key, value] : original_words.items()) {
    if (!targets.contains(std::stoi(key)))
      seen_tiles.emplace(value.get<std::vector<int>>(), std::stoi(key));
  }
  for (const auto& cell : cells) {
    std::vector<int> cell_words;
    for (int q = 0; q < 4; ++q) {
      const int left = cell.x * 16 + (q % 2) * 8;
      const int top = cell.y * 16 + (q / 2) * 8;
      ColorTile8 art{};
      int clear = 0;
      for (int p = 0; p < 64; ++p) {
        art[p] = canvas.at(left + p % 8, top + p / 8);
        clear += art[p] == kClear;
      }
      const int priority = (cell.priority_mask >> q & 1) ? 0x2000 : 0;
      if (clear > 0) {
        if (cell.backing < 0) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "Cell %d,%d quadrant %d has transparent pixels; name what shows "
              "through with --backing or --cell <x>,<y>=<id>/<backing>",
              cell.x, cell.y, q));
        }
        const std::string key = std::to_string(cell.backing);
        if (!original_words.contains(key)) {
          return absl::NotFoundError(absl::StrFormat(
              "Backing Tile16 0x%03X has no display words in this pack",
              cell.backing));
        }
        const int word = original_words[key][q].get<int>();
        if (clear == 64) {
          cell_words.push_back(word | priority);
          ++kept_backing;
          continue;
        }
        const int character = word & 0x3FF;
        if (std::find(slots.begin(), slots.end(), character) != slots.end()) {
          return absl::FailedPreconditionError(absl::StrFormat(
              "Backing Tile16 0x%03X quadrant %d is animated; art over it "
              "would freeze one frame",
              cell.backing, q));
        }
        if (character < pack.base_char ||
            character >= pack.base_char + original_count) {
          return absl::FailedPreconditionError(absl::StrFormat(
              "Backing Tile16 0x%03X quadrant %d uses character %d, which "
              "this pack does not supply",
              cell.backing, q, character));
        }
        const auto under =
            WordColors(pack.resident, pack.base_char, palette, word);
        for (int p = 0; p < 64; ++p) {
          if (art[p] == kClear)
            art[p] = under[p];
        }
      }
      // Rows that hold every color. Color 0 of a row is transparent.
      std::vector<std::pair<int, std::array<uint8_t, 64>>> fits;
      std::set<int> fewest_missing;
      for (int row : rows) {
        std::array<uint8_t, 64> values{};
        std::set<int> missing;
        for (int p = 0; p < 64; ++p) {
          if (art[p] == kClear)
            continue;
          int value = 1;
          while (value < 16 && palette[row * 16 + value] != art[p])
            ++value;
          if (value == 16)
            missing.insert(art[p]);
          else
            values[p] = static_cast<uint8_t>(value);
        }
        if (missing.empty())
          fits.emplace_back(row, values);
        else if (fewest_missing.empty() ||
                 missing.size() < fewest_missing.size())
          fewest_missing = missing;
      }
      if (fits.empty()) {
        std::vector<std::string> colors;
        for (int color : fewest_missing)
          colors.push_back(absl::StrFormat("0x%04X", color));
        misfits.push_back({{"cell", {cell.x, cell.y}},
                           {"quadrant", q},
                           {"missing_from_closest_row", colors}});
        cell_words.push_back(0);
        continue;
      }
      int found = -1;
      for (const auto& [row, values] : fits) {
        for (int c = 0; c < CharCount(pack) && found < 0; ++c) {
          for (int flip = 0; flip < 4 && found < 0; ++flip) {
            const int word = (pack.base_char + c) | (row << 10) | (flip << 14);
            if (WordColors(pack.resident, pack.base_char, palette, word) == art)
              found = word;
          }
        }
        if (found >= 0)
          break;
      }
      if (found >= 0) {
        ++reused;
      } else {
        found = (pack.base_char + CharCount(pack)) | (fits[0].first << 10);
        pack.resident.resize(pack.resident.size() + 32);
        EncodePackTile8(fits[0].second,
                        pack.resident.data() + pack.resident.size() - 32);
      }
      cell_words.push_back(found | priority);
    }
    nlohmann::json row = {{"cell", {cell.x, cell.y}},
                          {"tile16", absl::StrFormat("0x%03X", cell.tile16)},
                          {"display_words", cell_words}};
    if (const auto [it, added] = seen_tiles.emplace(cell_words, cell.tile16);
        !added) {
      row["same_art_as"] = absl::StrFormat("0x%03X", it->second);
    }
    placed.push_back(row);
    words[std::to_string(cell.tile16)] = cell_words;
  }
  if (!misfits.empty()) {
    formatter.AddRawJsonField("palette_misfits", misfits.dump());
    return absl::InvalidArgumentError(absl::StrFormat(
        "%d quadrants fit no single palette row (first: cell %d,%d quadrant "
        "%d, missing %s). Nothing was written.",
        misfits.size(), misfits[0]["cell"][0].get<int>(),
        misfits[0]["cell"][1].get<int>(), misfits[0]["quadrant"].get<int>(),
        misfits[0]["missing_from_closest_row"].dump()));
  }
  const int count = CharCount(pack);
  if (pack.base_char + count > char_limit) {
    return absl::ResourceExhaustedError(absl::StrFormat(
        "The pack would end at character %d, past --char-limit %d",
        pack.base_char + count, char_limit));
  }
  for (int slot : slots) {
    if (slot >= pack.base_char && slot < pack.base_char + count) {
      return absl::ResourceExhaustedError(absl::StrFormat(
          "The new characters would reach animation slot %d", slot));
    }
  }
  SortDisplayWords(meta);
  RETURN_IF_ERROR(ValidateMetadata(meta));
  if (ojson* area = AreaOf(pack)) {
    (*area)["transfers"][0]["byte_count"] =
        static_cast<int>(pack.resident.size());
  }

  // 4. Report and write.
  const bool resident_changed = pack.resident != pack.original_resident;
  const bool meta_changed = words != original_words;
  const bool manifest_changed = pack.manifest && resident_changed;
  const std::string resident_text(pack.resident.begin(), pack.resident.end());
  const std::string meta_text = meta_changed ? SerializePackJson(pack.metadata)
                                             : pack.metadata.original_text;
  const std::string manifest_text = !pack.manifest ? std::string()
                                    : manifest_changed
                                        ? SerializePackJson(*pack.manifest)
                                        : pack.manifest->original_text;
  const std::string mode = parser.HasFlag("dry-run")    ? "dry-run"
                           : parser.HasFlag("in-place") ? "in-place"
                                                        : "out";
  formatter.AddField("mode", mode);
  formatter.AddField("pack_root", pack.root.string());
  formatter.AddField("cell_count", static_cast<int>(cells.size()));
  formatter.AddField("characters_before", original_count);
  formatter.AddField("characters_added", count - original_count);
  formatter.AddField("characters_after", count);
  formatter.AddField("characters_left", char_limit - pack.base_char - count);
  formatter.AddField("quadrants_reused", reused);
  formatter.AddField("quadrants_all_backing", kept_backing);
  formatter.AddField("pixels_recolored", recolored);
  formatter.AddRawJsonField("cells", placed.dump());
  formatter.AddField("resident_sha256_after", Sha(resident_text));
  formatter.AddField("metadata_sha256_after", Sha(meta_text));
  if (mode == "dry-run") {
    formatter.AddField("written", false);
    return absl::OkStatus();
  }
  return WritePack(pack, mode, parser.GetString("out").value_or(""),
                   {resident_text, meta_text, manifest_text, resident_changed,
                    meta_changed, manifest_changed},
                   formatter);
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
