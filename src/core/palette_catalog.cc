#include "core/palette_catalog.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <system_error>

#include "absl/strings/str_format.h"
#include "core/project.h"
#include "core/sheet_associations.h"
#include "nlohmann/json.hpp"
#include "zelda3/palette_constants.h"

namespace yaze::core {
namespace {
using nlohmann::json;
constexpr size_t kMaxBytes = 1024 * 1024;
constexpr int kMaxSubpaletteRows = 64;
constexpr const char* kUserLabelProvenance = "User-defined palette label";

void Fields(const json& object, std::initializer_list<const char*> fields) {
  if (!object.is_object())
    throw std::runtime_error("Expected an object");
  for (const auto& item : object.items()) {
    if (std::none_of(fields.begin(), fields.end(),
                     [&](const char* field) { return item.key() == field; }))
      throw std::runtime_error("Unsupported field: " + item.key());
  }
}

std::string Text(const json& object, const char* key) {
  const auto& value = object.at(key);
  if (!value.is_string() || value.get_ref<const std::string&>().empty() ||
      value.get_ref<const std::string&>().size() > 4096 ||
      value.get_ref<const std::string&>().find('\0') != std::string::npos)
    throw std::runtime_error(std::string("Invalid text: ") + key);
  return value.get<std::string>();
}

int Integer(const json& value, int maximum) {
  if (!value.is_number_integer() || value < 0 || value > maximum)
    throw std::runtime_error("Integer outside supported range");
  return value.get<int>();
}

bool OneOf(std::string_view text, std::initializer_list<const char*> values) {
  return std::any_of(values.begin(), values.end(),
                     [&](const char* value) { return text == value; });
}

bool ValidUse(std::string_view use) {
  return OneOf(use, {"link_items", "npcs", "enemies", "bosses", "environment",
                     "hud", "effects", "mixed"});
}

std::string Lower(std::string_view text) {
  std::string result(text);
  std::transform(result.begin(), result.end(), result.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return result;
}

std::string TrimAsciiWhitespace(std::string_view text) {
  size_t start = 0;
  while (start < text.size() &&
         std::isspace(static_cast<unsigned char>(text[start]))) {
    ++start;
  }
  size_t end = text.size();
  while (end > start &&
         std::isspace(static_cast<unsigned char>(text[end - 1]))) {
    --end;
  }
  return std::string(text.substr(start, end - start));
}

absl::Status ValidateLabelText(std::string_view label,
                               std::string* trimmed_out) {
  if (label.find('\0') != std::string_view::npos) {
    return absl::InvalidArgumentError("Palette label contains NUL byte");
  }
  std::string trimmed = TrimAsciiWhitespace(label);
  if (trimmed.size() > 4096) {
    return absl::InvalidArgumentError("Palette label exceeds 4096 byte limit");
  }
  *trimmed_out = std::move(trimmed);
  return absl::OkStatus();
}

int MaxPaletteIndexForGroup(std::string_view group_name) {
  const auto* group =
      zelda3::GetPaletteGroupMetadata(std::string(group_name).c_str());
  if (!group) {
    return -1;
  }
  // Overworld main/aux/animated support extended slot tables (e.g. Oracle).
  if (group_name == "ow_main" || group_name == "ow_aux" ||
      group_name == "ow_animated") {
    return 255;
  }
  return group->palette_count - 1;
}

absl::Status ValidateGroupAndIndex(std::string_view group, int index) {
  if (index < 0 || index > 255) {
    return absl::InvalidArgumentError("Palette index outside range 0..255");
  }
  const int max_index = MaxPaletteIndexForGroup(group);
  if (max_index < 0) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unknown palette group: %s", group));
  }
  if (index > max_index) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Palette index %d exceeds range [0, %d] for group %s",
                        index, max_index, group));
  }
  return absl::OkStatus();
}

int ParseSubpaletteRowKey(const std::string& key) {
  if (key.empty() || key.size() > 2 || (key.size() > 1 && key[0] == '0') ||
      !std::all_of(key.begin(), key.end(),
                   [](unsigned char c) { return std::isdigit(c); })) {
    throw std::runtime_error("Invalid subpalette row key: " + key);
  }
  const int row = std::stoi(key);
  if (row < 0 || row >= kMaxSubpaletteRows) {
    throw std::runtime_error("Subpalette row out of range: " + key);
  }
  return row;
}

