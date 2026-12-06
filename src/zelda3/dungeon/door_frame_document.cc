#include "zelda3/dungeon/door_frame_document.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"
#include "zelda3/dungeon/door_frame_word.h"

namespace yaze::zelda3 {
namespace fs = std::filesystem;
namespace {
using Json = nlohmann::json;

absl::StatusOr<std::string> Read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input)
    return absl::NotFoundError("Cannot open frame source " + path.string());
  std::string text{std::istreambuf_iterator<char>(input), {}};
  if (input.bad())
    return absl::DataLossError("Cannot read frame source " + path.string());
  return text;
}

bool HasNonNullField(const Json& object, const char* key) {
  return object.is_object() && object.contains(key) &&
         !object.at(key).is_null();
}

absl::StatusOr<uint16_t> ParseHexWordJson(const Json& value,
                                          std::string_view name) {
  if (value.is_number_integer()) {
    const auto number = value.get<int64_t>();
    if (number >= 0 && number <= 65535)
      return static_cast<uint16_t>(number);
  }
  if (value.is_string()) {
    const auto& str = value.get_ref<const std::string&>();
    std::string_view token = absl::StripAsciiWhitespace(str);
    if (token.starts_with("$"))
      token.remove_prefix(1);
    else if (token.starts_with("0x") || token.starts_with("0X"))
      token.remove_prefix(2);
    uint16_t result;
    const auto [end, ec] =
        std::from_chars(token.data(), token.data() + token.size(), result, 16);
    if (ec == std::errc() && end == token.data() + token.size())
      return result;
  }
  return absl::DataLossError(absl::StrFormat("Invalid tile word in %s", name));
}

struct FrameAssembly {
  fs::path path;
  std::string text;
  std::vector<size_t> digits;
  std::vector<uint16_t> words;
};

// Parse literal dw data beneath exactly one assembler label. Capture the
// digits in the original file so an edit preserves other labels and comments.
absl::StatusOr<FrameAssembly> LocateFrameAssembly(const fs::path& manifest,
                                                  const std::string& label,
                                                  size_t expected_count) {
  if (manifest.empty())
    return absl::FailedPreconditionError("Missing frame source path");
  std::optional<FrameAssembly> result;
  std::error_code ec;
  for (fs::directory_iterator it(manifest.parent_path(), ec), end;
       !ec && it != end; it.increment(ec)) {
    const auto& file = *it;
    if (file.path().extension() != ".asm" || file.is_symlink(ec) ||
        !file.is_regular_file(ec))
      continue;
    FrameAssembly frame;
    frame.path = file.path();
    ASSIGN_OR_RETURN(frame.text, Read(frame.path));
    bool inside = false, found = false;
    const auto declaration = label + ":";
    for (absl::string_view raw : absl::StrSplit(frame.text, '\n')) {
      auto line = absl::StripAsciiWhitespace(raw.substr(0, raw.find(';')));
      if (line.empty())
        continue;
      if (line == declaration) {
        if (found)
          return absl::DataLossError("Duplicate frame label " + label);
        inside = found = true;
        continue;
      }
      if (!inside)
        continue;
      if (!line.starts_with("dw ") && !line.starts_with("dw\t")) {
        inside = false;
        continue;
      }
      for (absl::string_view item : absl::StrSplit(line.substr(3), ',')) {
        const auto token = absl::StripAsciiWhitespace(item);
        uint16_t word;
        if (token.size() != 5 || token.front() != '$')
          return absl::DataLossError("Expected literal $hhhh words for " +
                                     label);
        const auto [last, error] =
            std::from_chars(token.data() + 1, token.data() + 5, word, 16);
        if (error != std::errc() || last != token.data() + 5)
          return absl::DataLossError("Invalid assembly tile word for " + label);
        frame.words.push_back(word);
        frame.digits.push_back(
            static_cast<size_t>(token.data() + 1 - frame.text.data()));
      }
    }
    if (!found)
      continue;
    if (frame.words.size() != expected_count)
      return absl::DataLossError(absl::StrFormat(
          "Frame %s has %zu words in %s; expected %zu", label,
          frame.words.size(), frame.path.string(), expected_count));
    if (result)
      return absl::DataLossError("Frame has multiple assembly owners: " +
                                 label);
    result = std::move(frame);
  }
  if (ec)
    return absl::DataLossError("Cannot inspect frame sources: " + ec.message());
  if (!result)
    return absl::FailedPreconditionError("Missing assembly owner for " + label);
  return std::move(*result);
}

