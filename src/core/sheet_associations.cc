#include "core/sheet_associations.h"

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "core/project.h"
#include "nlohmann/json.hpp"

namespace yaze::core {
namespace {

using Json = nlohmann::json;

std::string TrimAscii(std::string_view text) {
  size_t begin = 0;
  while (begin < text.size() &&
         std::isspace(static_cast<unsigned char>(text[begin]))) {
    ++begin;
  }
  size_t end = text.size();
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(text[end - 1]))) {
    --end;
  }
  return std::string(text.substr(begin, end - begin));
}

bool HasWindowsDrivePrefix(std::string_view rel_path) {
  return rel_path.size() >= 2 &&
         std::isalpha(static_cast<unsigned char>(rel_path[0])) &&
         rel_path[1] == ':';
}

bool IsPathContainedInRoot(const std::filesystem::path& candidate,
                           const std::filesystem::path& root) {
  std::error_code ec;
  std::filesystem::path norm_root = root.lexically_normal();
  std::filesystem::path norm_cand = candidate.lexically_normal();

  if (std::filesystem::exists(norm_root, ec) &&
      std::filesystem::exists(norm_cand, ec)) {
    std::filesystem::path canon_root =
        std::filesystem::weakly_canonical(norm_root, ec);
    if (!ec) {
      std::filesystem::path canon_cand =
          std::filesystem::weakly_canonical(norm_cand, ec);
      if (!ec) {
        norm_root = canon_root;
        norm_cand = canon_cand;
      }
    }
  }

  std::filesystem::path rel = norm_cand.lexically_relative(norm_root);
  if (rel.empty() || rel.is_absolute()) {
    return false;
  }
  for (const auto& part : rel) {
    if (part == "..") {
      return false;
    }
  }
  return true;
}

absl::StatusOr<int> ParseIdFromJson(const Json& node, int max_value,
                                    std::string_view field_name) {
  if (node.is_number_integer() || node.is_number_unsigned()) {
    if (node.is_boolean()) {
      return absl::InvalidArgumentError(
          absl::StrCat("Expected integer or hex ID for '", field_name, "'"));
    }
    const int64_t val = node.get<int64_t>();
    if (val < 0 || val > max_value) {
      return absl::InvalidArgumentError(
          absl::StrFormat("ID %lld out of range [0..0x%X] for '%s'",
                          static_cast<long long>(val), max_value, field_name));
    }
    return static_cast<int>(val);
  }
  if (node.is_string()) {
    return ParseAssociationIdString(node.get<std::string>(), max_value);
  }
  return absl::InvalidArgumentError(
      absl::StrCat("Expected integer or hex ID string for '", field_name, "'"));
}

std::string OptionalStringField(const Json& obj, const char* key) {
  auto it = obj.find(key);
  if (it != obj.end() && it->is_string()) {
    return it->get<std::string>();
  }
  return {};
}

absl::StatusOr<int> OptionalIntField(const Json& obj, const char* key,
                                     int default_value, int min_value,
                                     int max_value) {
  auto it = obj.find(key);
  if (it == obj.end() || it->is_null()) {
    return default_value;
  }
  if (!it->is_number_integer() && !it->is_number_unsigned()) {
    if (it->is_string()) {
      auto parsed = ParseAssociationIdString(it->get<std::string>(), max_value);
      if (!parsed.ok()) {
        return parsed.status();
      }
      if (*parsed < min_value) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Value %d out of range for '%s'", *parsed, key));
      }
      return *parsed;
    }
    return absl::InvalidArgumentError(
        absl::StrCat("Expected integer for '", key, "'"));
  }
  const int64_t val = it->get<int64_t>();
  if (val < min_value || val > max_value) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Value %lld out of range for '%s'", static_cast<long long>(val), key));
  }
  return static_cast<int>(val);
}