std::string DefaultWorldForPalette(std::string_view group, int index) {
  if (group == "ow_main") {
    if (index == 0 || index == 2)
      return "light_world";
    if (index == 1 || index == 3)
      return "dark_world";
    if (index == 4 || index == 5)
      return "special";
    return "shared";
  }
  if (group == "ow_aux") {
    if (index >= 0 && index <= 0x0F)
      return "light_world";
    if (index >= 0x10 && index <= 0x13)
      return "dark_world";
    return "shared";
  }
  if (group == "ow_animated") {
    if (index == 0x04 || index == 0x06)
      return "dark_world";
    if (index == 0x05 || index == 0x07)
      return "light_world";
    return "shared";
  }
  if (group == "dungeon_main") {
    return "underworld";
  }
  if (group == "global_sprites" || group == "ow_mini_map") {
    return index == 1 ? "dark_world" : "light_world";
  }
  if (group == "grass") {
    if (index == 0)
      return "light_world";
    if (index == 1)
      return "dark_world";
    return "special";
  }
  return "shared";
}

std::string DefaultUseForGroup(std::string_view group) {
  if (group == "ow_main" || group == "ow_aux" || group == "dungeon_main" ||
      group == "grass" || group == "ow_mini_map") {
    return "environment";
  }
  if (group == "ow_animated") {
    return "effects";
  }
  if (group == "armors" || group == "swords" || group == "shields" ||
      group == "3d_object") {
    return "link_items";
  }
  if (group == "hud") {
    return "hud";
  }
  return "mixed";
}

std::string SlugToken(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char c : text) {
    if (std::isalnum(c)) {
      out.push_back(static_cast<char>(std::tolower(c)));
    } else if (!out.empty() && out.back() != '_') {
      out.push_back('_');
    }
  }
  while (!out.empty() && out.back() == '_') {
    out.pop_back();
  }
  return out.empty() ? "yaze" : out;
}

std::string BuildUniqueKey(const std::vector<PaletteCatalogEntry>& entries,
                           std::string_view game_id, std::string_view group,
                           int index) {
  const std::string base =
      absl::StrFormat("%s.%s.%02x", SlugToken(game_id), group, index);
  std::set<std::string> existing_keys;
  for (const auto& entry : entries) {
    existing_keys.insert(entry.key);
  }
  if (!existing_keys.contains(base)) {
    return base;
  }
  for (int suffix = 2; suffix < 10000; ++suffix) {
    std::string candidate = absl::StrFormat("%s_%d", base, suffix);
    if (!existing_keys.contains(candidate)) {
      return candidate;
    }
  }
  return base;
}

bool ShouldPruneAutoEntry(const PaletteCatalogEntry& entry) {
  return entry.provenance == kUserLabelProvenance && entry.usages.empty() &&
         entry.subpalette_labels.empty() &&
         entry.name ==
             PaletteCatalog::DefaultPaletteName(entry.group, entry.index);
}

absl::StatusOr<std::filesystem::path> CanonicalProjectRoot(
    const std::string& project_file) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto root = fs::canonical(fs::path(project_file).parent_path(), ec);
  if (ec) {
    return absl::NotFoundError("Project directory is unavailable");
  }
  return root;
}

bool IsPathWithinRoot(const std::filesystem::path& root,
                      const std::filesystem::path& candidate) {
  const auto mismatch = std::mismatch(root.begin(), root.end(),
                                      candidate.begin(), candidate.end());
  return mismatch.first == root.end();
}

}  // namespace

