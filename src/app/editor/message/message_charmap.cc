#include "app/editor/message/message_charmap.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <system_error>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {

namespace {

std::optional<int> ParseCharmapByte(const nlohmann::json& value) {
  if (value.is_number_integer()) {
    const int v = value.get<int>();
    return (v >= 0 && v <= 0xFF) ? std::optional<int>(v) : std::nullopt;
  }
  if (value.is_string()) {
    // Keep the JSON string alive. A view into get<string>()'s temporary is
    // already gone by the next line under MSVC.
    const std::string owned = value.get<std::string>();
    std::string_view text = absl::StripAsciiWhitespace(owned);
    int base = 16;
    if (text.size() >= 2 && text[0] == '0' &&
        (text[1] == 'x' || text[1] == 'X')) {
      text.remove_prefix(2);
    } else if (!text.empty() && text[0] == '$') {
      text.remove_prefix(1);
    } else {
      base = 0;
    }
    if (text.empty()) {
      return std::nullopt;
    }
    const std::string digits(text);
    char* end = nullptr;
    const long parsed = std::strtol(digits.c_str(), &end, base);
    if (end == nullptr || *end != '\0' || parsed < 0 || parsed > 0xFF) {
      return std::nullopt;
    }
    return static_cast<int>(parsed);
  }
  return std::nullopt;
}

std::string JsonString(const nlohmann::json& obj, const char* key) {
  const auto it = obj.find(key);
  return (it != obj.end() && it->is_string()) ? it->get<std::string>()
                                              : std::string();
}

using GlyphGrid = std::array<std::array<uint8_t, 8>, 16>;

GlyphGrid ReadGlyphGrid(std::span<const uint8_t> raw, uint8_t slot) {
  GlyphGrid grid{};
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 8; ++x) {
      grid[y][x] = GetGlyphPixel(raw, slot, x, y);
    }
  }
  return grid;
}

void WriteGlyphGrid(std::span<uint8_t> raw, uint8_t slot,
                    const GlyphGrid& grid) {
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 8; ++x) {
      SetGlyphPixel(raw, slot, x, y, grid[y][x]);
    }
  }
}

void StampDiacriticPixel(GlyphGrid& grid, int x, int y) {
  if (x < 0 || x >= 8 || y < 0 || y >= 16) {
    return;
  }
  grid[y][x] = 2;
  // Add crisp 1px drop shadow/outline (color 1) on empty neighbors matching
  // ALTTP's dialogue font aesthetic.
  constexpr std::array<std::pair<int, int>, 4> kShadowOffsets = {
      {{1, 0}, {0, 1}, {1, 1}, {-1, 0}}};
  for (const auto& [dx, dy] : kShadowOffsets) {
    const int nx = x + dx;
    const int ny = y + dy;
    if (nx >= 0 && nx < 8 && ny >= 0 && ny < 16 && grid[ny][nx] == 0) {
      grid[ny][nx] = 1;
    }
  }
}

}  // namespace

void MessageCharmap::Clear() {
  locale.clear();
  name.clear();
  notes.clear();
  entries_.clear();
  byte_to_index_.clear();
  char_to_byte_.clear();
}

void MessageCharmap::RebuildIndices() {
  byte_to_index_.clear();
  char_to_byte_.clear();
  for (size_t i = 0; i < entries_.size(); ++i) {
    byte_to_index_[entries_[i].byte] = i;
    if (!entries_[i].character.empty()) {
      char_to_byte_[entries_[i].character] = entries_[i].byte;
    }
  }
}

void MessageCharmap::SetEntry(const CharmapEntry& entry) {
  if (!IsValidDialogueGlyphSlot(entry.byte)) {
    return;
  }
  if (auto it = byte_to_index_.find(entry.byte); it != byte_to_index_.end()) {
    entries_[it->second] = entry;
  } else {
    entries_.push_back(entry);
  }
  std::sort(entries_.begin(), entries_.end(),
            [](const CharmapEntry& a, const CharmapEntry& b) {
              return a.byte < b.byte;
            });
  RebuildIndices();
}

void MessageCharmap::RemoveByte(uint8_t byte) {
  auto it =
      std::remove_if(entries_.begin(), entries_.end(),
                     [byte](const CharmapEntry& e) { return e.byte == byte; });
  if (it != entries_.end()) {
    entries_.erase(it, entries_.end());
    RebuildIndices();
  }
}

