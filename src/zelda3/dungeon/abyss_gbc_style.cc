#include "zelda3/dungeon/abyss_gbc_style.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <span>
#include <sstream>
#include <system_error>
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gfx/util/compression.h"
#include "nlohmann/json.hpp"

namespace yaze::zelda3::abyss_gbc {
namespace {

using json = nlohmann::json;

absl::StatusOr<std::string> ReadText(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot read %s", path.string()));
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

absl::StatusOr<int> HexValue(std::string_view text) {
  if (text.empty()) {
    return absl::InvalidArgumentError("Empty room id");
  }
  int value = 0;
  for (char c : text) {
    const int digit = std::isdigit(static_cast<unsigned char>(c))
                          ? c - '0'
                          : (std::isxdigit(static_cast<unsigned char>(c))
                                 ? std::tolower(c) - 'a' + 10
                                 : -1);
    if (digit < 0 || value > 0xFFFF) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid hex value '%s'", text));
    }
    value = value * 16 + digit;
  }
  return value;
}

// styles.json room entries are strings ("0x01F") or plain integers.
absl::StatusOr<int> RoomFromJson(const json& value) {
  if (value.is_number_integer()) {
    return value.get<int>();
  }
  if (value.is_string()) {
    return ParseRoomId(value.get<std::string>());
  }
  return absl::InvalidArgumentError("Room ids must be strings or integers");
}

absl::StatusOr<std::vector<int>> RoomList(const json& style, const char* key) {
  std::vector<int> rooms;
  const auto it = style.find(key);
  if (it == style.end()) {
    return rooms;
  }
  if (!it->is_array()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("'%s' must be an array", key));
  }
  for (const auto& entry : *it) {
    auto room = RoomFromJson(entry);
    if (!room.ok()) {
      return room.status();
    }
    rooms.push_back(*room);
  }
  return rooms;
}

std::string FormatRoomArray(const std::vector<int>& rooms) {
  std::vector<std::string> parts;
  parts.reserve(rooms.size());
  for (int room : rooms) {
    parts.push_back(absl::StrFormat("\"%s\"", FormatRoomId(room)));
  }
  return absl::StrCat("[", absl::StrJoin(parts, ", "), "]");
}

// ---------------------------------------------------------------------------
// A minimal JSON scanner that reports byte offsets, so a room edit can replace
// one array in place and leave the rest of a hand-maintained file untouched.
// The text has already been validated by nlohmann::json before it runs.

size_t SkipWs(std::string_view text, size_t pos) {
  while (pos < text.size() &&
         std::isspace(static_cast<unsigned char>(text[pos]))) {
    ++pos;
  }
  return pos;
}

// `pos` is at the opening quote; returns the offset after the closing quote.
absl::StatusOr<size_t> SkipString(std::string_view text, size_t pos) {
  if (pos >= text.size() || text[pos] != '"') {
    return absl::InvalidArgumentError("Expected a JSON string");
  }
  for (++pos; pos < text.size(); ++pos) {
    if (text[pos] == '\\') {
      ++pos;
    } else if (text[pos] == '"') {
      return pos + 1;
    }
  }
  return absl::InvalidArgumentError("Unterminated JSON string");
}

absl::StatusOr<size_t> SkipValue(std::string_view text, size_t pos) {
  if (pos >= text.size()) {
    return absl::InvalidArgumentError("Expected a JSON value");
  }
  if (text[pos] == '"') {
    return SkipString(text, pos);
  }
  if (text[pos] == '{' || text[pos] == '[') {
    int depth = 0;
    while (pos < text.size()) {
      const char c = text[pos];
      if (c == '"') {
        auto next = SkipString(text, pos);
        if (!next.ok()) {
          return next.status();
        }
        pos = *next;
        continue;
      }
      if (c == '{' || c == '[') {
        ++depth;
      } else if (c == '}' || c == ']') {
        if (--depth == 0) {
          return pos + 1;
        }
      }
      ++pos;
    }
    return absl::InvalidArgumentError("Unterminated JSON container");
  }
  while (pos < text.size() && text[pos] != ',' && text[pos] != '}' &&
         text[pos] != ']' &&
         !std::isspace(static_cast<unsigned char>(text[pos]))) {
    ++pos;
  }
  return pos;
}

struct Member {
  std::string key;
  size_t key_begin = 0;  // Offset of the key's opening quote.
  size_t value_begin = 0;
  size_t value_end = 0;
};

absl::StatusOr<std::vector<Member>> ObjectMembers(std::string_view text,
                                                  size_t pos) {
  if (pos >= text.size() || text[pos] != '{') {
    return absl::InvalidArgumentError("Expected a JSON object");
  }
  std::vector<Member> members;
  pos = SkipWs(text, pos + 1);
  if (pos < text.size() && text[pos] == '}') {
    return members;
  }
  while (pos < text.size()) {
    Member member;
    member.key_begin = pos;
    auto key_end = SkipString(text, pos);
    if (!key_end.ok()) {
      return key_end.status();
    }
    member.key = std::string(text.substr(pos + 1, *key_end - pos - 2));
    pos = SkipWs(text, *key_end);
    if (pos >= text.size() || text[pos] != ':') {
      return absl::InvalidArgumentError("Expected ':' in JSON object");
    }
    member.value_begin = SkipWs(text, pos + 1);
    auto value_end = SkipValue(text, member.value_begin);
    if (!value_end.ok()) {
      return value_end.status();
    }
    member.value_end = *value_end;
    members.push_back(std::move(member));
    pos = SkipWs(text, *value_end);
    if (pos < text.size() && text[pos] == ',') {
      pos = SkipWs(text, pos + 1);
      continue;
    }
    if (pos < text.size() && text[pos] == '}') {
      return members;
    }
    return absl::InvalidArgumentError("Expected ',' or '}' in JSON object");
  }
  return absl::InvalidArgumentError("Unterminated JSON object");
}

// Offsets of each element's first byte in the array that starts at `pos`.
absl::StatusOr<std::vector<size_t>> ArrayElements(std::string_view text,
                                                  size_t pos) {
  if (pos >= text.size() || text[pos] != '[') {
    return absl::InvalidArgumentError("Expected a JSON array");
  }
  std::vector<size_t> elements;
  pos = SkipWs(text, pos + 1);
  if (pos < text.size() && text[pos] == ']') {
    return elements;
  }
  while (pos < text.size()) {
    elements.push_back(pos);
    auto end = SkipValue(text, pos);
    if (!end.ok()) {
      return end.status();
    }
    pos = SkipWs(text, *end);
    if (pos < text.size() && text[pos] == ',') {
      pos = SkipWs(text, pos + 1);
      continue;
    }
    if (pos < text.size() && text[pos] == ']') {
      return elements;
    }
    return absl::InvalidArgumentError("Expected ',' or ']' in JSON array");
  }
  return absl::InvalidArgumentError("Unterminated JSON array");
}

const Member* FindMember(const std::vector<Member>& members,
                         std::string_view key) {
  for (const auto& member : members) {
    if (member.key == key) {
      return &member;
    }
  }
  return nullptr;
}

struct TextEdit {
  size_t begin = 0;
  size_t end = 0;  // begin == end inserts.
  std::string replacement;
};

}  // namespace