// Some kit descriptors use a flat words array with dimensions. Others store
// rows directly. Both are row-major SNES tilemap words.
absl::StatusOr<std::vector<uint16_t>> ReadFrameWords(
    const nlohmann::json& words, size_t count, std::string_view name) {
  if (!words.is_array() || words.size() != count) {
    return absl::DataLossError(
        absl::StrFormat("Frame '%s' must have %zu words", name, count));
  }
  std::vector<uint16_t> result;
  result.reserve(count);
  for (const auto& item : words) {
    ASSIGN_OR_RETURN(const auto word, ParseHexWordJson(item, name));
    result.push_back(word);
  }
  return result;
}

absl::StatusOr<std::vector<uint16_t>> ReadNamedFrame(
    const nlohmann::json& document, const std::filesystem::path& source,
    const std::string& name, int width, int height) {
  if (!document.contains("stamps") || !document.at("stamps").contains(name)) {
    ASSIGN_OR_RETURN(auto frame,
                     LocateFrameAssembly(source, name, width * height));
    return std::move(frame.words);
  }
  const auto& stamp = document.at("stamps").at(name);
  if (stamp.is_object() && stamp.contains("width") &&
      stamp.contains("height") && stamp.at("width") == width &&
      stamp.at("height") == height && stamp.contains("words")) {
    return ReadFrameWords(stamp.at("words"), width * height, name);
  }
  if (stamp.is_array() && stamp.size() == height) {
    std::vector<uint16_t> result;
    for (const auto& row : stamp) {
      ASSIGN_OR_RETURN(auto words, ReadFrameWords(row, width, name));
      result.insert(result.end(), words.begin(), words.end());
    }
    return result;
  }
  return absl::DataLossError(absl::StrFormat(
      "Frame '%s' does not match its %dx%d footprint", name, width, height));
}

absl::StatusOr<std::vector<uint16_t>> ReadStairFrame(
    const nlohmann::json& document, const nlohmann::json& binding,
    const std::filesystem::path& source, const char* field) {
  if (HasNonNullField(document, field)) {
    const auto& value = document.at(field);
    if (value.is_array()) {
      return ReadFrameWords(value, DungeonWallKitMetadata::kStairPatternWords,
                            field);
    }
    if (value.is_object() && value.contains("stamp") &&
        value.at("stamp").is_string() && value.contains("size") &&
        value.at("size") == nlohmann::json::array({6, 4}) &&
        value.contains("origin") &&
        value.at("origin") == nlohmann::json::array({-1, 0})) {
      return ReadNamedFrame(document, source,
                            value.at("stamp").get<std::string>(), 6, 4);
    }
    if (value.is_object()) {
      return absl::DataLossError(
          absl::StrFormat("Invalid stair footprint for %s", field));
    }
  }
  if (!HasNonNullField(binding, field) || !binding.at(field).is_string() ||
      !document.contains("stamps")) {
    return std::vector<uint16_t>();
  }
  // The assembler adds its namespace to labels, while the stamp dictionary
  // uses local labels. Prefer the full name, then strip the namespace.
  const std::string symbol = binding.at(field).get<std::string>();
  const auto& stamps = document.at("stamps");
  if (stamps.contains(symbol)) {
    return ReadNamedFrame(document, source, symbol, 6, 4);
  }
  const size_t delimiter = symbol.find('_');
  return ReadNamedFrame(
      document, source,
      symbol.substr(delimiter == std::string::npos ? 0 : delimiter + 1), 6, 4);
}

}  // namespace