std::optional<uint8_t> MessageCharmap::EncodeChar(
    std::string_view utf8_char) const {
  if (utf8_char.empty()) {
    return std::nullopt;
  }
  const auto it = char_to_byte_.find(std::string(utf8_char));
  if (it == char_to_byte_.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<std::string_view> MessageCharmap::DecodeByte(uint8_t byte) const {
  const auto it = byte_to_index_.find(byte);
  if (it == byte_to_index_.end()) {
    return std::nullopt;
  }
  const auto& text = entries_[it->second].character;
  if (text.empty()) {
    return std::nullopt;
  }
  return std::string_view(text);
}

std::optional<uint8_t> MessageCharmap::WidthOverrideFor(uint8_t byte) const {
  const auto it = byte_to_index_.find(byte);
  if (it == byte_to_index_.end()) {
    return std::nullopt;
  }
  const int w = entries_[it->second].width;
  if (w <= 0 || w > 8) {
    return std::nullopt;
  }
  return static_cast<uint8_t>(w);
}

const CharmapEntry* MessageCharmap::EntryForByte(uint8_t byte) const {
  const auto it = byte_to_index_.find(byte);
  if (it == byte_to_index_.end()) {
    return nullptr;
  }
  return &entries_[it->second];
}

absl::StatusOr<MessageCharmap> MessageCharmap::ParseJson(
    std::string_view json_text) {
  const nlohmann::json root =
      nlohmann::json::parse(json_text.begin(), json_text.end(), nullptr,
                            /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object()) {
    return absl::InvalidArgumentError("Charmap JSON is not an object");
  }
  const std::string format = JsonString(root, "format");
  if (!format.empty() && format != kMessageCharmapFormat) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unsupported charmap format \"%s\" (expected \"%s\")",
                        format, kMessageCharmapFormat));
  }
  if (root.contains("version") && root["version"].is_number_integer() &&
      root["version"].get<int>() != kMessageCharmapVersion) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Unsupported charmap version %d", root["version"].get<int>()));
  }

  MessageCharmap map;
  map.locale = JsonString(root, "locale");
  map.name = JsonString(root, "name");
  map.notes = JsonString(root, "notes");

  if (!root.contains("entries") || !root["entries"].is_array()) {
    return absl::InvalidArgumentError("Charmap JSON missing entries array");
  }
  for (const auto& item : root["entries"]) {
    if (!item.is_object() || !item.contains("byte")) {
      return absl::InvalidArgumentError(
          "Charmap entry must be an object with a byte field");
    }
    const auto byte_val = ParseCharmapByte(item["byte"]);
    if (!byte_val.has_value() || !IsValidDialogueGlyphSlot(*byte_val)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Charmap byte must be inside 0x00..0x66: %s", item.dump()));
    }
    CharmapEntry entry;
    entry.byte = static_cast<uint8_t>(*byte_val);
    entry.character = JsonString(item, "char");
    if (entry.character.empty()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Charmap entry 0x%02X missing char", entry.byte));
    }
    if (item.contains("base_byte") && !item["base_byte"].is_null()) {
      const auto base = ParseCharmapByte(item["base_byte"]);
      if (base.has_value() && IsValidDialogueGlyphSlot(*base)) {
        entry.base_byte = *base;
      }
    }
    entry.accent = JsonString(item, "accent");
    if (item.contains("width") && item["width"].is_number_integer()) {
      entry.width = std::clamp(item["width"].get<int>(), 0, 8);
    }
    map.entries_.push_back(std::move(entry));
  }
  map.RebuildIndices();
  return map;
}

std::string MessageCharmap::SerializeJson() const {
  nlohmann::ordered_json root;
  root["format"] = kMessageCharmapFormat;
  root["version"] = kMessageCharmapVersion;
  if (!locale.empty()) {
    root["locale"] = locale;
  }
  if (!name.empty()) {
    root["name"] = name;
  }
  if (!notes.empty()) {
    root["notes"] = notes;
  }
  nlohmann::ordered_json entries_json = nlohmann::ordered_json::array();
  for (const auto& entry : entries_) {
    nlohmann::ordered_json item;
    item["byte"] = absl::StrFormat("0x%02X", entry.byte);
    item["char"] = entry.character;
    if (entry.base_byte >= 0 && entry.base_byte < kDialogueGlyphSlotCount) {
      item["base_byte"] = absl::StrFormat("0x%02X", entry.base_byte);
    }
    if (!entry.accent.empty()) {
      item["accent"] = entry.accent;
    }
    if (entry.width > 0) {
      item["width"] = entry.width;
    }
    entries_json.push_back(std::move(item));
  }
  root["entries"] = std::move(entries_json);
  return root.dump(2) + "\n";
}