absl::StatusOr<std::vector<AssociationLink>> ParseLinksArray(
    const Json& arr, int max_value, std::string_view field_name) {
  if (!arr.is_array()) {
    return absl::InvalidArgumentError(
        absl::StrCat("Expected array for '", field_name, "'"));
  }
  std::vector<AssociationLink> out;
  out.reserve(arr.size());
  for (const auto& item : arr) {
    AssociationLink link;
    if (item.is_object()) {
      if (item.contains("id") && !item.at("id").is_null()) {
        auto id_or = ParseIdFromJson(item.at("id"), max_value, "id");
        if (!id_or.ok()) {
          return id_or.status();
        }
        link.id = *id_or;
      } else if (item.contains("hex") && !item.at("hex").is_null()) {
        auto id_or = ParseIdFromJson(item.at("hex"), max_value, "hex");
        if (!id_or.ok()) {
          return id_or.status();
        }
        link.id = *id_or;
      } else {
        return absl::InvalidArgumentError(absl::StrCat(
            "Association object in '", field_name, "' requires 'id' or 'hex'"));
      }
      link.hex = OptionalStringField(item, "hex");
      if (link.hex.empty()) {
        link.hex = FormatAssociationHexId(link.id);
      }
      link.name = OptionalStringField(item, "name");
      if (link.name.empty()) {
        link.name = OptionalStringField(item, "label");
      }
    } else {
      auto id_or = ParseIdFromJson(item, max_value, field_name);
      if (!id_or.ok()) {
        return id_or.status();
      }
      link.id = *id_or;
      link.hex = FormatAssociationHexId(link.id);
    }
    out.push_back(std::move(link));
  }
  return out;
}

absl::StatusOr<std::vector<std::string>> ParseTargetsArray(
    const Json& arr, std::string_view field_name) {
  if (!arr.is_array()) {
    return absl::InvalidArgumentError(
        absl::StrCat("Expected array for '", field_name, "'"));
  }
  std::vector<std::string> out;
  out.reserve(arr.size());
  for (const auto& item : arr) {
    if (!item.is_string()) {
      return absl::InvalidArgumentError(
          absl::StrCat("Expected string element in '", field_name, "'"));
    }
    std::string trimmed = TrimAscii(item.get<std::string>());
    if (!trimmed.empty()) {
      out.push_back(std::move(trimmed));
    }
  }
  return out;
}

absl::StatusOr<SheetPaletteRef> ParseDefaultPalette(
    const Json& node, const std::filesystem::path& code_root) {
  SheetPaletteRef ref;
  if (node.is_string()) {
    ref.pal_file = TrimAscii(node.get<std::string>());
    if (ref.pal_file.empty()) {
      return absl::InvalidArgumentError("default_palette path cannot be empty");
    }
    auto path_status = ValidateAssociationRelativePath(ref.pal_file, code_root);
    if (!path_status.ok()) {
      return path_status;
    }
    return ref;
  }
  if (!node.is_object()) {
    return absl::InvalidArgumentError("default_palette must be a JSON object");
  }

  ref.group = OptionalStringField(node, "group");
  ref.label = OptionalStringField(node, "label");
  ref.pal_file = TrimAscii(OptionalStringField(node, "pal_file"));

  const char* index_key = node.contains("index") ? "index" : "palette";
  auto index_or = OptionalIntField(node, index_key, 0, 0, 0xFFFF);
  if (!index_or.ok()) {
    return index_or.status();
  }
  ref.index = *index_or;

  auto row_or = OptionalIntField(node, "row", 0, 0, 0xFF);
  if (!row_or.ok()) {
    return row_or.status();
  }
  ref.row = *row_or;

  auto half_or = OptionalIntField(node, "half_offset", 0, 0, 15);
  if (!half_or.ok()) {
    return half_or.status();
  }
  ref.half_offset = *half_or;

  if (!ref.pal_file.empty()) {
    auto path_status = ValidateAssociationRelativePath(ref.pal_file, code_root);
    if (!path_status.ok()) {
      return path_status;
    }
  }
  if (ref.group.empty() && ref.pal_file.empty()) {
    return absl::InvalidArgumentError(
        "default_palette requires either 'group' or 'pal_file'");
  }
  return ref;
}