absl::StatusOr<DoorFramePatternSet> ReadProjectDoorFrameSet(
    const Json& binding, const Json& document, const fs::path& frame_source) {
  DoorFramePatternSet patterns;
  if (HasNonNullField(document, "door_patterns")) {
    for (const auto& [key, words] : document.at("door_patterns").items()) {
      ASSIGN_OR_RETURN(const auto offset,
                       ParseHexWordJson(key, "door_patterns"));
      ASSIGN_OR_RETURN(
          patterns.door_patterns[offset],
          ReadFrameWords(words, DungeonWallKitMetadata::kDoorPatternWords,
                         key));
    }
  }

  if (HasNonNullField(document, "native_patterns")) {
    const auto& lookup = document.at("native_patterns");
    if (!lookup.is_object()) {
      return absl::DataLossError("Expected a native door pattern lookup");
    }
    for (const auto& [key, ref] : lookup.items()) {
      if (!ref.is_string()) {
        return absl::DataLossError("Expected a native door stamp name");
      }
      const auto name = ref.get<std::string>();
      if (!document.contains("stamps") ||
          !document.at("stamps").contains(name)) {
        return absl::DataLossError(
            absl::StrFormat("Missing native door stamp '%s'", name));
      }
      const auto& stamp = document.at("stamps").at(name);
      const bool horizontal = (stamp.is_object() && stamp.contains("width") &&
                               stamp.at("width") == 6) ||
                              (stamp.is_array() && stamp.size() == 4);
      ASSIGN_OR_RETURN(const auto offset,
                       ParseHexWordJson(key, "native_patterns"));
      ASSIGN_OR_RETURN(patterns.door_patterns[offset],
                       ReadNamedFrame(document, frame_source, name,
                                      horizontal ? 6 : 4, horizontal ? 4 : 6));
    }
  }
  if (HasNonNullField(document, "south_fancy_exit")) {
    const auto& face = document.at("south_fancy_exit");
    if (!face.is_object() || !face.contains("stamp") ||
        !face["stamp"].is_string() || !face.contains("size") ||
        !face.contains("origin") || !document.contains("stamps") ||
        !document.at("stamps").is_object())
      return absl::DataLossError("Invalid south fancy exit stamp reference");
    const bool tall = face["size"] == nlohmann::json::array({10, 8});
    const int height = tall ? 8 : 6;
    if ((!tall && face["size"] != nlohmann::json::array({10, 6})) ||
        face["origin"] != nlohmann::json::array({-3, 4 - height})) {
      return absl::DataLossError(
          "South fancy exit dimensions and origin do not match");
    }
    ASSIGN_OR_RETURN(
        patterns.grand_exit_s,
        ReadNamedFrame(document, frame_source, face["stamp"].get<std::string>(),
                       10, height));
  } else if (HasNonNullField(document, "grand_exit_s") &&
             document.at("grand_exit_s").is_array()) {
    const auto& words = document.at("grand_exit_s");
    ASSIGN_OR_RETURN(
        patterns.grand_exit_s,
        ReadFrameWords(words, words.size() == 80 ? 80 : 60, "grand_exit_s"));
  }
  ASSIGN_OR_RETURN(
      patterns.stair_up_n,
      ReadStairFrame(document, binding, frame_source, "stair_up_n"));
  ASSIGN_OR_RETURN(
      patterns.stair_down_n,
      ReadStairFrame(document, binding, frame_source, "stair_down_n"));
  return patterns;
}