absl::StatusOr<MessageCharmap> MessageCharmap::LoadFromFile(
    const std::filesystem::path& path) {
  std::error_code error;
  if (path.empty() || !std::filesystem::is_regular_file(path, error)) {
    return absl::NotFoundError(
        absl::StrFormat("Charmap file not found: %s", path.string()));
  }
  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Cannot open charmap file: %s", path.string()));
  }
  const std::string text((std::istreambuf_iterator<char>(input)),
                         std::istreambuf_iterator<char>());
  return ParseJson(text);
}

absl::Status MessageCharmap::SaveToFile(
    const std::filesystem::path& path) const {
  if (path.empty()) {
    return absl::InvalidArgumentError("Charmap save path is empty");
  }
  std::error_code error;
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), error);
  }
  std::filesystem::path temp = path;
  temp += ".tmp";
  {
    std::ofstream output(temp, std::ios::binary | std::ios::trunc);
    if (!output.is_open()) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot write %s", temp.string()));
    }
    output << SerializeJson();
    output.flush();
    if (!output.good()) {
      output.close();
      std::filesystem::remove(temp, error);
      return absl::DataLossError(
          absl::StrFormat("Failed writing %s", temp.string()));
    }
  }
  std::filesystem::rename(temp, path, error);
  if (error) {
    std::error_code ignored;
    std::filesystem::remove(temp, ignored);
    return absl::PermissionDeniedError(absl::StrFormat(
        "Cannot replace %s: %s", path.string(), error.message()));
  }
  return absl::OkStatus();
}

MessageCharmap MessageCharmap::BuildSpanishCharmapPreset() {
  MessageCharmap map;
  map.locale = "es";
  map.name =
      "Spanish (Espa"
      "\xC3\xB1"
      "ol)";
  map.notes =
      "16-slot Spanish charmap inside ALTTP printable range 0x00..0x66 "
      "(9 unused slots 0x5A, 0x5F..0x66 + 7 heart-piece slots 0x52..0x58).";
  // Exact 16-slot Option A layout using UTF-8 hex escapes for MSVC safety.
  const std::vector<CharmapEntry> preset = {
      {0x5F, "\xC3\xA1", 0x1A, "acute", 6},      // á <- a
      {0x61, "\xC3\xA9", 0x1E, "acute", 6},      // é <- e
      {0x62, "\xC3\xAD", 0x22, "acute", 4},      // í <- i
      {0x63, "\xC3\xB3", 0x28, "acute", 6},      // ó <- o
      {0x64, "\xC3\xBA", 0x2E, "acute", 6},      // ú <- u
      {0x65, "\xC3\xB1", 0x27, "tilde", 6},      // ñ <- n
      {0x66, "\xC3\xBC", 0x2E, "diaeresis", 6},  // ü <- u
      {0x60, "\xC2\xA1", 0x3E, "invert", 3},     // ¡ <- !
      {0x5A, "\xC2\xBF", 0x3F, "invert", 7},     // ¿ <- ?
      {0x52, "\xC3\x81", 0x00, "acute", 6},      // Á <- A
      {0x53, "\xC3\x89", 0x04, "acute", 6},      // É <- E
      {0x54, "\xC3\x8D", 0x08, "acute", 4},      // Í <- I
      {0x55, "\xC3\x93", 0x0E, "acute", 6},      // Ó <- O
      {0x56, "\xC3\x9A", 0x14, "acute", 6},      // Ú <- U
      {0x57, "\xC3\x91", 0x0D, "tilde", 6},      // Ñ <- N
      {0x58, "\xC3\x9C", 0x14, "diaeresis", 6},  // Ü <- U
  };
  for (const auto& entry : preset) {
    map.SetEntry(entry);
  }
  return map;
}

// ===========================================================================
// 2bpp 8x16 SNES Dialogue Font Helpers
// ===========================================================================

