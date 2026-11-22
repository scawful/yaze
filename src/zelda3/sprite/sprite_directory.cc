#include "zelda3/sprite/sprite_directory.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <system_error>

#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"
#include "zelda3/sprite/sprite.h"

namespace yaze::zelda3 {
namespace {

constexpr size_t kMaxDocumentBytes = 4 * 1024 * 1024;

std::string StringField(const nlohmann::json& object, const char* key) {
  if (!object.is_object() || !object.contains(key))
    return {};
  const auto& value = object[key];
  return value.is_string() ? value.get<std::string>() : std::string{};
}

std::vector<std::string> StringList(const nlohmann::json& object,
                                    const char* key) {
  std::vector<std::string> out;
  if (!object.is_object() || !object.contains(key) || !object[key].is_array())
    return out;
  for (const auto& value : object[key]) {
    if (value.is_string())
      out.push_back(value.get<std::string>());
  }
  return out;
}

// Accepts "0x73", "$73", "73" (hex) and plain JSON integers.
bool ParseHexId(const nlohmann::json& value, int* out) {
  if (value.is_number_integer()) {
    *out = value.get<int>();
    return true;
  }
  if (!value.is_string())
    return false;
  std::string_view text = value.get_ref<const std::string&>();
  if (text.rfind("0x", 0) == 0 || text.rfind("0X", 0) == 0) {
    text.remove_prefix(2);
  } else if (!text.empty() && text[0] == '$') {
    text.remove_prefix(1);
  }
  const std::string digits(text);
  if (digits.empty())
    return false;
  char* end = nullptr;
  const long id = std::strtol(digits.c_str(), &end, 16);
  if (end == nullptr || *end != '\0' || id < 0)
    return false;
  *out = static_cast<int>(id);
  return true;
}

bool ParseHexKey(std::string_view key, int* out) {
  return ParseHexId(nlohmann::json(std::string(key)), out);
}

absl::StatusOr<std::string> ReadSmallFile(const std::filesystem::path& path) {
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);
  if (!error && size > kMaxDocumentBytes) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s is larger than %d bytes", path.filename().string(),
                        static_cast<int>(kMaxDocumentBytes)));
  }
  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Cannot read %s", path.string()));
  }
  return std::string((std::istreambuf_iterator<char>(input)),
                     std::istreambuf_iterator<char>());
}

std::string ToLower(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return out;
}

}  // namespace

const char* SpriteIdStatusName(SpriteIdStatus status) {
  switch (status) {
    case SpriteIdStatus::kVanilla:
      return "Vanilla";
    case SpriteIdStatus::kOverridden:
      return "Overridden";
    case SpriteIdStatus::kNew:
      return "New";
  }
  return "Vanilla";
}

std::string SpriteDirectoryEntry::DisplayName() const {
  if (!project_name.empty())
    return project_name;
  if (!vanilla_name.empty())
    return vanilla_name;
  return "Unused";
}

absl::StatusOr<std::map<int, SpriteDirectoryEntry>> ParseProjectSpriteCatalog(
    std::string_view json_text) {
  nlohmann::json json =
      nlohmann::json::parse(json_text.begin(), json_text.end(), nullptr,
                            /*allow_exceptions=*/false);
  if (json.is_discarded() || !json.is_object()) {
    return absl::InvalidArgumentError("The sprite catalog is not JSON");
  }
  const std::string format = StringField(json, "format");
  if (format != "oracle_sprite_catalog_v1") {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unknown sprite catalog format \"%s\"; expected "
                        "\"oracle_sprite_catalog_v1\"",
                        format));
  }
  std::map<int, SpriteDirectoryEntry> entries;
  if (!json.contains("sprites"))
    return entries;
  const auto& sprites = json["sprites"];
  if (!sprites.is_object()) {
    return absl::InvalidArgumentError(
        "The sprite catalog \"sprites\" must be an object keyed by ID");
  }
  for (const auto& [key, sprite] : sprites.items()) {
    int id = -1;
    // Prefer the decimal field; fall back to the "$03" key.
    bool has_id = false;
    if (sprite.is_object() && sprite.contains("id_dec") &&
        sprite["id_dec"].is_number_integer()) {
      id = sprite["id_dec"].get<int>();
      has_id = true;
    } else {
      has_id = ParseHexKey(key, &id);
    }
    if (!has_id || id < 0 || id > 0xFF || !sprite.is_object()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "The sprite catalog has a bad entry \"%s\"; keys are IDs $00-$FF",
          key));
    }
    SpriteDirectoryEntry entry;
    entry.id = id;
    entry.status = SpriteIdStatus::kOverridden;
    entry.project_name = StringField(sprite, "yaze_label");
    if (entry.project_name.empty())
      entry.project_name = StringField(sprite, "primary_name");
    entry.group = StringField(sprite, "group");
    entry.source_paths = StringList(sprite, "paths");
    entry.asm_names = StringList(sprite, "asm_names");
    if (sprite.contains("variants") && sprite["variants"].is_array()) {
      for (const auto& variant : sprite["variants"]) {
        if (!variant.is_object())
          continue;
        SpriteDirectoryVariant out;
        out.subtype = variant.contains("subtype") &&
                              variant["subtype"].is_number_integer()
                          ? variant["subtype"].get<int>()
                          : 0;
        out.label = StringField(variant, "display_label");
        if (out.label.empty())
          out.label = StringField(variant, "name");
        out.subtype_const = StringField(variant, "subtype_const");
        out.world_scope = StringField(variant, "world_scope");
        out.room_scope = StringField(variant, "room_scope");
        out.notes = StringField(variant, "notes");
        out.placement_notes = StringField(variant, "placement_notes");
        entry.variants.push_back(std::move(out));
      }
    }
    entries[id] = std::move(entry);
  }
  return entries;
}