absl::StatusOr<SheetAssociationEntry> ParseEntryObject(
    const Json& obj, std::optional<uint16_t> key_sheet_id,
    const std::filesystem::path& code_root) {
  if (!obj.is_object()) {
    return absl::InvalidArgumentError(
        "Sheet association entry must be a JSON object");
  }

  SheetAssociationEntry entry;
  if (obj.contains("sheet_id") && !obj.at("sheet_id").is_null()) {
    auto id_or = ParseIdFromJson(obj.at("sheet_id"), 0xFFFF, "sheet_id");
    if (!id_or.ok()) {
      return id_or.status();
    }
    entry.sheet_id = static_cast<uint16_t>(*id_or);
  } else if (obj.contains("sheet") && !obj.at("sheet").is_null()) {
    auto id_or = ParseIdFromJson(obj.at("sheet"), 0xFFFF, "sheet");
    if (!id_or.ok()) {
      return id_or.status();
    }
    entry.sheet_id = static_cast<uint16_t>(*id_or);
  } else if (obj.contains("id") && !obj.at("id").is_null()) {
    auto id_or = ParseIdFromJson(obj.at("id"), 0xFFFF, "id");
    if (!id_or.ok()) {
      return id_or.status();
    }
    entry.sheet_id = static_cast<uint16_t>(*id_or);
  } else if (key_sheet_id.has_value()) {
    entry.sheet_id = *key_sheet_id;
  } else {
    return absl::InvalidArgumentError(
        "Sheet association entry missing 'sheet_id'");
  }

  entry.label = OptionalStringField(obj, "label");
  if (entry.label.empty()) {
    entry.label = OptionalStringField(obj, "name");
  }
  entry.kind = OptionalStringField(obj, "kind");
  entry.source_file = TrimAscii(OptionalStringField(obj, "source_file"));
  if (!entry.source_file.empty()) {
    auto path_status =
        ValidateAssociationRelativePath(entry.source_file, code_root);
    if (!path_status.ok()) {
      return path_status;
    }
  }

  if (obj.contains("default_palette") && !obj.at("default_palette").is_null()) {
    auto pal_or = ParseDefaultPalette(obj.at("default_palette"), code_root);
    if (!pal_or.ok()) {
      return pal_or.status();
    }
    entry.default_palette = std::move(*pal_or);
  }

  const char* maps_key = obj.contains("linked_maps") ? "linked_maps" : "maps";
  if (obj.contains(maps_key) && !obj.at(maps_key).is_null()) {
    auto links_or = ParseLinksArray(obj.at(maps_key), 0xFFFF, maps_key);
    if (!links_or.ok()) {
      return links_or.status();
    }
    entry.linked_maps = std::move(*links_or);
  }

  const char* rooms_key =
      obj.contains("linked_rooms") ? "linked_rooms" : "rooms";
  if (obj.contains(rooms_key) && !obj.at(rooms_key).is_null()) {
    auto links_or = ParseLinksArray(obj.at(rooms_key), 0xFFFF, rooms_key);
    if (!links_or.ok()) {
      return links_or.status();
    }
    entry.linked_rooms = std::move(*links_or);
  }

  const char* sprites_key =
      obj.contains("linked_sprites") ? "linked_sprites" : "sprites";
  if (obj.contains(sprites_key) && !obj.at(sprites_key).is_null()) {
    auto links_or = ParseLinksArray(obj.at(sprites_key), 0xFFFF, sprites_key);
    if (!links_or.ok()) {
      return links_or.status();
    }
    entry.linked_sprites = std::move(*links_or);
  }

  if (obj.contains("planning_targets") &&
      !obj.at("planning_targets").is_null()) {
    auto targets_or =
        ParseTargetsArray(obj.at("planning_targets"), "planning_targets");
    if (!targets_or.ok()) {
      return targets_or.status();
    }
    entry.planning_targets = std::move(*targets_or);
  }

  return entry;
}

}  // namespace