std::pair<uint32_t, uint32_t> DialogueGlyphTileOffsets(uint8_t slot) {
  const uint32_t row = static_cast<uint32_t>(slot >> 4);
  const uint32_t col = static_cast<uint32_t>(slot & 0x0F);
  const uint32_t top_tile = (row * 2u) * 16u + col;
  const uint32_t bot_tile = (row * 2u + 1u) * 16u + col;
  return {top_tile * 16u, bot_tile * 16u};
}

uint8_t GetGlyphPixel(std::span<const uint8_t> raw_font_2bpp, uint8_t slot,
                      int x, int y) {
  if (!IsValidDialogueGlyphSlot(slot) || x < 0 || x >= 8 || y < 0 || y >= 16) {
    return 0;
  }
  const auto [top_off, bot_off] = DialogueGlyphTileOffsets(slot);
  const uint32_t tile_off = (y < 8) ? top_off : bot_off;
  const uint32_t row_off = tile_off + static_cast<uint32_t>(y & 7) * 2u;
  if (row_off + 1 >= raw_font_2bpp.size()) {
    return 0;
  }
  const uint8_t mask = static_cast<uint8_t>(0x80u >> x);
  const uint8_t bit0 = (raw_font_2bpp[row_off] & mask) ? 1u : 0u;
  const uint8_t bit1 = (raw_font_2bpp[row_off + 1] & mask) ? 2u : 0u;
  return static_cast<uint8_t>(bit0 | bit1);
}

void SetGlyphPixel(std::span<uint8_t> raw_font_2bpp, uint8_t slot, int x, int y,
                   uint8_t color) {
  if (!IsValidDialogueGlyphSlot(slot) || x < 0 || x >= 8 || y < 0 || y >= 16) {
    return;
  }
  const auto [top_off, bot_off] = DialogueGlyphTileOffsets(slot);
  const uint32_t tile_off = (y < 8) ? top_off : bot_off;
  const uint32_t row_off = tile_off + static_cast<uint32_t>(y & 7) * 2u;
  if (row_off + 1 >= raw_font_2bpp.size()) {
    return;
  }
  const uint8_t mask = static_cast<uint8_t>(0x80u >> x);
  if (color & 1u) {
    raw_font_2bpp[row_off] |= mask;
  } else {
    raw_font_2bpp[row_off] &= static_cast<uint8_t>(~mask);
  }
  if (color & 2u) {
    raw_font_2bpp[row_off + 1] |= mask;
  } else {
    raw_font_2bpp[row_off + 1] &= static_cast<uint8_t>(~mask);
  }
}

void ClearGlyph2bpp(std::span<uint8_t> raw_font_2bpp, uint8_t slot) {
  if (!IsValidDialogueGlyphSlot(slot)) {
    return;
  }
  const auto [top_off, bot_off] = DialogueGlyphTileOffsets(slot);
  if (top_off + 16 <= raw_font_2bpp.size()) {
    std::fill_n(raw_font_2bpp.begin() + top_off, 16, uint8_t{0});
  }
  if (bot_off + 16 <= raw_font_2bpp.size()) {
    std::fill_n(raw_font_2bpp.begin() + bot_off, 16, uint8_t{0});
  }
}

void CopyGlyph2bpp(std::span<uint8_t> raw_font_2bpp, uint8_t dst_slot,
                   uint8_t src_slot) {
  if (!IsValidDialogueGlyphSlot(dst_slot) ||
      !IsValidDialogueGlyphSlot(src_slot) || dst_slot == src_slot) {
    return;
  }
  const auto [src_top, src_bot] = DialogueGlyphTileOffsets(src_slot);
  const auto [dst_top, dst_bot] = DialogueGlyphTileOffsets(dst_slot);
  if (src_top + 16 <= raw_font_2bpp.size() &&
      dst_top + 16 <= raw_font_2bpp.size()) {
    std::copy_n(raw_font_2bpp.begin() + src_top, 16,
                raw_font_2bpp.begin() + dst_top);
  }
  if (src_bot + 16 <= raw_font_2bpp.size() &&
      dst_bot + 16 <= raw_font_2bpp.size()) {
    std::copy_n(raw_font_2bpp.begin() + src_bot, 16,
                raw_font_2bpp.begin() + dst_bot);
  }
}