absl::StatusOr<std::map<int, SpriteDirectoryEntry>> LoadProjectSpriteCatalog(
    const std::filesystem::path& path) {
  std::error_code error;
  if (path.empty() || !std::filesystem::exists(path, error))
    return std::map<int, SpriteDirectoryEntry>{};
  auto text = ReadSmallFile(path);
  if (!text.ok())
    return text.status();
  auto entries = ParseProjectSpriteCatalog(*text);
  if (!entries.ok()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s: %s", path.filename().string(), entries.status().message()));
  }
  return entries;
}

std::string CleanVanillaSpriteName(std::string_view raw_name) {
  std::string_view name = raw_name;
  // Rows look like "0B Chicken"; drop the two hex digits and the space.
  if (name.size() >= 2 && std::isxdigit(static_cast<unsigned char>(name[0])) &&
      std::isxdigit(static_cast<unsigned char>(name[1]))) {
    name.remove_prefix(2);
    while (!name.empty() && name.front() == ' ')
      name.remove_prefix(1);
  }
  std::string out(name);
  const auto open = std::count(out.begin(), out.end(), '(');
  const auto close = std::count(out.begin(), out.end(), ')');
  for (auto i = close; i < open; ++i)
    out.push_back(')');
  return out;
}

bool IsUnusedVanillaSpriteName(std::string_view clean_name) {
  if (clean_name.empty())
    return true;
  return ToLower(clean_name).find("unused") != std::string::npos;
}

std::vector<SpriteDirectoryEntry> BuildSpriteDirectory(
    const std::array<std::string, 256>& vanilla_names,
    const std::map<int, SpriteDirectoryEntry>& project_entries) {
  std::vector<SpriteDirectoryEntry> out;
  out.reserve(256);
  for (int id = 0; id < 256; ++id) {
    SpriteDirectoryEntry entry;
    const auto found = project_entries.find(id);
    if (found != project_entries.end())
      entry = found->second;
    entry.id = id;
    entry.vanilla_name = CleanVanillaSpriteName(vanilla_names[id]);
    if (found == project_entries.end()) {
      entry.status = SpriteIdStatus::kVanilla;
    } else {
      entry.status = IsUnusedVanillaSpriteName(entry.vanilla_name)
                         ? SpriteIdStatus::kNew
                         : SpriteIdStatus::kOverridden;
    }
    out.push_back(std::move(entry));
  }
  return out;
}

std::vector<SpriteDirectoryEntry> BuildSpriteDirectory(
    const std::map<int, SpriteDirectoryEntry>& project_entries) {
  std::array<std::string, 256> names;
  for (int id = 0; id < 256; ++id)
    names[id] = kSpriteDefaultNames[id];
  return BuildSpriteDirectory(names, project_entries);
}

std::vector<SpriteDirectoryEntry> LoadSpriteDirectoryForCodeRoot(
    const std::filesystem::path& code_root, std::string* problem) {
  if (problem != nullptr)
    problem->clear();
  if (code_root.empty())
    return BuildSpriteDirectory({});
  auto project =
      LoadProjectSpriteCatalog(code_root / kProjectSpriteCatalogPath);
  if (!project.ok()) {
    if (problem != nullptr)
      *problem = std::string(project.status().message());
    return BuildSpriteDirectory({});
  }
  return BuildSpriteDirectory(*project);
}

// ---------------------------------------------------------------------------

const char* SpriteIdeaKindName(SpriteIdeaKind kind) {
  switch (kind) {
    case SpriteIdeaKind::kHintNpc:
      return "hint";
    case SpriteIdeaKind::kQuestNpc:
      return "quest";
    case SpriteIdeaKind::kOther:
      return "other";
  }
  return "other";
}