std::string FormatRoomId(int room_id) {
  return absl::StrFormat("0x%03X", room_id);
}

absl::StatusOr<int> ParseRoomId(std::string_view text) {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text[0]))) {
    text.remove_prefix(1);
  }
  while (!text.empty() &&
         std::isspace(static_cast<unsigned char>(text.back()))) {
    text.remove_suffix(1);
  }
  if (!text.empty() && text[0] == '#') {
    text.remove_prefix(1);
    if (text.empty() || !std::all_of(text.begin(), text.end(), [](char c) {
          return std::isdigit(static_cast<unsigned char>(c)) != 0;
        })) {
      return absl::InvalidArgumentError("Invalid decimal room id");
    }
    return std::stoi(std::string(text));
  }
  if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
    text.remove_prefix(2);
  } else if (!text.empty() && text[0] == '$') {
    text.remove_prefix(1);
  }
  return HexValue(text);
}

absl::StatusOr<StyleConfig> StyleConfig::Parse(std::string_view text) {
  json root = json::parse(text.begin(), text.end(), nullptr,
                          /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object()) {
    return absl::InvalidArgumentError("styles.json is not a JSON object");
  }
  if (root.value("schema_version", 0) != 1) {
    return absl::InvalidArgumentError(
        "styles.json: unsupported schema_version (expected 1)");
  }
  const auto styles_it = root.find("styles");
  if (styles_it == root.end() || !styles_it->is_array() || styles_it->empty()) {
    return absl::InvalidArgumentError(
        "styles.json: 'styles' must be a non-empty list");
  }

  StyleConfig config;
  std::map<int, std::string> seen_rooms;
  for (const auto& entry : *styles_it) {
    if (!entry.is_object() || !entry.contains("name") ||
        !entry["name"].is_string()) {
      return absl::InvalidArgumentError("styles.json: style without a name");
    }
    Style style;
    style.name = entry["name"].get<std::string>();
    style.style_id = static_cast<int>(config.styles_.size()) + 1;
    if (config.FindStyle(style.name) != nullptr) {
      return absl::InvalidArgumentError(
          absl::StrFormat("styles.json: duplicate style '%s'", style.name));
    }
    auto rooms = RoomList(entry, "rooms");
    auto more_rooms = RoomList(entry, "more_rooms");
    if (!rooms.ok() || !more_rooms.ok()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "styles.json: style '%s': %s", style.name,
          (!rooms.ok() ? rooms.status() : more_rooms.status()).message()));
    }
    style.rooms = *std::move(rooms);
    style.more_rooms = *std::move(more_rooms);
    if (style.rooms.empty()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "styles.json: style '%s' needs at least one room in 'rooms'",
          style.name));
    }
    for (const auto* list : {&style.rooms, &style.more_rooms}) {
      for (int room : *list) {
        if (room < 0 || room >= kRoomCount) {
          return absl::InvalidArgumentError(
              absl::StrFormat("styles.json: style '%s' room %s is out of range",
                              style.name, FormatRoomId(room)));
        }
        const auto [it, inserted] = seen_rooms.emplace(room, style.name);
        if (!inserted) {
          return absl::InvalidArgumentError(
              absl::StrFormat("styles.json: room %s is in both '%s' and '%s'",
                              FormatRoomId(room), it->second, style.name));
        }
      }
    }
    config.styles_.push_back(std::move(style));
  }
  return config;
}

