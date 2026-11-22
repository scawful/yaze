#include "app/editor/message/message_comparison.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <system_error>
#include <unordered_map>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/message/message_list_query.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {

namespace {

namespace fs = std::filesystem;

bool IsTrackedControlToken(std::string_view inner) {
  const std::string upper = absl::AsciiStrToUpper(inner);
  if (upper == "L" || upper == "1" || upper == "2" || upper == "3" ||
      upper == "K" || upper == "V" || upper == "CH3" || upper == "CH2" ||
      upper == "CH2L" || upper == "CH2I" || upper == "CHI" || upper == "IMG" ||
      upper == "BANK") {
    return true;
  }
  const size_t colon = upper.find(':');
  if (colon == std::string::npos) {
    return false;
  }
  const std::string_view prefix(upper.data(), colon);
  return prefix == "W" || prefix == "S" || prefix == "P" || prefix == "SPD" ||
         prefix == "C" || prefix == "WT" || prefix == "SFX" || prefix == "N";
}

int GlyphPixelWidth(uint8_t byte, std::span<const uint8_t> width_table,
                    const MessageCharmap* charmap) {
  if (charmap != nullptr) {
    if (auto override_w = charmap->WidthOverrideFor(byte)) {
      return static_cast<int>(*override_w);
    }
  }
  if (byte < width_table.size() && width_table[byte] > 0) {
    return static_cast<int>(width_table[byte]);
  }
  // Sensible fallback when width table is unpopulated in headless unit tests.
  if (byte == 0x59) {
    return 4;  // Space
  }
  return 6;
}

std::optional<int> ParseHexOrDecimalId(std::string_view raw) {
  raw = absl::StripAsciiWhitespace(raw);
  if (raw.empty()) {
    return std::nullopt;
  }
  int base = 10;
  if (raw.size() >= 2 && raw[0] == '0' && (raw[1] == 'x' || raw[1] == 'X')) {
    raw.remove_prefix(2);
    base = 16;
  } else if (raw[0] == '$') {
    raw.remove_prefix(1);
    base = 16;
  }
  if (raw.empty()) {
    return std::nullopt;
  }
  const std::string copy(raw);
  char* end = nullptr;
  const long val = std::strtol(copy.c_str(), &end, base);
  if (end == nullptr || *end != '\0' || val < 0) {
    return std::nullopt;
  }
  return static_cast<int>(val);
}

std::string JsonString(const nlohmann::json& obj, const char* key) {
  const auto it = obj.find(key);
  return (it != obj.end() && it->is_string()) ? it->get<std::string>()
                                              : std::string();
}

}  // namespace

std::vector<std::string> ExtractControlTokens(std::string_view text) {
  std::vector<std::string> tokens;
  size_t pos = 0;
  while (pos < text.size()) {
    if (text[pos] == '[') {
      const size_t close = text.find(']', pos + 1);
      if (close == std::string_view::npos) {
        break;
      }
      const std::string_view inner = text.substr(pos + 1, close - pos - 1);
      if (IsTrackedControlToken(inner)) {
        tokens.push_back(absl::StrCat("[", absl::AsciiStrToUpper(inner), "]"));
      }
      pos = close + 1;
      continue;
    }
    ++pos;
  }
  return tokens;
}

TokenParityResult CheckMessageTokenParity(std::string_view source,
                                          std::string_view target) {
  TokenParityResult result;
  result.source_tokens = ExtractControlTokens(source);
  result.target_tokens = ExtractControlTokens(target);
  if (result.source_tokens == result.target_tokens) {
    result.ok = true;
    result.summary = "Control tokens match";
    return result;
  }

  result.ok = false;
  std::map<std::string, int> source_counts;
  std::map<std::string, int> target_counts;
  for (const auto& t : result.source_tokens) {
    ++source_counts[t];
  }
  for (const auto& t : result.target_tokens) {
    ++target_counts[t];
  }

  for (const auto& [token, count] : source_counts) {
    const int have = target_counts[token];
    for (int i = have; i < count; ++i) {
      result.missing_tokens.push_back(token);
    }
  }
  for (const auto& [token, count] : target_counts) {
    const int want = source_counts[token];
    for (int i = want; i < count; ++i) {
      result.extra_tokens.push_back(token);
    }
  }
  if (result.missing_tokens.empty() && result.extra_tokens.empty()) {
    result.order_mismatch = true;
  }

  std::vector<std::string> parts;
  if (!result.missing_tokens.empty()) {
    parts.push_back(
        absl::StrCat("Missing: ", absl::StrJoin(result.missing_tokens, " ")));
  }
  if (!result.extra_tokens.empty()) {
    parts.push_back(
        absl::StrCat("Extra: ", absl::StrJoin(result.extra_tokens, " ")));
  }
  if (result.order_mismatch) {
    parts.push_back("Control token order differs from source");
  }
  result.summary = absl::StrJoin(parts, " | ");
  return result;
}