const char* SpriteIdeaKindLabel(SpriteIdeaKind kind) {
  switch (kind) {
    case SpriteIdeaKind::kHintNpc:
      return "Hint NPC";
    case SpriteIdeaKind::kQuestNpc:
      return "Small quest NPC";
    case SpriteIdeaKind::kOther:
      return "Other";
  }
  return "Other";
}

absl::StatusOr<SpriteNotesMap> ParseSpriteNotes(std::string_view json_text) {
  nlohmann::json json =
      nlohmann::json::parse(json_text.begin(), json_text.end(), nullptr,
                            /*allow_exceptions=*/false);
  if (json.is_discarded() || !json.is_object()) {
    return absl::InvalidArgumentError("sprite_notes.json is not a JSON object");
  }
  SpriteNotesMap notes;
  if (!json.contains("sprites"))
    return notes;
  const auto& sprites = json["sprites"];
  if (!sprites.is_object()) {
    return absl::InvalidArgumentError(
        "sprite_notes.json \"sprites\" must be an object");
  }
  for (const auto& [key, value] : sprites.items()) {
    int id = -1;
    if (!ParseHexKey(key, &id) || id < 0 || id > 0xFF || !value.is_object()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "sprite_notes.json has a bad entry \"%s\"; keys are sprite IDs "
          "such as \"0x73\"",
          key));
    }
    SpriteNotes entry;
    entry.note = StringField(value, "note");
    if (value.contains("ideas")) {
      if (!value["ideas"].is_array()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "sprite_notes.json \"%s\".ideas must be a list", key));
      }
      for (const auto& idea_json : value["ideas"]) {
        if (!idea_json.is_object())
          continue;
        SpriteIdea idea;
        const std::string kind = StringField(idea_json, "kind");
        idea.kind = kind == "hint"    ? SpriteIdeaKind::kHintNpc
                    : kind == "quest" ? SpriteIdeaKind::kQuestNpc
                                      : SpriteIdeaKind::kOther;
        idea.title = StringField(idea_json, "title");
        idea.text = StringField(idea_json, "text");
        idea.author = StringField(idea_json, "author");
        if (idea_json.contains("message_id")) {
          int message_id = -1;
          if (ParseHexId(idea_json["message_id"], &message_id))
            idea.message_id = message_id;
        }
        entry.ideas.push_back(std::move(idea));
      }
    }
    if (!entry.empty())
      notes[id] = std::move(entry);
  }
  return notes;
}

std::string SerializeSpriteNotes(const SpriteNotesMap& notes) {
  nlohmann::ordered_json json;
  json["format"] = "yaze-sprite-notes";
  json["version"] = 1;
  json["sprites"] = nlohmann::ordered_json::object();
  for (const auto& [id, entry] : notes) {
    if (entry.empty())
      continue;
    nlohmann::ordered_json out = nlohmann::ordered_json::object();
    if (!entry.note.empty())
      out["note"] = entry.note;
    if (!entry.ideas.empty()) {
      out["ideas"] = nlohmann::ordered_json::array();
      for (const auto& idea : entry.ideas) {
        nlohmann::ordered_json idea_json;
        idea_json["kind"] = SpriteIdeaKindName(idea.kind);
        idea_json["title"] = idea.title;
        idea_json["text"] = idea.text;
        if (!idea.author.empty())
          idea_json["author"] = idea.author;
        if (idea.message_id >= 0)
          idea_json["message_id"] = absl::StrFormat("0x%04X", idea.message_id);
        out["ideas"].push_back(std::move(idea_json));
      }
    }
    json["sprites"][absl::StrFormat("0x%02X", id)] = std::move(out);
  }
  return json.dump(2) + "\n";
}

absl::StatusOr<SpriteNotesMap> LoadSpriteNotesFile(
    const std::filesystem::path& path) {
  std::error_code error;
  if (!std::filesystem::exists(path, error))
    return SpriteNotesMap{};
  auto text = ReadSmallFile(path);
  if (!text.ok())
    return text.status();
  auto notes = ParseSpriteNotes(*text);
  if (!notes.ok()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s: %s", path.filename().string(), notes.status().message()));
  }
  return notes;
}

absl::Status SaveSpriteNotesFile(const std::filesystem::path& path,
                                 const SpriteNotesMap& notes) {
  std::error_code error;
  std::filesystem::path temp = path;
  temp += ".tmp";
  {
    std::ofstream output(temp, std::ios::binary | std::ios::trunc);
    if (!output.is_open()) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot write %s", temp.string()));
    }
    output << SerializeSpriteNotes(notes);
    output.flush();
    if (!output.good()) {
      output.close();
      std::filesystem::remove(temp, error);
      return absl::DataLossError(
          absl::StrFormat("Cannot finish writing %s", temp.string()));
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

}  // namespace yaze::zelda3