absl::StatusOr<PaletteCatalog> PaletteCatalog::Parse(std::string_view text) {
  if (text.size() > kMaxBytes)
    return absl::ResourceExhaustedError("Palette catalog exceeds 1 MiB");
  try {
    const auto document = json::parse(text);
    Fields(document, {"schema_version", "game_id", "entries"});
    if (Integer(document.at("schema_version"), 1) != 1)
      throw std::runtime_error("Palette catalog requires schema_version 1");
    PaletteCatalog result;
    result.game_id_ = Text(document, "game_id");
    const auto& entries = document.at("entries");
    if (!entries.is_array() || entries.size() > 4096)
      throw std::runtime_error("Expected at most 4096 palette entries");
    std::set<std::string> keys;
    std::set<std::pair<std::string, int>> identities;
    for (const auto& item : entries) {
      Fields(item,
             {"key", "name", "group", "index", "world", "use", "description",
              "provenance", "ownership", "usages", "subpalette_labels"});
      PaletteCatalogEntry entry;
      entry.key = Text(item, "key");
      entry.name = Text(item, "name");
      entry.group = Text(item, "group");
      entry.index = Integer(item.at("index"), 255);
      const int max_index = MaxPaletteIndexForGroup(entry.group);
      if (max_index < 0 || entry.index > max_index)
        throw std::runtime_error("Unknown palette group or index");
      entry.world = Text(item, "world");
      entry.use = Text(item, "use");
      entry.description = Text(item, "description");
      entry.provenance = Text(item, "provenance");
      entry.ownership = Text(item, "ownership");
      if (!OneOf(entry.world, {"light_world", "dark_world", "underworld",
                               "special", "shared"}) ||
          !ValidUse(entry.use) || !OneOf(entry.ownership, {"rom", "asm"}))
        throw std::runtime_error("Unsupported world, use or ownership");
      if (!keys.insert(entry.key).second ||
          !identities.insert({entry.group, entry.index}).second)
        throw std::runtime_error("Duplicate palette key or group/index");
      if (item.contains("subpalette_labels")) {
        const auto& sub_labels = item.at("subpalette_labels");
        if (!sub_labels.is_object() || sub_labels.size() > kMaxSubpaletteRows) {
          throw std::runtime_error(
              "Expected object of at most 64 subpalette_labels");
        }
        for (const auto& sub_item : sub_labels.items()) {
          const int row = ParseSubpaletteRowKey(sub_item.key());
          if (!sub_item.value().is_string()) {
            throw std::runtime_error("Subpalette label must be a string");
          }
          std::string trimmed;
          const auto valid = ValidateLabelText(
              sub_item.value().get_ref<const std::string&>(), &trimmed);
          if (!valid.ok() || trimmed.empty()) {
            throw std::runtime_error("Invalid subpalette label");
          }
          entry.subpalette_labels[row] = std::move(trimmed);
        }
      }
      const auto& usages = item.at("usages");
      if (!usages.is_array() || usages.size() > 256)
        throw std::runtime_error("Expected at most 256 contextual usages");
      for (const auto& usage : usages) {
        Fields(usage, {"name", "context", "use", "obj_row", "sprite_sheets",
                       "sheets", "source"});
        PaletteCatalogUsage parsed;
        parsed.name = Text(usage, "name");
        parsed.context = Text(usage, "context");
        parsed.use = Text(usage, "use");
        if (!ValidUse(parsed.use))
          throw std::runtime_error("Unsupported usage category");
        parsed.obj_row = Integer(usage.at("obj_row"), 7);
        parsed.source = Text(usage, "source");
        if (!usage.contains("sprite_sheets") && !usage.contains("sheets"))
          throw std::runtime_error(
              "Expected 'sprite_sheets' or 'sheets' array");
        if (usage.contains("sprite_sheets")) {
          const auto& sheets = usage.at("sprite_sheets");
          if (!sheets.is_array() || sheets.size() > 8)
            throw std::runtime_error("Expected at most 8 sprite sheet values");
          for (const auto& sheet : sheets)
            parsed.sprite_sheets.push_back(Integer(sheet, 0x6B));
        }
        if (usage.contains("sheets")) {
          const auto& direct_sheets = usage.at("sheets");
          if (!direct_sheets.is_array() || direct_sheets.size() > 64)
            throw std::runtime_error("Expected at most 64 sheet values");
          for (const auto& sheet : direct_sheets) {
            if (sheet.is_string()) {
              auto id_or =
                  ParseAssociationIdString(sheet.get<std::string>(), 0xFFFF);
              if (!id_or.ok())
                throw std::runtime_error(std::string(id_or.status().message()));
              parsed.sheets.push_back(*id_or);
            } else {
              parsed.sheets.push_back(Integer(sheet, 0xFFFF));
            }
          }
        }
        entry.usages.push_back(std::move(parsed));
      }
      result.entries_.push_back(std::move(entry));
    }
    return result;
  } catch (const std::exception& error) {
    return absl::InvalidArgumentError(std::string("Invalid palette catalog: ") +
                                      error.what());
  }
}

absl::StatusOr<std::filesystem::path> PaletteCatalog::ResolvePathForProject(
    const std::string& project_file, const std::string& catalog_file) {
  namespace fs = std::filesystem;
  const fs::path configured(catalog_file);
  // Descriptor loading normalizes to native absolute paths, including Windows
  // drive paths. These must still pass canonical project containment below.
  if (project_file.empty() || catalog_file.empty() ||
      catalog_file.find('\0') != std::string::npos ||
      (!configured.is_absolute() &&
       (catalog_file.find('\\') != std::string::npos ||
        catalog_file.find(':') != std::string::npos)))
    return absl::InvalidArgumentError(
        "Catalog requires a project-relative path");
  for (const auto& part : configured)
    if (part == "..")
      return absl::InvalidArgumentError("Catalog path contains traversal");
  const auto root = CanonicalProjectRoot(project_file);
  if (!root.ok()) {
    return root.status();
  }
  std::error_code ec;
  const auto path = fs::canonical(*root / configured, ec);
  if (ec || !fs::is_regular_file(path, ec))
    return absl::NotFoundError("Palette catalog is unavailable");
  if (!IsPathWithinRoot(*root, path))
    return absl::InvalidArgumentError("Catalog path escapes the project");
  return path;
}