absl::StatusOr<StyleConfig> StyleConfig::LoadFile(
    const std::filesystem::path& path) {
  auto text = ReadText(path);
  if (!text.ok()) {
    return text.status();
  }
  return Parse(*text);
}

const Style* StyleConfig::FindStyle(std::string_view name) const {
  for (const auto& style : styles_) {
    if (style.name == name) {
      return &style;
    }
  }
  return nullptr;
}

RoomAssignment StyleConfig::StyleForRoom(int room_id) const {
  for (const auto& style : styles_) {
    if (std::find(style.rooms.begin(), style.rooms.end(), room_id) !=
        style.rooms.end()) {
      return {&style, true};
    }
    if (std::find(style.more_rooms.begin(), style.more_rooms.end(), room_id) !=
        style.more_rooms.end()) {
      return {&style, false};
    }
  }
  return {};
}

absl::StatusOr<std::string> SetRoomStyleInText(std::string_view text,
                                               int room_id,
                                               std::string_view style_name,
                                               bool voter, bool* changed) {
  if (changed != nullptr) {
    *changed = false;
  }
  if (room_id < 0 || room_id >= kRoomCount) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Room %s is out of range 0x000..%s",
                        FormatRoomId(room_id), FormatRoomId(kRoomCount - 1)));
  }
  auto config = StyleConfig::Parse(text);
  if (!config.ok()) {
    return config.status();
  }
  if (!style_name.empty() && config->FindStyle(style_name) == nullptr) {
    std::vector<std::string> names;
    for (const auto& style : config->styles()) {
      names.push_back(style.name);
    }
    return absl::NotFoundError(
        absl::StrFormat("Unknown Abyss GBC style '%s' (styles: %s)", style_name,
                        absl::StrJoin(names, ", ")));
  }

  // New membership for every style, in file order.
  struct NewLists {
    std::vector<int> rooms;
    std::vector<int> more_rooms;
    bool rooms_changed = false;
    bool more_rooms_changed = false;
  };
  std::vector<NewLists> lists;
  for (const auto& style : config->styles()) {
    NewLists next{style.rooms, style.more_rooms};
    auto drop = [room_id](std::vector<int>& list) {
      const auto it = std::find(list.begin(), list.end(), room_id);
      if (it == list.end()) {
        return false;
      }
      list.erase(it);
      return true;
    };
    const bool target = style.name == style_name;
    const bool keep_voter = target && voter;
    const bool keep_more = target && !voter;
    const bool in_rooms = std::find(style.rooms.begin(), style.rooms.end(),
                                    room_id) != style.rooms.end();
    const bool in_more =
        std::find(style.more_rooms.begin(), style.more_rooms.end(), room_id) !=
        style.more_rooms.end();
    if (in_rooms && !keep_voter) {
      next.rooms_changed = drop(next.rooms);
    }
    if (in_more && !keep_more) {
      next.more_rooms_changed = drop(next.more_rooms);
    }
    if (keep_voter && !in_rooms) {
      next.rooms.push_back(room_id);
      next.rooms_changed = true;
    }
    if (keep_more && !in_more) {
      next.more_rooms.push_back(room_id);
      next.more_rooms_changed = true;
    }
    if (next.rooms.empty()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room %s is the last voter room of style '%s'; add another room to "
          "its 'rooms' list first",
          FormatRoomId(room_id), style.name));
    }
    lists.push_back(std::move(next));
  }
  const bool any_change =
      std::any_of(lists.begin(), lists.end(), [](const NewLists& l) {
        return l.rooms_changed || l.more_rooms_changed;
      });
  if (!any_change) {
    return std::string(text);
  }

  // Locate each style's arrays in the original text.
  const size_t root_pos = SkipWs(text, 0);
  auto root = ObjectMembers(text, root_pos);
  if (!root.ok()) {
    return root.status();
  }
  const Member* styles_member = FindMember(*root, "styles");
  if (styles_member == nullptr) {
    return absl::InternalError("styles.json: 'styles' not found");
  }
  auto elements = ArrayElements(text, styles_member->value_begin);
  if (!elements.ok()) {
    return elements.status();
  }
  if (elements->size() != lists.size()) {
    return absl::InternalError("styles.json: style count mismatch");
  }

  std::vector<TextEdit> edits;
  for (size_t i = 0; i < lists.size(); ++i) {
    const NewLists& next = lists[i];
    if (!next.rooms_changed && !next.more_rooms_changed) {
      continue;
    }
    auto members = ObjectMembers(text, (*elements)[i]);
    if (!members.ok()) {
      return members.status();
    }
    const Member* rooms = FindMember(*members, "rooms");
    const Member* more = FindMember(*members, "more_rooms");
    if (rooms == nullptr) {
      return absl::InternalError("styles.json: style without 'rooms'");
    }
    if (next.rooms_changed) {
      edits.push_back(
          {rooms->value_begin, rooms->value_end, FormatRoomArray(next.rooms)});
    }
    if (next.more_rooms_changed) {
      if (more != nullptr) {
        edits.push_back({more->value_begin, more->value_end,
                         FormatRoomArray(next.more_rooms)});
      } else {
        // Insert after "rooms", indented like it.
        const size_t line_start = text.rfind('\n', rooms->key_begin);
        const size_t indent_begin =
            line_start == std::string_view::npos ? 0 : line_start + 1;
        const std::string indent(
            text.substr(indent_begin, rooms->key_begin - indent_begin));
        edits.push_back({rooms->value_end, rooms->value_end,
                         absl::StrCat(",\n", indent, "\"more_rooms\": ",
                                      FormatRoomArray(next.more_rooms))});
      }
    }
  }

  std::sort(
      edits.begin(), edits.end(),
      [](const TextEdit& a, const TextEdit& b) { return a.begin > b.begin; });
  std::string out(text);
  for (const auto& edit : edits) {
    out.replace(edit.begin, edit.end - edit.begin, edit.replacement);
  }

  // The result must parse and say what was asked.
  auto check = StyleConfig::Parse(out);
  if (!check.ok()) {
    return absl::InternalError(
        absl::StrFormat("styles.json edit produced invalid data: %s",
                        check.status().message()));
  }
  const RoomAssignment assigned = check->StyleForRoom(room_id);
  const bool ok_assignment =
      style_name.empty()
          ? assigned.style == nullptr
          : (assigned.style != nullptr && assigned.style->name == style_name &&
             assigned.voter == voter);
  if (!ok_assignment) {
    return absl::InternalError("styles.json edit did not apply");
  }
  if (changed != nullptr) {
    *changed = true;
  }
  return out;
}