void ShiftGlyph2bpp(std::span<uint8_t> raw_font_2bpp, uint8_t slot, int dx,
                    int dy) {
  if (!IsValidDialogueGlyphSlot(slot) || (dx == 0 && dy == 0)) {
    return;
  }
  const GlyphGrid src = ReadGlyphGrid(raw_font_2bpp, slot);
  GlyphGrid dst{};
  for (int y = 0; y < 16; ++y) {
    const int sy = y - dy;
    if (sy < 0 || sy >= 16) {
      continue;
    }
    for (int x = 0; x < 8; ++x) {
      const int sx = x - dx;
      if (sx < 0 || sx >= 8) {
        continue;
      }
      dst[y][x] = src[sy][sx];
    }
  }
  WriteGlyphGrid(raw_font_2bpp, slot, dst);
}

void SynthesizeAccentedGlyph2bpp(std::span<uint8_t> raw_font_2bpp,
                                 uint8_t dst_slot, uint8_t base_slot,
                                 std::string_view accent) {
  if (!IsValidDialogueGlyphSlot(dst_slot) ||
      !IsValidDialogueGlyphSlot(base_slot)) {
    return;
  }
  const std::string kind = absl::AsciiStrToLower(accent);
  const GlyphGrid base = ReadGlyphGrid(raw_font_2bpp, base_slot);

  // Determine bounding box of non-zero foreground/outline pixels.
  int min_x = 7, max_x = 0, min_y = 15, max_y = 0;
  bool any_pixel = false;
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 8; ++x) {
      if (base[y][x] != 0) {
        any_pixel = true;
        min_x = std::min(min_x, x);
        max_x = std::max(max_x, x);
        min_y = std::min(min_y, y);
        max_y = std::max(max_y, y);
      }
    }
  }

  GlyphGrid out{};
  if (kind == "invert" || kind == "inverted_exclam" ||
      kind == "inverted_quest") {
    if (!any_pixel) {
      WriteGlyphGrid(raw_font_2bpp, dst_slot, out);
      return;
    }
    // 180-degree rotation within the glyph's bounding box, shifted slightly
    // downward to sit with authentic Spanish descender alignment.
    const int height = max_y - min_y + 1;
    const int target_top = std::min(15 - height + 1, min_y + 2);
    for (int y = min_y; y <= max_y; ++y) {
      const int dy = target_top + (max_y - y);
      if (dy < 0 || dy >= 16) {
        continue;
      }
      for (int x = min_x; x <= max_x; ++x) {
        const int dx = min_x + (max_x - x);
        if (dx >= 0 && dx < 8) {
          out[dy][dx] = base[y][x];
        }
      }
    }
    WriteGlyphGrid(raw_font_2bpp, dst_slot, out);
    return;
  }

  out = base;

  // For lowercase 'i' (0x22), remove its top dot before placing an acute mark.
  if (base_slot == 0x22 && (kind == "acute" || kind == "grave" ||
                            kind == "circumflex" || kind == "diaeresis")) {
    for (int y = 0; y < 6; ++y) {
      for (int x = 0; x < 8; ++x) {
        out[y][x] = 0;
      }
    }
  }

  // If the base glyph rises above row 4 (e.g. tall uppercase letters A/E/I/O/U/N),
  // gently shift/compress its upper section down by 2 rows so the diacritic
  // sits cleanly in rows 0..3 without colliding.
  const int needed_headroom = (kind == "tilde" || kind == "circumflex") ? 4 : 3;
  if (any_pixel && min_y < needed_headroom) {
    const int shift = std::min(2, needed_headroom - min_y);
    GlyphGrid shifted{};
    for (int y = 0; y < 16; ++y) {
      const int dst_y = std::min(15, y + shift);
      for (int x = 0; x < 8; ++x) {
        if (out[y][x] != 0) {
          shifted[dst_y][x] = std::max(shifted[dst_y][x], out[y][x]);
        }
      }
    }
    out = shifted;
    min_y = std::min(15, min_y + shift);
  }

  const int cx = any_pixel ? std::clamp((min_x + max_x) / 2, 1, 6) : 3;
  const int accent_bottom = any_pixel ? std::clamp(min_y - 1, 1, 5) : 3;

  if (kind == "acute") {
    StampDiacriticPixel(out, cx, accent_bottom);
    StampDiacriticPixel(out, std::min(7, cx + 1),
                        std::max(0, accent_bottom - 1));
  } else if (kind == "grave") {
    StampDiacriticPixel(out, cx, accent_bottom);
    StampDiacriticPixel(out, std::max(0, cx - 1),
                        std::max(0, accent_bottom - 1));
  } else if (kind == "circumflex") {
    StampDiacriticPixel(out, std::max(0, cx - 1), accent_bottom);
    StampDiacriticPixel(out, cx, std::max(0, accent_bottom - 1));
    StampDiacriticPixel(out, std::min(7, cx + 1), accent_bottom);
  } else if (kind == "tilde") {
    const int top = std::max(0, accent_bottom - 1);
    StampDiacriticPixel(out, std::max(0, cx - 2), accent_bottom);
    StampDiacriticPixel(out, std::max(0, cx - 1), top);
    StampDiacriticPixel(out, cx, accent_bottom);
    StampDiacriticPixel(out, std::min(7, cx + 1), top);
  } else if (kind == "diaeresis") {
    const int row = std::max(0, accent_bottom - 1);
    StampDiacriticPixel(out, std::max(0, cx - 1), row);
    StampDiacriticPixel(out, std::min(7, cx + 1), row);
  }

  WriteGlyphGrid(raw_font_2bpp, dst_slot, out);
}