absl::StatusOr<std::filesystem::path>
PaletteCatalog::ResolveWritablePathForProject(const std::string& project_file,
                                              const std::string& catalog_file) {
  namespace fs = std::filesystem;
  const fs::path configured(catalog_file);
  if (project_file.empty() || catalog_file.empty() ||
      catalog_file.find('\0') != std::string::npos ||
      (!configured.is_absolute() &&
       (catalog_file.find('\\') != std::string::npos ||
        catalog_file.find(':') != std::string::npos))) {
    return absl::InvalidArgumentError(
        "Catalog requires a project-relative path");
  }
  for (const auto& part : configured) {
    if (part == "..") {
      return absl::InvalidArgumentError("Catalog path contains traversal");
    }
  }
  const auto root = CanonicalProjectRoot(project_file);
  if (!root.ok()) {
    return root.status();
  }
  const fs::path candidate =
      (configured.is_absolute() ? configured : (*root / configured))
          .lexically_normal();
  std::error_code ec;
  if (fs::exists(candidate, ec)) {
    const auto canonical = fs::canonical(candidate, ec);
    if (ec || fs::is_directory(canonical, ec)) {
      return absl::InvalidArgumentError("Palette catalog path is invalid");
    }
    if (!IsPathWithinRoot(*root, canonical)) {
      return absl::InvalidArgumentError("Catalog path escapes the project");
    }
    return canonical;
  }

  fs::path ancestor = candidate.parent_path();
  std::vector<fs::path> missing_parts;
  missing_parts.push_back(candidate.filename());
  while (!ancestor.empty() && !fs::exists(ancestor, ec)) {
    missing_parts.push_back(ancestor.filename());
    ancestor = ancestor.parent_path();
  }
  if (ancestor.empty()) {
    return absl::InvalidArgumentError("Catalog path escapes the project");
  }
  const auto canonical_ancestor = fs::canonical(ancestor, ec);
  if (ec || !IsPathWithinRoot(*root, canonical_ancestor)) {
    return absl::InvalidArgumentError("Catalog path escapes the project");
  }
  fs::path resolved = canonical_ancestor;
  for (auto it = missing_parts.rbegin(); it != missing_parts.rend(); ++it) {
    if (it->empty() || *it == "." || *it == "..") {
      return absl::InvalidArgumentError("Catalog path is invalid");
    }
    resolved /= *it;
  }
  return resolved;
}

absl::StatusOr<PaletteCatalog> PaletteCatalog::LoadForProject(
    const std::string& project_file, const std::string& catalog_file) {
  const auto path = ResolvePathForProject(project_file, catalog_file);
  if (!path.ok())
    return path.status();
  std::ifstream stream(*path, std::ios::binary);
  if (!stream)
    return absl::NotFoundError("Cannot read palette catalog");
  std::string text(kMaxBytes + 1, '\0');
  stream.read(text.data(), text.size());
  text.resize(static_cast<size_t>(stream.gcount()));
  if (stream.bad())
    return absl::DataLossError("Cannot read palette catalog");
  return Parse(text);
}

std::vector<const PaletteCatalogEntry*> PaletteCatalog::Filter(
    std::string_view query, std::string_view world,
    std::string_view use) const {
  std::vector<const PaletteCatalogEntry*> result;
  const auto needle = Lower(query);
  for (const auto& entry : entries_) {
    if (!world.empty() && entry.world != world)
      continue;
    if (!use.empty() && entry.use != use &&
        std::none_of(entry.usages.begin(), entry.usages.end(),
                     [&](const auto& usage) { return usage.use == use; }))
      continue;
    std::string text =
        absl::StrFormat("%s %s %s %d $%02x 0x%02x %s %s", entry.key, entry.name,
                        entry.group, entry.index, entry.index, entry.index,
                        entry.description, entry.provenance);
    for (const auto& [row, label] : entry.subpalette_labels) {
      text += absl::StrFormat(" row %d %s", row + 1, label);
    }
    for (const auto& usage : entry.usages)
      text += " " + usage.name + " " + usage.context + " " + usage.source;
    if (needle.empty() || Lower(text).find(needle) != std::string::npos)
      result.push_back(&entry);
  }
  return result;
}

const PaletteCatalogEntry* PaletteCatalog::FindEntry(std::string_view group,
                                                     int index) const {
  for (const auto& entry : entries_) {
    if (entry.group == group && entry.index == index) {
      return &entry;
    }
  }
  return nullptr;
}

bool PaletteCatalog::HasCustomPaletteLabel(std::string_view group,
                                           int index) const {
  const auto* entry = FindEntry(group, index);
  if (!entry || entry->name.empty()) {
    return false;
  }
  if (entry->provenance == kUserLabelProvenance &&
      entry->name == DefaultPaletteName(group, index)) {
    return false;
  }
  return true;
}

bool PaletteCatalog::HasCustomSubpaletteLabel(std::string_view group, int index,
                                              int row) const {
  const auto* entry = FindEntry(group, index);
  if (!entry) {
    return false;
  }
  const auto it = entry->subpalette_labels.find(row);
  return it != entry->subpalette_labels.end() && !it->second.empty();
}