absl::StatusOr<bool> SetRoomStyleInFile(const std::filesystem::path& path,
                                        int room_id,
                                        std::string_view style_name,
                                        bool voter) {
  auto text = ReadText(path);
  if (!text.ok()) {
    return text.status();
  }
  bool changed = false;
  auto updated =
      SetRoomStyleInText(*text, room_id, style_name, voter, &changed);
  if (!updated.ok()) {
    return updated.status();
  }
  if (!changed) {
    return false;
  }
  std::filesystem::path temp = path;
  temp += ".yaze-tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot write %s", temp.string()));
    }
    out << *updated;
    out.flush();
    if (!out) {
      std::error_code ignored;
      std::filesystem::remove(temp, ignored);
      return absl::DataLossError(
          absl::StrFormat("Short write to %s", temp.string()));
    }
  }
  std::error_code ec;
  std::filesystem::rename(temp, path, ec);
  if (ec) {
    std::error_code ignored;
    std::filesystem::remove(temp, ignored);
    return absl::InternalError(
        absl::StrFormat("Cannot replace %s: %s", path.string(), ec.message()));
  }
  return true;
}

absl::StatusOr<Coverage> Coverage::Parse(std::string_view text) {
  json root = json::parse(text.begin(), text.end(), nullptr,
                          /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object()) {
    return absl::InvalidArgumentError("coverage.json is not a JSON object");
  }
  const auto styles_it = root.find("styles");
  if (styles_it == root.end() || !styles_it->is_object()) {
    return absl::InvalidArgumentError("coverage.json: missing 'styles'");
  }
  Coverage coverage;
  for (const auto& [name, entry] : styles_it->items()) {
    if (!entry.is_object()) {
      continue;
    }
    CoverageStyle style;
    style.name = name;
    if (const auto it = entry.find("rooms");
        it != entry.end() && it->is_array()) {
      for (const auto& room : *it) {
        if (!room.is_string()) {
          continue;
        }
        auto value = HexValue(room.get<std::string>());
        if (value.ok()) {
          style.rooms.push_back(*value);
        }
      }
    }
    if (const auto it = entry.find("palette_words");
        it != entry.end() && it->is_array()) {
      for (const auto& word : *it) {
        auto value = word.is_string() ? HexValue(word.get<std::string>())
                                      : absl::StatusOr<int>(-1);
        if (!value.ok() || *value < 0 || *value > 0x7FFF) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "coverage.json: style '%s' has an invalid palette word", name));
        }
        style.palette_words.push_back(static_cast<uint16_t>(*value));
      }
    }
    if (const auto it = entry.find("sheets");
        it != entry.end() && it->is_object()) {
      for (const auto& [sheet_key, sheet] : it->items()) {
        auto sheet_id = HexValue(sheet_key);
        if (!sheet_id.ok() || !sheet.is_object()) {
          continue;
        }
        CoverageSheet out;
        out.sheet_id = *sheet_id;
        out.slot = sheet.value("slot", 0);
        out.remapped = sheet.value("remapped", false);
        out.stream = sheet.value("stream", std::string());
        style.sheets.push_back(std::move(out));
      }
    }
    coverage.styles_.emplace(name, std::move(style));
  }
  return coverage;
}