absl::StatusOr<int> ParseAssociationIdString(std::string_view text,
                                             int max_value) {
  std::string trimmed = TrimAscii(text);
  if (trimmed.empty()) {
    return absl::InvalidArgumentError("Association ID string cannot be empty");
  }

  int base = 10;
  std::string_view digits = trimmed;
  if (digits.front() == '$') {
    base = 16;
    digits.remove_prefix(1);
  } else if (digits.size() > 2 && digits[0] == '0' &&
             (digits[1] == 'x' || digits[1] == 'X')) {
    base = 16;
    digits.remove_prefix(2);
  }

  if (digits.empty()) {
    return absl::InvalidArgumentError(
        absl::StrCat("Invalid association ID string '", trimmed, "'"));
  }
  for (char c : digits) {
    const unsigned char uc = static_cast<unsigned char>(c);
    const bool valid = base == 16 ? std::isxdigit(uc) : std::isdigit(uc);
    if (!valid) {
      return absl::InvalidArgumentError(
          absl::StrCat("Invalid association ID string '", trimmed, "'"));
    }
  }

  std::string buf(digits);
  char* end_ptr = nullptr;
  const unsigned long parsed = std::strtoul(buf.c_str(), &end_ptr, base);
  if (end_ptr == buf.c_str() || *end_ptr != '\0' ||
      parsed > static_cast<unsigned long>(max_value)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Association ID '%s' out of range [0..0x%X]", trimmed, max_value));
  }
  return static_cast<int>(parsed);
}

std::string FormatAssociationHexId(int id) {
  if (id < 0) {
    return {};
  }
  return absl::StrFormat("0x%02X", id);
}

absl::StatusOr<std::vector<AssociationLink>> ParseAssociationLinksJsonText(
    std::string_view json_text, int max_value) {
  Json arr = Json::parse(json_text.begin(), json_text.end(), nullptr, false);
  if (arr.is_discarded()) {
    return absl::InvalidArgumentError("Malformed JSON in association links");
  }
  return ParseLinksArray(arr, max_value, "links");
}

absl::StatusOr<std::vector<std::string>> ParsePlanningTargetsJsonText(
    std::string_view json_text) {
  Json arr = Json::parse(json_text.begin(), json_text.end(), nullptr, false);
  if (arr.is_discarded()) {
    return absl::InvalidArgumentError("Malformed JSON in planning_targets");
  }
  return ParseTargetsArray(arr, "planning_targets");
}

absl::StatusOr<CustomGfxAssociations> ParseCustomGfxAssociationsJsonText(
    std::string_view json_text) {
  Json obj = Json::parse(json_text.begin(), json_text.end(), nullptr, false);
  if (obj.is_discarded() || !obj.is_object()) {
    return absl::InvalidArgumentError("'associations' must be a JSON object");
  }

  CustomGfxAssociations result;
  if (obj.contains("maps") && !obj.at("maps").is_null()) {
    auto maps_or = ParseLinksArray(obj.at("maps"), 0xFFFF, "maps");
    if (!maps_or.ok()) {
      return maps_or.status();
    }
    result.maps = std::move(*maps_or);
  }
  if (obj.contains("rooms") && !obj.at("rooms").is_null()) {
    auto rooms_or = ParseLinksArray(obj.at("rooms"), 0xFFFF, "rooms");
    if (!rooms_or.ok()) {
      return rooms_or.status();
    }
    result.rooms = std::move(*rooms_or);
  }
  if (obj.contains("sprites") && !obj.at("sprites").is_null()) {
    auto sprites_or = ParseLinksArray(obj.at("sprites"), 0xFFFF, "sprites");
    if (!sprites_or.ok()) {
      return sprites_or.status();
    }
    result.sprites = std::move(*sprites_or);
  }
  if (obj.contains("sheets") && !obj.at("sheets").is_null()) {
    auto sheets_or = ParseLinksArray(obj.at("sheets"), 0xFFFF, "sheets");
    if (!sheets_or.ok()) {
      return sheets_or.status();
    }
    result.sheets = std::move(*sheets_or);
  }
  if (obj.contains("planning_targets") &&
      !obj.at("planning_targets").is_null()) {
    auto targets_or =
        ParseTargetsArray(obj.at("planning_targets"), "planning_targets");
    if (!targets_or.ok()) {
      return targets_or.status();
    }
    result.planning_targets = std::move(*targets_or);
  }
  return result;
}