std::string PaletteCatalog::GetPaletteLabel(std::string_view group,
                                            int index) const {
  if (const auto* entry = FindEntry(group, index);
      entry != nullptr && !entry->name.empty()) {
    return entry->name;
  }
  return DefaultPaletteName(group, index);
}

std::string PaletteCatalog::GetSubpaletteLabel(std::string_view group,
                                               int index, int row) const {
  if (const auto* entry = FindEntry(group, index)) {
    const auto it = entry->subpalette_labels.find(row);
    if (it != entry->subpalette_labels.end() && !it->second.empty()) {
      return it->second;
    }
  }
  return DefaultSubpaletteName(group, index, row);
}

std::string PaletteCatalog::FormatPaletteDisplayLabel(std::string_view group,
                                                      int index) const {
  return FormatPaletteLabel(this, group, index);
}

std::string PaletteCatalog::FormatSubpaletteDisplayLabel(std::string_view group,
                                                         int index,
                                                         int row) const {
  return FormatSubpaletteLabel(this, group, index, row);
}

std::string PaletteCatalog::ResolvePaletteLabel(const PaletteCatalog* catalog,
                                                std::string_view group,
                                                int index) {
  return catalog ? catalog->GetPaletteLabel(group, index)
                 : DefaultPaletteName(group, index);
}

std::string PaletteCatalog::ResolveSubpaletteLabel(
    const PaletteCatalog* catalog, std::string_view group, int index, int row) {
  return catalog ? catalog->GetSubpaletteLabel(group, index, row)
                 : DefaultSubpaletteName(group, index, row);
}

std::string PaletteCatalog::FormatPaletteLabel(const PaletteCatalog* catalog,
                                               std::string_view group,
                                               int index) {
  return absl::StrFormat("$%02X %s", index,
                         ResolvePaletteLabel(catalog, group, index));
}

std::string PaletteCatalog::FormatSubpaletteLabel(const PaletteCatalog* catalog,
                                                  std::string_view group,
                                                  int index, int row) {
  return absl::StrFormat("Row %d: %s", row + 1,
                         ResolveSubpaletteLabel(catalog, group, index, row));
}

std::string PaletteCatalog::DefaultGroupDisplayName(std::string_view group) {
  if (group == "ow_main")
    return "Overworld Main";
  if (group == "ow_aux")
    return "Overworld Auxiliary";
  if (group == "ow_animated")
    return "Overworld Animated";
  if (group == "ow_mini_map")
    return "Mini Map";
  if (group == "grass")
    return "Grass";
  if (group == "dungeon_main")
    return "Dungeon Main";
  if (group == "global_sprites")
    return "Global Sprites";
  if (group == "sprites_aux1")
    return "Sprites Aux 1";
  if (group == "sprites_aux2")
    return "Sprites Aux 2";
  if (group == "sprites_aux3")
    return "Sprites Aux 3";
  if (group == "armors")
    return "Armor / Link";
  if (group == "swords")
    return "Swords";
  if (group == "shields")
    return "Shields";
  if (group == "hud")
    return "HUD";
  if (group == "3d_object")
    return "3D Objects";
  return std::string(group);
}

int PaletteCatalog::DefaultSubpaletteCount(std::string_view group) {
  if (group == "ow_main")
    return 5;
  if (group == "ow_aux")
    return 3;
  if (group == "dungeon_main")
    return 6;
  if (group == "global_sprites")
    return 4;
  if (group == "hud")
    return 2;
  if (group == "ow_mini_map")
    return 8;
  return 1;
}