absl::StatusOr<DoorFrameDocument> DoorFrameDocument::Open(
    const fs::path& code, const std::string& kit, std::string_view role,
    std::optional<uint16_t> native_offset) {
  if (kit.empty() || fs::path(kit).filename() != kit)
    return absl::NotFoundError("No frame kit");
  DoorFrameDocument doc;
  try {
    const auto directory = code / "Dungeons/Data/kits";
    ASSIGN_OR_RETURN(auto description, Read(directory / (kit + ".kit.json")));
    const auto desc = Json::parse(description);
    if (!HasNonNullField(desc, "door_frames"))
      return absl::NotFoundError("Kit has no door frames");
    const auto& frames = desc.at("door_frames");
    fs::path relative;
    for (const char* key : {"file", "json", "patterns_json"}) {
      if (HasNonNullField(frames, key)) {
        relative = frames.at(key).get<std::string>();
        break;
      }
    }
    if (relative.empty())
      return absl::NotFoundError("Kit has no external frame source");
    if (relative.is_absolute() ||
        std::find(relative.begin(), relative.end(), "..") != relative.end())
      return absl::InvalidArgumentError("Frame source escapes the project");
    doc.json_path = fs::canonical(fs::is_regular_file(directory / relative)
                                      ? directory / relative
                                      : code / relative);
    auto within = doc.json_path.lexically_relative(fs::canonical(code));
    if (within.empty() || *within.begin() == "..")
      return absl::InvalidArgumentError("Frame source escapes the project");
    ASSIGN_OR_RETURN(doc.json_before, Read(doc.json_path));
    const auto json = Json::parse(doc.json_before);
    if (native_offset) {
      if (!json.contains("native_patterns"))
        return absl::NotFoundError("No native frame lookup");
      for (const auto& [key, value] : json.at("native_patterns").items()) {
        ASSIGN_OR_RETURN(auto offset, ParseHexWordJson(key, "native_patterns"));
        if (offset == *native_offset) {
          doc.label = value.get<std::string>();
          break;
        }
      }
      if (doc.label.empty())
        return absl::NotFoundError("No replacement for this door");
      for (const auto& [key, label] : json.at("native_patterns").items()) {
        if (label != doc.label)
          continue;
        ASSIGN_OR_RETURN(auto offset, ParseHexWordJson(key, "native_patterns"));
        doc.native_offsets.push_back(offset);
      }
      const auto& stamp = json.at("stamps").at(doc.label);
      const bool horizontal =
          stamp.is_array() ? stamp.size() == 4 : stamp.at("width") == 6;
      doc.grid.cols = horizontal ? 6 : 4;
      doc.grid.rows = horizontal ? 4 : 6;
    } else {
      const std::string field(role);
      if (field != "stair_up_n" && field != "stair_down_n" &&
          field != "grand_exit_s")
        return absl::InvalidArgumentError("Unknown frame role");
      if (!HasNonNullField(frames, field.c_str()) ||
          !frames.at(field).is_string())
        return absl::NotFoundError("No replacement for this frame");
      const auto symbol = frames.at(field).get<std::string>();
      const bool exit = field == "grand_exit_s";
      const auto descriptor = json.find(exit ? "south_fancy_exit" : field);
      doc.grid.cols = exit ? 10 : 6;
      doc.grid.rows = exit ? 6 : 4;
      if (descriptor != json.end() && descriptor->is_object()) {
        doc.label = descriptor->at("stamp").get<std::string>();
        if (symbol != doc.label && !symbol.ends_with("_" + doc.label))
          return absl::FailedPreconditionError(
              "Kit and frame file refer to different stamps");
        const auto& size = descriptor->at("size");
        if (exit && size == Json::array({10, 8}))
          doc.grid.rows = 8;
        const auto origin =
            exit ? Json::array({-3, 4 - doc.grid.rows}) : Json::array({-1, 0});
        if (size != Json::array({doc.grid.cols, doc.grid.rows}) ||
            descriptor->at("origin") != origin)
          return absl::DataLossError("Invalid footprint for " + doc.label);
      } else {
        // The assembler namespace prefix is absent from local source labels.
        doc.label = symbol;
        if (!json.at("stamps").contains(doc.label)) {
          const auto split = symbol.find('_');
          if (split != std::string::npos)
            doc.label = symbol.substr(split + 1);
        }
      }
    }
    doc.grid.label = doc.label;
    doc.grid.column_major = false;
    ASSIGN_OR_RETURN(auto assembly,
                     LocateFrameAssembly(doc.json_path, doc.label,
                                         doc.grid.cols * doc.grid.rows));
    doc.original = std::move(assembly.words);
    if (json.contains("stamps") && json.at("stamps").contains(doc.label)) {
      ASSIGN_OR_RETURN(auto words,
                       ReadNamedFrame(json, doc.json_path, doc.label,
                                      doc.grid.cols, doc.grid.rows));
      if (words != doc.original)
        return absl::FailedPreconditionError(
            "Assembly and project stamp differ for " + doc.label);
    }
    doc.asm_path = std::move(assembly.path);
    doc.asm_before = std::move(assembly.text);
    doc.asm_digits = std::move(assembly.digits);
    for (int y = 0; y < doc.grid.rows; ++y)
      for (int x = 0; x < doc.grid.cols; ++x)
        doc.grid.cells.push_back(
            {x, y, 0, doc.original[y * doc.grid.cols + x], false});
  } catch (const std::exception& e) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Cannot bind project frame: %s", e.what()));
  }
  return doc;
}