std::string ExtractControlTokenSkeleton(std::string_view source) {
  const auto tokens = ExtractControlTokens(source);
  std::string out;
  for (const auto& token : tokens) {
    if (token == "[2]" || token == "[3]" || token == "[V]") {
      if (!out.empty() && out.back() != '\n') {
        out.push_back('\n');
      }
      out.append(token);
    } else {
      out.append(token);
    }
  }
  return out;
}

std::vector<LinePixelMeasurement> MeasureMessageLinePixels(
    std::string_view text, std::span<const uint8_t> width_table,
    const MessageCharmap* charmap,
    const std::vector<DictionaryEntry>* dictionaries, int max_width_px) {
  std::vector<LinePixelMeasurement> lines;
  int line_num = 1;
  int current_px = 0;
  bool saw_non_space = false;

  auto flush_line = [&]() {
    const bool overflow = saw_non_space && current_px > max_width_px;
    lines.push_back({line_num, current_px, overflow});
    ++line_num;
    current_px = 0;
    saw_non_space = false;
  };

  size_t pos = 0;
  while (pos < text.size()) {
    const char c = text[pos];
    if (c == '\r' || c == '\n') {
      ++pos;
      continue;
    }
    if (c == '[') {
      const size_t close = text.find(']', pos + 1);
      if (close == std::string_view::npos) {
        break;
      }
      const std::string token(text.substr(pos, close - pos + 1));
      const std::string upper = absl::AsciiStrToUpper(token);
      pos = close + 1;

      if (upper == "[1]" || upper == "[2]" || upper == "[3]" ||
          upper == "[V]" || upper == "[K]") {
        flush_line();
        continue;
      }
      if (upper == "[L]") {
        current_px += kPlayerNameBudgetPx;
        saw_non_space = true;
        continue;
      }
      const ParsedElement parsed = FindMatchingElement(token);
      if (!parsed.Active) {
        continue;
      }
      if (parsed.Parent.Token == DICTIONARYTOKEN && dictionaries != nullptr) {
        const DictionaryEntry entry =
            FindRealDictionaryEntry(parsed.Value, *dictionaries);
        for (uint8_t b : entry.Data) {
          if (b < kDialogueGlyphSlotCount) {
            current_px += GlyphPixelWidth(b, width_table, charmap);
            if (b != 0x59) {
              saw_non_space = true;
            }
          }
        }
        continue;
      }
      if (parsed.Parent.ID < kDialogueGlyphSlotCount) {
        current_px += GlyphPixelWidth(parsed.Parent.ID, width_table, charmap);
        saw_non_space = true;
      }
      continue;
    }

    const size_t seq_len = Utf8SequenceLength(text, pos);
    const std::string_view seq = text.substr(pos, seq_len);
    pos += seq_len;

    if (charmap != nullptr) {
      if (auto mapped = charmap->EncodeChar(seq)) {
        current_px += GlyphPixelWidth(*mapped, width_table, charmap);
        if (*mapped != 0x59) {
          saw_non_space = true;
        }
        continue;
      }
    }
    if (seq_len == 1) {
      const uint8_t b = FindMatchingCharacter(seq[0]);
      if (b != 0xFF && b < kDialogueGlyphSlotCount) {
        current_px += GlyphPixelWidth(b, width_table, charmap);
        if (b != 0x59) {
          saw_non_space = true;
        }
      }
    }
  }

  if (current_px > 0 || lines.empty()) {
    const bool overflow = saw_non_space && current_px > max_width_px;
    lines.push_back({line_num, current_px, overflow});
  }
  return lines;
}

int MaxMessageLinePixels(std::string_view text,
                         std::span<const uint8_t> width_table,
                         const MessageCharmap* charmap,
                         const std::vector<DictionaryEntry>* dictionaries) {
  int max_px = 0;
  for (const auto& line :
       MeasureMessageLinePixels(text, width_table, charmap, dictionaries)) {
    max_px = std::max(max_px, line.pixels);
  }
  return max_px;
}

bool HasMessagePixelOverflow(std::string_view text,
                             std::span<const uint8_t> width_table,
                             const MessageCharmap* charmap,
                             const std::vector<DictionaryEntry>* dictionaries,
                             int max_width_px) {
  for (const auto& line : MeasureMessageLinePixels(
           text, width_table, charmap, dictionaries, max_width_px)) {
    if (line.overflow) {
      return true;
    }
  }
  return false;
}