std::string PaletteCatalog::DefaultPaletteName(std::string_view group,
                                               int index) {
  if (index < 0) {
    return absl::StrFormat("%s (Invalid)", DefaultGroupDisplayName(group));
  }
  if (group == "ow_main") {
    static constexpr std::array<const char*, 6> kNames = {
        "Light World Main",    "Dark World Main",      "Death Mountain (LW)",
        "Death Mountain (DW)", "Lost Woods / Special", "Overworld Main $05",
    };
    if (index < static_cast<int>(kNames.size())) {
      return kNames[index];
    }
    return absl::StrFormat("Overworld Main $%02X", index);
  }
  if (group == "ow_aux") {
    if (index == 0x00)
      return "Light World Aux $00 (Default)";
    if (index == 0x07)
      return "Death Mountain Aux $07 (LW)";
    if (index >= 0x01 && index <= 0x0F) {
      return absl::StrFormat("Light World Aux $%02X", index);
    }
    if (index == 0x10)
      return "Dark World Aux $10 (Default)";
    if (index == 0x11)
      return "Dark World Aux $11";
    if (index == 0x12 || index == 0x13) {
      return absl::StrFormat("Death Mountain Aux $%02X (DW)", index);
    }
    return absl::StrFormat("Overworld Aux $%02X", index);
  }
  if (group == "ow_animated") {
    switch (index) {
      case 0x03:
        return "Special / Woods Animated $03";
      case 0x04:
        return "DW Death Mountain Animated $04";
      case 0x05:
        return "LW Death Mountain Animated $05";
      case 0x06:
        return "Dark World Water Animated $06";
      case 0x07:
        return "Light World Water Animated $07";
      default:
        return absl::StrFormat("Overworld Animated $%02X", index);
    }
  }
  if (group == "dungeon_main") {
    static constexpr std::array<const char*, 20> kNames = {
        "Sewers",
        "Hyrule Castle",
        "Eastern Palace",
        "Desert Palace",
        "Agahnim's Tower",
        "Swamp Palace",
        "Palace of Darkness",
        "Misery Mire",
        "Skull Woods",
        "Ice Palace",
        "Tower of Hera",
        "Thieves' Town",
        "Turtle Rock",
        "Ganon's Tower",
        "Generic 1",
        "Generic 2",
        "Generic 3",
        "Generic 4",
        "Generic 5",
        "Generic 6",
    };
    if (index < static_cast<int>(kNames.size())) {
      return kNames[index];
    }
    return absl::StrFormat("Dungeon Main $%02X", index);
  }
  if (group == "global_sprites") {
    if (index == 0)
      return "Global Sprites (Light World)";
    if (index == 1)
      return "Global Sprites (Dark World)";
    return absl::StrFormat("Global Sprites $%02X", index);
  }
  if (group == "sprites_aux1") {
    return absl::StrFormat("Sprites Aux 1 ($%02X)", index);
  }
  if (group == "sprites_aux2") {
    return absl::StrFormat("Sprites Aux 2 ($%02X)", index);
  }
  if (group == "sprites_aux3") {
    return absl::StrFormat("Sprites Aux 3 ($%02X)", index);
  }
  if (group == "armors") {
    static constexpr std::array<const char*, 5> kNames = {
        "Green Mail", "Blue Mail", "Red Mail", "Bunny", "Electrocuted",
    };
    if (index < static_cast<int>(kNames.size())) {
      return kNames[index];
    }
    return absl::StrFormat("Armor $%02X", index);
  }
  if (group == "swords") {
    static constexpr std::array<const char*, 4> kNames = {
        "Fighter Sword",
        "Master Sword",
        "Tempered Sword",
        "Golden Sword",
    };
    if (index < static_cast<int>(kNames.size())) {
      return kNames[index];
    }
    return absl::StrFormat("Sword $%02X", index);
  }
  if (group == "shields") {
    static constexpr std::array<const char*, 3> kNames = {
        "Fighter Shield",
        "Fire Shield",
        "Mirror Shield",
    };
    if (index < static_cast<int>(kNames.size())) {
      return kNames[index];
    }
    return absl::StrFormat("Shield $%02X", index);
  }
  if (group == "hud") {
    if (index == 0)
      return "HUD Main";
    if (index == 1)
      return "HUD Alternate";
    return absl::StrFormat("HUD $%02X", index);
  }
  if (group == "grass") {
    if (index == 0)
      return "Grass Colors (LW / DW / Special)";
    if (index == 1)
      return "Dark World Grass";
    if (index == 2)
      return "Special Grass";
    return absl::StrFormat("Grass $%02X", index);
  }
  if (group == "3d_object") {
    if (index == 0)
      return "Triforce";
    if (index == 1)
      return "Crystal";
    return absl::StrFormat("3D Object $%02X", index);
  }
  if (group == "ow_mini_map") {
    if (index == 0)
      return "Light World Mini-Map";
    if (index == 1)
      return "Dark World Mini-Map";
    return absl::StrFormat("Mini-Map $%02X", index);
  }
  return absl::StrFormat("%s $%02X", DefaultGroupDisplayName(group), index);
}