absl::StatusOr<std::vector<core::SourceArtifactUpdate>>
DoorFrameDocument::Changes() const {
  if (grid.cells.size() != original.size() ||
      asm_digits.size() != original.size())
    return absl::FailedPreconditionError("Frame size changed");
  auto json = nlohmann::ordered_json::parse(json_before);
  auto& stamps = json.at("stamps");
  auto stamp = stamps.find(label);
  // A legacy manifest may reference a frame held only in the assembler input.
  bool json_changed = false;
  auto assembled = asm_before;
  for (size_t i = 0; i < original.size(); ++i) {
    auto word = grid.cells[i].word;
    if (original[i] == word)
      continue;
    if (IsDoorFrameTerrainWord(original[i]) || IsDoorFrameTerrainWord(word))
      return absl::InvalidArgumentError("Room terrain cells are reserved");
    auto digits = absl::StrFormat("%04X", word);
    if (stamp != stamps.end()) {
      auto& value = stamp->is_array()
                        ? stamp->at(i / grid.cols).at(i % grid.cols)
                        : stamp->at("words").at(i);
      if (value.is_number_integer())
        value = word;
      else {
        const auto old = value.get<std::string>();
        const size_t prefix = old.starts_with("$") ? 1
                              : (old.starts_with("0x") || old.starts_with("0X"))
                                  ? 2
                                  : 0;
        value = old.substr(0, prefix) + digits;
      }
      json_changed = true;
    }
    assembled.replace(asm_digits[i], 4, digits);
  }
  return std::vector<core::SourceArtifactUpdate>{
      {json_path, json_before,
       json_changed ? json.dump(1) + "\n" : json_before},
      {asm_path, asm_before, assembled}};
}

absl::Status PublishFrameChanges(
    std::vector<core::SourceArtifactUpdate> changes) {
  if (changes.empty() || !changes.front().before)
    return absl::InvalidArgumentError("No captured pattern source");
  std::vector<fs::path> paths;
  for (const auto& change : changes)
    paths.push_back(change.target);
  auto lock = core::AcquireSourceArtifactPublicationLock(
      paths, {"room pattern", "pattern source"});
  if (!lock.ok())
    return lock.status();
  auto identity = core::ComputeSourceArtifactSha256(*changes.front().before);
  return core::PublishSourceArtifacts(**lock, std::move(changes), identity);
}
}  // namespace yaze::zelda3