absl::Status ValidateAssociationRelativePath(
    std::string_view rel_path, const std::filesystem::path& code_root) {
  if (rel_path.empty()) {
    return absl::InvalidArgumentError("Association asset path cannot be empty");
  }
  if (rel_path.front() == '/' || rel_path.front() == '\\' ||
      HasWindowsDrivePrefix(rel_path)) {
    return absl::InvalidArgumentError(absl::StrCat(
        "Association asset path must be relative: '", rel_path, "'"));
  }

  std::string normalized_str(rel_path);
  for (char& ch : normalized_str) {
    if (ch == '\\') {
      ch = '/';
    }
  }
  std::filesystem::path rel(normalized_str);
  if (rel.is_absolute()) {
    return absl::InvalidArgumentError(absl::StrCat(
        "Association asset path must be relative: '", rel_path, "'"));
  }
  for (const auto& part : rel) {
    if (part == "..") {
      return absl::InvalidArgumentError(absl::StrCat(
          "Association asset path must not traverse upward: '", rel_path, "'"));
    }
  }

  if (!code_root.empty() &&
      !IsPathContainedInRoot(code_root / rel, code_root)) {
    return absl::InvalidArgumentError(absl::StrCat(
        "Association asset path escapes code root: '", rel_path, "'"));
  }
  return absl::OkStatus();
}

std::filesystem::path ResolveAssociationAssetPath(
    const std::filesystem::path& code_root, std::string_view rel_path) {
  if (code_root.empty() ||
      !ValidateAssociationRelativePath(rel_path, code_root).ok()) {
    return {};
  }
  std::string normalized_str(rel_path);
  for (char& ch : normalized_str) {
    if (ch == '\\') {
      ch = '/';
    }
  }
  return (code_root / std::filesystem::path(normalized_str)).lexically_normal();
}

namespace {

std::filesystem::path ProjectRootDir(const project::YazeProject& project) {
  if (project.filepath.empty()) {
    return {};
  }
  return std::filesystem::path(project.filepath)
      .parent_path()
      .lexically_normal();
}

std::filesystem::path ProjectCodeRootDir(const project::YazeProject& project) {
  if (!project.code_folder.empty()) {
    const std::string resolved = project.GetAbsolutePath(project.code_folder);
    if (!resolved.empty()) {
      return std::filesystem::path(resolved).lexically_normal();
    }
  }
  return ProjectRootDir(project);
}

}  // namespace

absl::StatusOr<std::filesystem::path> SheetAssociations::ResolvePathForProject(
    const project::YazeProject& project) {
  const std::string& configured =
      project.graphics_sheets.sheet_associations_file;
  const std::filesystem::path project_root = ProjectRootDir(project);
  const std::filesystem::path code_root = ProjectCodeRootDir(project);

  if (!configured.empty()) {
    const std::filesystem::path configured_path(configured);
    std::filesystem::path resolved;
    if (configured_path.is_absolute()) {
      resolved = configured_path.lexically_normal();
    } else if (!project_root.empty() &&
               ValidateAssociationRelativePath(configured, project_root).ok()) {
      resolved =
          (project_root / std::filesystem::path(configured)).lexically_normal();
      if (!std::filesystem::exists(resolved) && !code_root.empty() &&
          ValidateAssociationRelativePath(configured, code_root).ok()) {
        const std::filesystem::path code_cand =
            (code_root / std::filesystem::path(configured)).lexically_normal();
        if (std::filesystem::exists(code_cand)) {
          resolved = code_cand;
        }
      }
    } else if (!code_root.empty()) {
      auto code_rel = ValidateAssociationRelativePath(configured, code_root);
      if (!code_rel.ok()) {
        return code_rel;
      }
      resolved =
          (code_root / std::filesystem::path(configured)).lexically_normal();
    } else {
      return ValidateAssociationRelativePath(configured, project_root);
    }
    return resolved;
  }

  if (code_root.empty()) {
    return std::filesystem::path{};
  }
  const std::filesystem::path auto_path =
      (code_root / kDefaultRelativePath).lexically_normal();
  std::error_code ec;
  if (std::filesystem::exists(auto_path, ec) &&
      std::filesystem::is_regular_file(auto_path, ec)) {
    return auto_path;
  }
  return std::filesystem::path{};
}

