#include "core/graphics_sheet_labels.h"

#include <algorithm>
#include <array>

#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "app/gfx/types/graphics_sheet_constants.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::core {
namespace {

constexpr char kLegacyType[] = "graphics_sheet";

template <typename Lookup>
std::string LookupSheetLabel(uint16_t sheet, Lookup lookup) {
  for (const auto* type : {kGraphicsSheetLabelType, kLegacyType}) {
    for (const std::string& key :
         {std::to_string(sheet), absl::StrFormat("0x%02X", sheet),
          absl::StrFormat("0x%02x", sheet)}) {
      if (auto label = lookup(type, key); !label.empty()) {
        return label;
      }
    }
  }
  return {};
}

GraphicsSheetLabels SpritesetLabels(const std::string& csv) {
  GraphicsSheetLabels result;
  for (const auto& [value, names] : zelda3::ParseSpritesetLabelCsv(csv)) {
    if (value < zelda3::kSpriteSheetValueCount && !names.empty()) {
      result.emplace(value + zelda3::kSpriteSheetBase,
                     absl::StrJoin(names, "; "));
    }
  }
  return result;
}

}  // namespace

std::string GetGraphicsSheetLabel(const project::YazeProject& project,
                                  uint16_t sheet) {
  return LookupSheetLabel(sheet, [&](const char* type, const std::string& key) {
    auto group = project.resource_labels.find(type);
    if (group != project.resource_labels.end()) {
      if (auto it = group->second.find(key); it != group->second.end()) {
        return it->second;
      }
    }
    return std::string{};
  });
}

std::string GetGraphicsSheetLabel(project::ResourceLabelManager& labels,
                                  uint16_t sheet) {
  return LookupSheetLabel(sheet, [&](const char* type, const std::string& key) {
    return labels.GetLabel(type, key);
  });
}

std::string GraphicsSheetLabelForWorld(const std::string& label, int world) {
  // The tag order matches GfxSheetWindowWorld. Only interpret the format when
  // every part is tagged. Names such as "BG: cave / floor" are plain text.
  constexpr std::array<absl::string_view, 6> tags = {"LW", "DW", "SW",
                                                     "UW", "W4", "Global"};
  if (world < 0 || world >= 5 || label.find(':') == std::string::npos) {
    return label;
  }
  std::array<absl::string_view, tags.size()> names{};
  for (absl::string_view part : absl::StrSplit(label, " / ")) {
    auto colon = part.find(':');
    if (colon == absl::string_view::npos)
      return label;
    const auto name = absl::StripAsciiWhitespace(part.substr(colon + 1));
    if (name.empty())
      return label;
    for (absl::string_view tag : absl::StrSplit(part.substr(0, colon), '+')) {
      const auto found = std::find(tags.begin(), tags.end(), tag);
      if (found == tags.end())
        return label;
      auto& value = names[found - tags.begin()];
      if (!value.empty())
        return label;
      value = name;
    }
  }
  return std::string(names[world].empty() ? names.back() : names[world]);
}

void SetGraphicsSheetLabel(project::YazeProject& project, uint16_t sheet,
                           const std::string& label) {
  for (const auto* type : {kGraphicsSheetLabelType, kLegacyType}) {
    if (auto group = project.resource_labels.find(type);
        group != project.resource_labels.end()) {
      group->second.erase(absl::StrFormat("0x%02X", sheet));
      group->second.erase(absl::StrFormat("0x%02x", sheet));
      group->second.erase(std::to_string(sheet));
    }
  }
  if (!label.empty()) {
    project.resource_labels[kGraphicsSheetLabelType][std::to_string(sheet)] =
        label;
  }
}

absl::StatusOr<GraphicsSheetLabels> ParseGraphicsSheetLabels(
    const std::string& text) {
  if (text.find('\0') != std::string::npos) {
    return absl::InvalidArgumentError(
        "Choose a sheet label INI or Spritesets CSV");
  }
  GraphicsSheetLabels result;
  bool section = false;
  int number = 0;
  for (absl::string_view raw : absl::StrSplit(text, '\n')) {
    ++number;
    if (number == 1 && raw.substr(0, 3) == "\xef\xbb\xbf")
      raw.remove_prefix(3);
    auto line = absl::StripAsciiWhitespace(raw);
    if (line.empty() || line.front() == '#' || line.front() == ';')
      continue;
    if (!section) {
      if (line == "[labels_graphics]") {
        section = true;
        continue;
      }
      if (line.front() != '[' && line.find(',') != absl::string_view::npos &&
          text.find("[labels_graphics]") == std::string::npos) {
        auto csv = SpritesetLabels(text);
        if (!csv.empty())
          return csv;
      }
      return absl::InvalidArgumentError(
          "Choose a [labels_graphics] INI or Spritesets CSV");
    }

    auto equal = line.find('=');
    auto key = absl::StripAsciiWhitespace(line.substr(0, equal));
    unsigned id = 0;
    if (equal == absl::string_view::npos || key.empty() ||
        key.find_first_not_of("0123456789") != absl::string_view::npos ||
        !absl::SimpleAtoi(key, &id) || id >= gfx::kGraphicsSheetCapacity) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Line %d needs a decimal sheet number from 0 to 254", number));
    }
    auto value = absl::StripAsciiWhitespace(line.substr(equal + 1));
    if (value.empty() || value.find('\r') != absl::string_view::npos ||
        !result.emplace(id, std::string(value)).second) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Empty or repeated sheet name entry on line %d", number));
    }
  }
  if (result.empty())
    return absl::InvalidArgumentError("No sheet names found");
  return result;
}

int ImportGraphicsSheetLabels(project::YazeProject& project,
                              const GraphicsSheetLabels& labels,
                              bool overwrite) {
  int written = 0;
  for (const auto& [sheet, name] : labels) {
    if (!overwrite && !GetGraphicsSheetLabel(project, sheet).empty())
      continue;
    SetGraphicsSheetLabel(project, sheet, name);
    ++written;
  }
  return written;
}

int ImportSpritesetSheetLabels(project::YazeProject& project,
                               const std::string& csv_text, bool overwrite) {
  return ImportGraphicsSheetLabels(project, SpritesetLabels(csv_text),
                                   overwrite);
}

}  // namespace yaze::core