absl::StatusOr<Coverage> Coverage::LoadFile(const std::filesystem::path& path) {
  auto text = ReadText(path);
  if (!text.ok()) {
    return text.status();
  }
  return Parse(*text);
}

const CoverageStyle* Coverage::FindStyle(std::string_view name) const {
  const auto it = styles_.find(name);
  return it == styles_.end() ? nullptr : &it->second;
}

std::vector<std::string> CoverageDrift(const StyleConfig& config,
                                       const Coverage& coverage) {
  std::map<int, std::string> wanted;
  for (const auto& style : config.styles()) {
    for (const auto* list : {&style.rooms, &style.more_rooms}) {
      for (int room : *list) {
        wanted[room] = style.name;
      }
    }
  }
  std::map<int, std::string> built;
  for (const auto& [name, style] : coverage.styles()) {
    for (int room : style.rooms) {
      built[room] = name;
    }
  }
  std::vector<std::string> drift;
  for (int room = 0; room < kRoomCount; ++room) {
    const auto w = wanted.find(room);
    const auto b = built.find(room);
    const std::string want = w == wanted.end() ? "none" : w->second;
    const std::string have = b == built.end() ? "none" : b->second;
    if (want != have) {
      drift.push_back(absl::StrFormat("%s: styles.json=%s, coverage.json=%s",
                                      FormatRoomId(room), want, have));
    }
  }
  return drift;
}