absl::StatusOr<SheetAssociations> SheetAssociations::Parse(
    std::string_view json_text, const std::filesystem::path& code_root) {
  Json root = Json::parse(json_text.begin(), json_text.end(), nullptr, false);
  if (root.is_discarded()) {
    return absl::InvalidArgumentError(
        "Malformed JSON in sheet associations file");
  }

  SheetAssociations result;
  result.code_root_ = code_root;

  auto append_entry = [&](SheetAssociationEntry entry) -> absl::Status {
    if (result.index_by_sheet_.contains(entry.sheet_id)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Duplicate sheet_id 0x%02X in sheet associations", entry.sheet_id));
    }
    result.index_by_sheet_[entry.sheet_id] = result.entries_.size();
    result.entries_.push_back(std::move(entry));
    return absl::OkStatus();
  };

  const Json* array_node = nullptr;
  if (root.is_array()) {
    array_node = &root;
  } else if (root.is_object()) {
    for (const char* key : {"sheets", "entries", "associations"}) {
      auto it = root.find(key);
      if (it != root.end() && it->is_array()) {
        array_node = &(*it);
        break;
      }
    }
  } else {
    return absl::InvalidArgumentError(
        "Sheet associations root must be a JSON object or array");
  }

  if (array_node != nullptr) {
    for (const auto& item : *array_node) {
      auto entry_or = ParseEntryObject(item, std::nullopt, code_root);
      if (!entry_or.ok()) {
        return entry_or.status();
      }
      auto status = append_entry(std::move(*entry_or));
      if (!status.ok()) {
        return status;
      }
    }
    return result;
  }

  // Object-keyed fallback: keys that parse as sheet IDs map to entry objects.
  for (auto it = root.begin(); it != root.end(); ++it) {
    if (!it.value().is_object()) {
      continue;  // Ignore metadata fields like version/schema/notes.
    }
    auto id_or = ParseAssociationIdString(it.key(), 0xFFFF);
    if (!id_or.ok()) {
      continue;
    }
    auto entry_or =
        ParseEntryObject(it.value(), static_cast<uint16_t>(*id_or), code_root);
    if (!entry_or.ok()) {
      return entry_or.status();
    }
    auto status = append_entry(std::move(*entry_or));
    if (!status.ok()) {
      return status;
    }
  }

  return result;
}

absl::StatusOr<SheetAssociations> SheetAssociations::Load(
    const project::YazeProject& project) {
  auto path_or = ResolvePathForProject(project);
  if (!path_or.ok()) {
    return path_or.status();
  }

  const std::filesystem::path code_root = ProjectCodeRootDir(project);

  if (path_or->empty()) {
    SheetAssociations empty_associations;
    empty_associations.code_root_ = code_root;
    return empty_associations;
  }

  std::ifstream file(*path_or, std::ios::binary);
  if (!file.is_open()) {
    return absl::NotFoundError(absl::StrCat(
        "Failed to open sheet associations file: ", path_or->string()));
  }
  std::ostringstream ss;
  ss << file.rdbuf();
  return Parse(ss.str(), code_root);
}

const SheetAssociationEntry* SheetAssociations::Find(uint16_t sheet_id) const {
  auto it = index_by_sheet_.find(sheet_id);
  if (it == index_by_sheet_.end()) {
    return nullptr;
  }
  return &entries_[it->second];
}

}  // namespace yaze::core