int ApplyCharmapGlyphSynthesis(std::span<uint8_t> raw_font_2bpp,
                               std::span<uint8_t> widths,
                               const MessageCharmap& charmap,
                               std::set<uint8_t>* modified_slots) {
  int count = 0;
  for (const auto& entry : charmap.entries()) {
    if (!IsValidDialogueGlyphSlot(entry.byte)) {
      continue;
    }
    if (entry.base_byte >= 0 && IsValidDialogueGlyphSlot(entry.base_byte)) {
      if (!entry.accent.empty()) {
        SynthesizeAccentedGlyph2bpp(raw_font_2bpp, entry.byte,
                                    static_cast<uint8_t>(entry.base_byte),
                                    entry.accent);
      } else {
        CopyGlyph2bpp(raw_font_2bpp, entry.byte,
                      static_cast<uint8_t>(entry.base_byte));
      }
      if (modified_slots != nullptr) {
        modified_slots->insert(entry.byte);
      }
      ++count;
    }
    if (entry.width > 0 && entry.byte < widths.size()) {
      widths[entry.byte] = static_cast<uint8_t>(std::clamp(entry.width, 1, 8));
    }
  }
  return count;
}

std::vector<std::pair<uint32_t, uint32_t>> ComputeSafeFontGraphicsWriteRanges(
    const std::set<uint8_t>& dirty_slots) {
  std::vector<std::pair<uint32_t, uint32_t>> raw_ranges;
  if (dirty_slots.empty()) {
    // Fallback when dirty flag is set without per-slot tracking: cover ONLY
    // dialogue glyph tiles 0x00..0x66 (never HUD 0x67..0x7F or Bank $0E code
    // >= 0x71000).
    return {{kFontGraphicsRomPc + 0x0000u, kFontGraphicsRomPc + 0x0C70u},
            {kFontGraphicsRomPc + 0x0D00u, kFontGraphicsRomPc + 0x0D70u}};
  }
  raw_ranges.reserve(dirty_slots.size() * 2);
  for (uint8_t slot : dirty_slots) {
    if (!IsValidDialogueGlyphSlot(slot)) {
      continue;
    }
    const auto [top_off, bot_off] = DialogueGlyphTileOffsets(slot);
    raw_ranges.emplace_back(kFontGraphicsRomPc + top_off,
                            kFontGraphicsRomPc + top_off + 16u);
    raw_ranges.emplace_back(kFontGraphicsRomPc + bot_off,
                            kFontGraphicsRomPc + bot_off + 16u);
  }
  if (raw_ranges.empty()) {
    return {};
  }
  std::sort(raw_ranges.begin(), raw_ranges.end());
  std::vector<std::pair<uint32_t, uint32_t>> merged;
  for (const auto& [start, end] : raw_ranges) {
    if (end > kFontGraphicsSafeEndPc) {
      continue;
    }
    if (!merged.empty() && start <= merged.back().second) {
      merged.back().second = std::max(merged.back().second, end);
    } else {
      merged.emplace_back(start, end);
    }
  }
  return merged;
}

}  // namespace yaze::editor