std::string PaletteCatalog::DefaultSubpaletteName(std::string_view group,
                                                  int index, int row) {
  (void)index;
  if (row < 0) {
    return "Subpalette";
  }
  if (group == "ow_main") {
    static constexpr std::array<const char*, 5> kRows = {
        "BG2 Terrain & Cliffs",      "BG3 Ground & Water",  "BG4 Trees & Signs",
        "BG5 Light Rocks & Accents", "BG6 Grass & Foliage",
    };
    if (row < static_cast<int>(kRows.size())) {
      return kRows[row];
    }
  } else if (group == "ow_aux") {
    static constexpr std::array<const char*, 3> kRows = {
        "Aux Bank 0 (Details / Roofs)",
        "Aux Bank 1 (Walls / Props)",
        "Aux Bank 2 (Accents / Trim)",
    };
    if (row < static_cast<int>(kRows.size())) {
      return kRows[row];
    }
  } else if (group == "ow_animated") {
    if (row == 0)
      return "CGRAM Row 7 (Water / Lava / Glow)";
  } else if (group == "dungeon_main") {
    static constexpr std::array<const char*, 6> kRows = {
        "CGRAM Row 2 (Floors & Trim)",
        "CGRAM Row 3 (Upper Walls)",
        "CGRAM Row 4 (Lower Walls & Doors)",
        "CGRAM Row 5 (Pillars & Statues)",
        "CGRAM Row 6 (Chests & Props)",
        "CGRAM Row 7 (Water / Lava / Accents)",
    };
    if (row < static_cast<int>(kRows.size())) {
      return kRows[row];
    }
  } else if (group == "global_sprites") {
    static constexpr std::array<const char*, 4> kRows = {
        "OBJ1 (Drops, Hearts & Effects)",
        "OBJ2 (Blue / Soldiers & NPCs)",
        "OBJ3 (Red / Gold & Bosses)",
        "OBJ4 (Green / Followers & Guards)",
    };
    if (row < static_cast<int>(kRows.size())) {
      return kRows[row];
    }
  } else if (group == "sprites_aux1") {
    if (row == 0)
      return "OBJ0 Half-Row (C1-C7)";
  } else if (group == "sprites_aux2" || group == "sprites_aux3") {
    if (row == 0)
      return "OBJ5/6 Half-Row (C1-C7)";
  } else if (group == "armors") {
    if (row == 0)
      return "OBJ7 Link & Tunic (C1-C15)";
  } else if (group == "swords") {
    if (row == 0)
      return "OBJ5 Sword Blade (C9-C11)";
  } else if (group == "shields") {
    if (row == 0)
      return "OBJ5 Shield (C12-C15)";
  } else if (group == "hud") {
    if (row == 0)
      return "HUD Row 0 (Hearts, Meters & Frames)";
    if (row == 1)
      return "HUD Row 1 (Item Icons & Text)";
  } else if (group == "grass") {
    if (row == 0)
      return "Grass Colors (LW / DW / Special)";
  } else if (group == "3d_object") {
    if (row == 0)
      return "3D Object Bank (C0-C7)";
  } else if (group == "ow_mini_map") {
    if (row < 8) {
      return absl::StrFormat("Mini-Map Bank %d (CGRAM Row %d)", row, row);
    }
  }
  return absl::StrFormat("Subpalette %d", row + 1);
}

absl::Status PaletteCatalog::SetPaletteLabel(std::string_view group, int index,
                                             std::string_view label) {
  const auto valid_target = ValidateGroupAndIndex(group, index);
  if (!valid_target.ok()) {
    return valid_target;
  }
  std::string trimmed;
  const auto valid_text = ValidateLabelText(label, &trimmed);
  if (!valid_text.ok()) {
    return valid_text;
  }

  auto it = std::find_if(entries_.begin(), entries_.end(),
                         [&](const PaletteCatalogEntry& e) {
                           return e.group == group && e.index == index;
                         });
  if (trimmed.empty()) {
    if (it != entries_.end()) {
      it->name = DefaultPaletteName(group, index);
      if (ShouldPruneAutoEntry(*it)) {
        entries_.erase(it);
      }
    }
    return absl::OkStatus();
  }

  if (it == entries_.end()) {
    PaletteCatalogEntry entry;
    entry.key = BuildUniqueKey(entries_, game_id_, group, index);
    entry.name = std::move(trimmed);
    entry.group = std::string(group);
    entry.index = index;
    entry.world = DefaultWorldForPalette(group, index);
    entry.use = DefaultUseForGroup(group);
    const auto* meta = zelda3::GetPaletteGroupMetadata(entry.group.c_str());
    entry.description =
        (meta && meta->description && meta->description[0] != '\0')
            ? std::string(meta->description)
            : absl::StrFormat("%s palette %d", DefaultGroupDisplayName(group),
                              index);
    entry.provenance = kUserLabelProvenance;
    entry.ownership = "rom";
    entries_.push_back(std::move(entry));
  } else {
    it->name = std::move(trimmed);
    if (ShouldPruneAutoEntry(*it)) {
      entries_.erase(it);
    }
  }
  return absl::OkStatus();
}

absl::Status PaletteCatalog::ClearPaletteLabel(std::string_view group,
                                               int index) {
  return SetPaletteLabel(group, index, "");
}