absl::StatusOr<StyleView> BuildStyleView(const std::filesystem::path& data_dir,
                                         const CoverageStyle& style) {
  if (style.palette_words.size() != kPaletteWordCount) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "coverage.json: style '%s' has %d palette words (expected %d)",
        style.name, style.palette_words.size(), kPaletteWordCount));
  }
  StyleView view;
  view.style_name = style.name;
  view.palette = gfx::SnesPalette(style.palette_words);
  for (const auto& sheet : style.sheets) {
    if (!sheet.remapped || sheet.stream.empty()) {
      continue;
    }
    const auto path = data_dir / (sheet.stream + ".lz2");
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      return absl::NotFoundError(
          absl::StrFormat("Missing generated sheet %s", path.string()));
    }
    const std::vector<uint8_t> packed((std::istreambuf_iterator<char>(in)),
                                      std::istreambuf_iterator<char>());
    auto decoded = gfx::lc_lz2::DecompressExact(packed.data(), packed.size(), 0,
                                                kSheet8bppBytes,
                                                /*big_endian_copy=*/false);
    if (!decoded.ok()) {
      return absl::DataLossError(
          absl::StrFormat("%s: %s", path.string(), decoded.status().message()));
    }
    if (decoded->data.size() < kSheet3bppBytes) {
      return absl::DataLossError(
          absl::StrFormat("%s decodes to %d bytes (expected %d)", path.string(),
                          decoded->data.size(), kSheet3bppBytes));
    }
    auto pixels = gfx::SnesTo8bppSheet(
        std::span<const uint8_t>(decoded->data.data(), kSheet3bppBytes), 3);
    pixels.resize(kSheet8bppBytes, 0);
    view.sheet_overrides[static_cast<uint16_t>(sheet.sheet_id)] =
        std::move(pixels);
  }
  return view;
}

}  // namespace yaze::zelda3::abyss_gbc