absl::StatusOr<MessageVersionLayer> LoadMessageVersionLayer(
    const fs::path& path, int expanded_base_id, const fs::path& project_root) {
  std::error_code error;
  if (path.empty() || !fs::is_regular_file(path, error)) {
    return absl::NotFoundError(
        absl::StrFormat("Message bundle not found: %s", path.string()));
  }
  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Cannot open message bundle: %s", path.string()));
  }
  const std::string raw_text((std::istreambuf_iterator<char>(input)),
                             std::istreambuf_iterator<char>());
  const nlohmann::json root =
      nlohmann::json::parse(raw_text.begin(), raw_text.end(), nullptr,
                            /*allow_exceptions=*/false);
  if (root.is_discarded()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid JSON in %s", path.string()));
  }

  MessageVersionLayer layer;
  layer.bundle_path = path;
  layer.id = path.generic_string();
  layer.editable = true;

  const nlohmann::json* msg_array = nullptr;
  if (root.is_array()) {
    msg_array = &root;
  } else if (root.is_object()) {
    layer.locale = JsonString(root, "locale");
    layer.charmap_ref = JsonString(root, "charmap");
    if (root.contains("messages") && root["messages"].is_array()) {
      msg_array = &root["messages"];
    }
  }
  if (msg_array == nullptr) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Message bundle %s missing messages array", path.string()));
  }

  for (const auto& item : *msg_array) {
    if (!item.is_object()) {
      continue;
    }
    int display_id = -1;
    if (item.contains("global_id") && item["global_id"].is_string()) {
      if (auto parsed =
              ParseHexOrDecimalId(item["global_id"].get<std::string>())) {
        display_id = *parsed;
      }
    }
    if (display_id < 0 && item.contains("id") &&
        item["id"].is_number_integer()) {
      const int local_id = item["id"].get<int>();
      const std::string bank = absl::AsciiStrToLower(JsonString(item, "bank"));
      if (bank == "expanded") {
        display_id = expanded_base_id + local_id;
      } else {
        display_id = local_id;
      }
    }
    if (display_id < 0) {
      continue;
    }
    std::string text = JsonString(item, "text");
    if (text.empty()) {
      text = JsonString(item, "raw");
    }
    if (text.empty()) {
      text = JsonString(item, "parsed");
    }
    layer.messages[display_id] = std::move(text);
  }

  // Resolve optional charmap file next to bundle or under project root.
  std::vector<fs::path> charmap_candidates;
  if (!layer.charmap_ref.empty()) {
    const fs::path ref_path(layer.charmap_ref);
    if (ref_path.is_absolute()) {
      charmap_candidates.push_back(ref_path);
    } else {
      if (!project_root.empty()) {
        charmap_candidates.push_back(project_root / ref_path);
      }
      charmap_candidates.push_back(path.parent_path() / ref_path);
    }
  }
  charmap_candidates.push_back(path.parent_path() / "charmap.json");
  for (const auto& candidate : charmap_candidates) {
    if (fs::is_regular_file(candidate, error)) {
      auto loaded = MessageCharmap::LoadFromFile(candidate);
      if (loaded.ok()) {
        layer.charmap = *std::move(loaded);
        layer.charmap_path = candidate;
        if (layer.locale.empty() && !layer.charmap.locale.empty()) {
          layer.locale = layer.charmap.locale;
        }
        break;
      }
    }
  }

  if (!layer.locale.empty()) {
    const std::string charmap_name =
        !layer.charmap.name.empty() ? layer.charmap.name : layer.locale;
    layer.label = absl::StrFormat("%s (%s)", charmap_name, layer.locale);
  } else {
    layer.label = path.filename().string();
  }
  return layer;
}