absl::Status PaletteCatalog::SetSubpaletteLabel(std::string_view group,
                                                int index, int row,
                                                std::string_view label) {
  const auto valid_target = ValidateGroupAndIndex(group, index);
  if (!valid_target.ok()) {
    return valid_target;
  }
  if (row < 0 || row >= kMaxSubpaletteRows) {
    return absl::InvalidArgumentError(
        "Subpalette row index outside supported range 0..63");
  }
  std::string trimmed;
  const auto valid_text = ValidateLabelText(label, &trimmed);
  if (!valid_text.ok()) {
    return valid_text;
  }

  auto it = std::find_if(entries_.begin(), entries_.end(),
                         [&](const PaletteCatalogEntry& e) {
                           return e.group == group && e.index == index;
                         });
  if (trimmed.empty()) {
    if (it != entries_.end()) {
      it->subpalette_labels.erase(row);
      if (ShouldPruneAutoEntry(*it)) {
        entries_.erase(it);
      }
    }
    return absl::OkStatus();
  }

  if (it == entries_.end()) {
    PaletteCatalogEntry entry;
    entry.key = BuildUniqueKey(entries_, game_id_, group, index);
    entry.name = DefaultPaletteName(group, index);
    entry.group = std::string(group);
    entry.index = index;
    entry.world = DefaultWorldForPalette(group, index);
    entry.use = DefaultUseForGroup(group);
    const auto* meta = zelda3::GetPaletteGroupMetadata(entry.group.c_str());
    entry.description =
        (meta && meta->description && meta->description[0] != '\0')
            ? std::string(meta->description)
            : absl::StrFormat("%s palette %d", DefaultGroupDisplayName(group),
                              index);
    entry.provenance = kUserLabelProvenance;
    entry.ownership = "rom";
    entry.subpalette_labels[row] = std::move(trimmed);
    entries_.push_back(std::move(entry));
  } else {
    it->subpalette_labels[row] = std::move(trimmed);
  }
  return absl::OkStatus();
}

absl::Status PaletteCatalog::ClearSubpaletteLabel(std::string_view group,
                                                  int index, int row) {
  return SetSubpaletteLabel(group, index, row, "");
}

std::string PaletteCatalog::Serialize() const {
  json entries_json = json::array();
  for (const auto& entry : entries_) {
    json usages_json = json::array();
    for (const auto& usage : entry.usages) {
      json usage_obj = {
          {"name", usage.name},     {"context", usage.context},
          {"use", usage.use},       {"obj_row", usage.obj_row},
          {"source", usage.source},
      };
      if (!usage.sprite_sheets.empty() || usage.sheets.empty()) {
        usage_obj["sprite_sheets"] = usage.sprite_sheets;
      }
      if (!usage.sheets.empty()) {
        usage_obj["sheets"] = usage.sheets;
      }
      usages_json.push_back(std::move(usage_obj));
    }

    json entry_obj = {
        {"key", entry.key},
        {"name", entry.name},
        {"group", entry.group},
        {"index", entry.index},
        {"world", entry.world},
        {"use", entry.use},
        {"description", entry.description},
        {"provenance", entry.provenance},
        {"ownership", entry.ownership},
        {"usages", std::move(usages_json)},
    };
    if (!entry.subpalette_labels.empty()) {
      json sub_obj = json::object();
      for (const auto& [row, label] : entry.subpalette_labels) {
        if (row >= 0 && row < kMaxSubpaletteRows && !label.empty()) {
          sub_obj[std::to_string(row)] = label;
        }
      }
      if (!sub_obj.empty()) {
        entry_obj["subpalette_labels"] = std::move(sub_obj);
      }
    }
    entries_json.push_back(std::move(entry_obj));
  }

  const std::string effective_game_id = game_id_.empty() ? "yaze" : game_id_;
  json doc = {
      {"schema_version", 1},
      {"game_id", effective_game_id},
      {"entries", std::move(entries_json)},
  };
  return doc.dump(2) + "\n";
}

absl::Status PaletteCatalog::SaveToFile(
    const std::filesystem::path& path) const {
  if (path.empty()) {
    return absl::InvalidArgumentError("Palette catalog path is required");
  }
  const std::string text = Serialize();
  if (text.size() > kMaxBytes) {
    return absl::ResourceExhaustedError("Palette catalog exceeds 1 MiB");
  }
  std::error_code ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot create palette catalog directory %s: %s",
                          path.parent_path().string(), ec.message()));
    }
  }
  return project::WriteProjectFileAtomically(path.string(), text,
                                             /*replace_existing=*/true);
}

absl::Status PaletteCatalog::SaveForProject(
    const std::string& project_file, const std::string& catalog_file) const {
  const auto target = ResolveWritablePathForProject(project_file, catalog_file);
  if (!target.ok()) {
    return target.status();
  }
  const auto root = CanonicalProjectRoot(project_file);
  if (!root.ok()) {
    return root.status();
  }
  std::error_code ec;
  if (!target->parent_path().empty()) {
    std::filesystem::create_directories(target->parent_path(), ec);
    if (ec) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot create palette catalog directory %s: %s",
                          target->parent_path().string(), ec.message()));
    }
    const auto canonical_parent =
        std::filesystem::canonical(target->parent_path(), ec);
    if (ec || !IsPathWithinRoot(*root, canonical_parent)) {
      return absl::InvalidArgumentError("Catalog path escapes the project");
    }
  }
  return SaveToFile(*target);
}

}  // namespace yaze::core