absl::Status SaveMessageVersionLayer(const MessageVersionLayer& layer,
                                     int expanded_base_id) {
  if (layer.bundle_path.empty()) {
    return absl::InvalidArgumentError("Version layer has no bundle_path");
  }
  std::error_code error;
  if (layer.bundle_path.has_parent_path()) {
    fs::create_directories(layer.bundle_path.parent_path(), error);
  }

  nlohmann::ordered_json root;
  root["format"] = "yaze-message-bundle";
  root["version"] = kMessageBundleVersion;
  if (!layer.locale.empty()) {
    root["locale"] = layer.locale;
  }
  if (!layer.charmap_ref.empty()) {
    root["charmap"] = layer.charmap_ref;
  }

  int vanilla_count = 0;
  int expanded_count = 0;
  nlohmann::ordered_json messages = nlohmann::ordered_json::array();
  for (const auto& [display_id, text] : layer.messages) {
    const bool expanded =
        expanded_base_id > 0 && display_id >= expanded_base_id;
    const int local_id =
        expanded ? (display_id - expanded_base_id) : display_id;
    if (expanded) {
      ++expanded_count;
    } else {
      ++vanilla_count;
    }
    nlohmann::ordered_json entry;
    entry["id"] = local_id;
    entry["bank"] = expanded ? "expanded" : "vanilla";
    entry["global_id"] = absl::StrFormat("0x%04X", display_id & 0xFFFF);
    entry["text"] = text;
    entry["raw"] = text;
    messages.push_back(std::move(entry));
  }
  root["counts"] = {{"vanilla", vanilla_count}, {"expanded", expanded_count}};
  root["messages"] = std::move(messages);

  fs::path temp = layer.bundle_path;
  temp += ".tmp";
  {
    std::ofstream output(temp, std::ios::binary | std::ios::trunc);
    if (!output.is_open()) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot write %s", temp.string()));
    }
    output << root.dump(2) << "\n";
    output.flush();
    if (!output.good()) {
      output.close();
      fs::remove(temp, error);
      return absl::DataLossError(
          absl::StrFormat("Cannot finish writing %s", temp.string()));
    }
  }
  fs::rename(temp, layer.bundle_path, error);
  if (error) {
    std::error_code ignored;
    fs::remove(temp, ignored);
    return absl::PermissionDeniedError(absl::StrFormat(
        "Cannot replace %s: %s", layer.bundle_path.string(), error.message()));
  }
  return absl::OkStatus();
}

std::vector<fs::path> DiscoverLocaleBundles(const fs::path& dialogue_dir) {
  std::vector<fs::path> found;
  std::error_code error;
  const fs::path locales_root = dialogue_dir / "locales";
  if (dialogue_dir.empty() || !fs::is_directory(locales_root, error)) {
    return found;
  }
  for (const auto& entry : fs::directory_iterator(locales_root, error)) {
    if (error) {
      break;
    }
    if (!entry.is_directory(error)) {
      continue;
    }
    const fs::path bundle = entry.path() / "messages.json";
    if (fs::is_regular_file(bundle, error)) {
      found.push_back(bundle);
    }
  }
  std::sort(found.begin(), found.end());
  return found;
}

std::string StripEditorNewlines(std::string_view text) {
  std::string flat;
  flat.reserve(text.size());
  for (char c : text) {
    if (c != '\r' && c != '\n') {
      flat.push_back(c);
    }
  }
  return flat;
}

bool MessageDiffersFromVersion(std::string_view live_text,
                               const MessageVersionLayer* layer,
                               int display_id) {
  if (layer == nullptr) {
    return false;
  }
  const std::string* other = layer->Find(display_id);
  if (other == nullptr) {
    return false;
  }
  return StripEditorNewlines(live_text) != StripEditorNewlines(*other);
}

bool MessageIsUntranslated(std::string_view source_text,
                           const MessageVersionLayer* target_layer,
                           int display_id) {
  if (target_layer == nullptr) {
    return false;
  }
  if (StripEditorNewlines(source_text).empty()) {
    return false;
  }
  const std::string* translated = target_layer->Find(display_id);
  return translated == nullptr || StripEditorNewlines(*translated).empty();
}

TranslationProgressSummary ComputeTranslationProgress(
    const std::vector<std::pair<int, std::string>>& source_messages,
    const MessageVersionLayer* target_layer,
    const MessageVersionLayer* compare_layer,
    std::span<const uint8_t> width_table,
    const std::vector<DictionaryEntry>* dictionaries, int max_width_px) {
  TranslationProgressSummary summary;
  const MessageCharmap* target_charmap =
      (target_layer != nullptr && !target_layer->charmap.empty())
          ? &target_layer->charmap
          : nullptr;

  for (const auto& [display_id, source_text] : source_messages) {
    if (compare_layer != nullptr &&
        MessageDiffersFromVersion(source_text, compare_layer, display_id)) {
      ++summary.changed_vs_compare;
    }
    if (StripEditorNewlines(source_text).empty()) {
      continue;
    }
    ++summary.total;
    if (target_layer == nullptr) {
      continue;
    }
    const std::string* target_text = target_layer->Find(display_id);
    if (target_text == nullptr || StripEditorNewlines(*target_text).empty()) {
      continue;
    }
    ++summary.translated;
    if (!CheckMessageTokenParity(source_text, *target_text).ok) {
      ++summary.token_mismatches;
    }
    if (HasMessagePixelOverflow(*target_text, width_table, target_charmap,
                                dictionaries, max_width_px)) {
      ++summary.pixel_overflows;
    }
  }
  return summary;
}

}  // namespace yaze::editor
