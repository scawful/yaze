#include "app/editor/overworld/shape_presets.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <system_error>
#include <unordered_set>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/hex.h"
#include "util/macro.h"

namespace yaze::editor {
namespace {

using Json = nlohmann::json;

constexpr size_t kMaxPresetFileBytes = 1024 * 1024;
constexpr size_t kMaxNameBytes = 128;
constexpr size_t kMaxNoteBytes = 256;
constexpr size_t kMaxTagBytes = 32;
constexpr size_t kMaxTagsPerPreset = 16;

absl::Status InvalidPresets(absl::string_view detail) {
  return absl::DataLossError(
      absl::StrCat("Invalid overworld shape presets: ", detail));
}

bool ContainsAsciiCaseInsensitive(absl::string_view haystack,
                                  absl::string_view needle) {
  if (needle.empty())
    return true;
  const std::string h = absl::AsciiStrToLower(haystack);
  const std::string n = absl::AsciiStrToLower(needle);
  return h.find(n) != std::string::npos;
}

std::string WorldLabel(int world) {
  switch (world) {
    case 0:
      return "Light World";
    case 1:
      return "Dark World";
    case 2:
      return "Special World";
    default:
      return absl::StrFormat("World %d", world);
  }
}

std::string Slugify(absl::string_view name) {
  std::string out;
  out.reserve(name.size());
  bool prev_dash = true;
  for (unsigned char ch : name) {
    if (std::isalnum(ch)) {
      out.push_back(static_cast<char>(std::tolower(ch)));
      prev_dash = false;
    } else if (!prev_dash && (ch == ' ' || ch == '-' || ch == '_' ||
                              ch == '/' || ch == '.')) {
      out.push_back('-');
      prev_dash = true;
    }
  }
  while (!out.empty() && out.back() == '-')
    out.pop_back();
  if (out.empty())
    return "preset";
  if (out.size() > 96)
    out.resize(96);
  return out;
}

bool IsIntegerInRange(const Json& value, int low, int high) {
  if (!value.is_number_integer())
    return false;
  if (value.is_number_unsigned()) {
    const auto number = value.get<uint64_t>();
    return (low <= 0 || number >= static_cast<uint64_t>(low)) &&
           number <= static_cast<uint64_t>(high);
  }
  const auto number = value.get<int64_t>();
  return number >= low && number <= high;
}

absl::StatusOr<int> ParseTileCell(const Json& cell) {
  if (cell.is_null())
    return TileBrush::kTransparentTile;
  if (cell.is_number_integer()) {
    if (!IsIntegerInRange(cell, TileBrush::kTransparentTile, 0xFFFF)) {
      return InvalidPresets("Tile16 cell out of range (-1 or 0..0xFFFF)");
    }
    return cell.get<int>();
  }
  if (cell.is_string()) {
    std::string text = std::string(
        absl::StripAsciiWhitespace(cell.get_ref<const std::string&>()));
    if (text == "transparent" || text == "T" || text == "-")
      return TileBrush::kTransparentTile;
    int parsed = 0;
    if (absl::StartsWithIgnoreCase(text, "0x")) {
      if (util::ParseHexString(text.substr(2), &parsed) && parsed >= 0 &&
          parsed <= 0xFFFF) {
        return parsed;
      }
    } else if (absl::SimpleAtoi(text, &parsed) &&
               (parsed == TileBrush::kTransparentTile ||
                (parsed >= 0 && parsed <= 0xFFFF))) {
      return parsed;
    }
  }
  return InvalidPresets("Tile16 cell must be -1, null, or 0..0xFFFF");
}

std::vector<std::string> NormalizeTags(std::vector<std::string> raw) {
  std::vector<std::string> result;
  std::unordered_set<std::string> seen;
  for (auto& tag : raw) {
    std::string trimmed(absl::StripAsciiWhitespace(tag));
    if (trimmed.empty())
      continue;
    if (trimmed.size() > kMaxTagBytes)
      trimmed.resize(kMaxTagBytes);
    const std::string lower = absl::AsciiStrToLower(trimmed);
    if (seen.insert(lower).second)
      result.push_back(std::move(trimmed));
    if (result.size() >= kMaxTagsPerPreset)
      break;
  }
  return result;
}

absl::StatusOr<ShapePreset> ParsePresetObject(const Json& obj) {
  if (!obj.is_object())
    return InvalidPresets("preset entry must be an object");

  ShapePreset preset;
  if (!obj.contains("id") || !obj["id"].is_string())
    return InvalidPresets("preset missing string id");
  preset.id = std::string(
      absl::StripAsciiWhitespace(obj["id"].get_ref<const std::string&>()));
  if (preset.id.empty() || preset.id.size() > kMaxNameBytes)
    return InvalidPresets("preset id must be 1..128 bytes");

  if (!obj.contains("name") || !obj["name"].is_string())
    return InvalidPresets("preset missing string name");
  preset.name = std::string(
      absl::StripAsciiWhitespace(obj["name"].get_ref<const std::string&>()));
  if (preset.name.empty() || preset.name.size() > kMaxNameBytes)
    return InvalidPresets("preset name must be 1..128 bytes");

  if (!obj.contains("width") ||
      !IsIntegerInRange(obj["width"], 1, ShapePreset::kMaxDimension) ||
      !obj.contains("height") ||
      !IsIntegerInRange(obj["height"], 1, ShapePreset::kMaxDimension)) {
    return InvalidPresets("preset width/height must be 1..32");
  }
  preset.width = obj["width"].get<int>();
  preset.height = obj["height"].get<int>();

  if (!obj.contains("tiles") || !obj["tiles"].is_array() ||
      obj["tiles"].size() != static_cast<size_t>(preset.height)) {
    return InvalidPresets("preset tiles rows must match height");
  }
  preset.tiles.reserve(static_cast<size_t>(preset.width) * preset.height);
  for (const auto& row : obj["tiles"]) {
    if (!row.is_array() || row.size() != static_cast<size_t>(preset.width)) {
      return InvalidPresets("preset tile row length must match width");
    }
    for (const auto& cell : row) {
      auto tile_id = ParseTileCell(cell);
      if (!tile_id.ok())
        return tile_id.status();
      preset.tiles.push_back(*tile_id);
    }
  }

  if (obj.contains("tags")) {
    if (!obj["tags"].is_array())
      return InvalidPresets("preset tags must be an array");
    std::vector<std::string> raw_tags;
    raw_tags.reserve(obj["tags"].size());
    for (const auto& tag : obj["tags"]) {
      if (!tag.is_string())
        return InvalidPresets("preset tag must be a string");
      raw_tags.push_back(tag.get<std::string>());
    }
    preset.tags = NormalizeTags(std::move(raw_tags));
  }

  if (obj.contains("compatibility") && !obj["compatibility"].is_null()) {
    const auto& compat = obj["compatibility"];
    if (!compat.is_object())
      return InvalidPresets("compatibility must be an object");
    if (compat.contains("world") && !compat["world"].is_null()) {
      if (!IsIntegerInRange(compat["world"], 0, 2))
        return InvalidPresets("compatibility.world must be 0..2");
      preset.compatibility.world = compat["world"].get<int>();
    }
    if (compat.contains("area_gfx") && !compat["area_gfx"].is_null()) {
      if (compat["area_gfx"].is_number_integer()) {
        if (!IsIntegerInRange(compat["area_gfx"], 0, 0xFF))
          return InvalidPresets("compatibility.area_gfx must be 0..255");
        preset.compatibility.area_gfx = compat["area_gfx"].get<int>();
      } else if (compat["area_gfx"].is_string()) {
        std::string text = std::string(absl::StripAsciiWhitespace(
            compat["area_gfx"].get_ref<const std::string&>()));
        int parsed = -1;
        const bool ok = absl::StartsWithIgnoreCase(text, "0x")
                            ? util::ParseHexString(text.substr(2), &parsed)
                            : absl::SimpleAtoi(text, &parsed);
        if (!ok || parsed < 0 || parsed > 0xFF)
          return InvalidPresets("compatibility.area_gfx must be 0..0xFF");
        preset.compatibility.area_gfx = parsed;
      } else {
        return InvalidPresets("compatibility.area_gfx must be integer or hex");
      }
    }
    if (compat.contains("note") && !compat["note"].is_null()) {
      if (!compat["note"].is_string())
        return InvalidPresets("compatibility.note must be a string");
      preset.compatibility.note = compat["note"].get<std::string>();
      if (preset.compatibility.note.size() > kMaxNoteBytes)
        preset.compatibility.note.resize(kMaxNoteBytes);
    }
  }

  if (!preset.valid())
    return InvalidPresets("preset must contain at least one opaque Tile16");
  return preset;
}

absl::StatusOr<std::optional<std::string>> ReadContents(
    const std::filesystem::path& path) {
  std::error_code error;
  const bool exists = std::filesystem::exists(path, error);
  if (error) {
    return absl::InternalError(
        absl::StrCat("Cannot inspect shape presets: ", error.message()));
  }
  if (!exists)
    return std::optional<std::string>{};
  if (!std::filesystem::is_regular_file(path, error) || error) {
    return absl::FailedPreconditionError(
        "Shape presets path is not a regular file");
  }
  const auto size = std::filesystem::file_size(path, error);
  if (error || size > kMaxPresetFileBytes) {
    return absl::DataLossError("Shape presets file exceeds the 1 MiB limit");
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return absl::PermissionDeniedError("Cannot read shape presets file");
  }
  std::string contents((std::istreambuf_iterator<char>(input)), {});
  if (input.bad()) {
    return absl::InternalError("Failed to read shape presets file");
  }
  return std::optional<std::string>(std::move(contents));
}

size_t ScopeIndex(ShapePresetScope scope) {
  return scope == ShapePresetScope::kProject ? 0u : 1u;
}

}  // namespace

bool ShapePresetCompatibility::Matches(int target_world,
                                       int target_area_gfx) const {
  if (world.has_value() && *world != target_world)
    return false;
  if (area_gfx.has_value() && *area_gfx != target_area_gfx)
    return false;
  return true;
}

std::string ShapePresetCompatibility::Summary() const {
  std::vector<std::string> parts;
  if (world.has_value())
    parts.push_back(WorldLabel(*world));
  if (area_gfx.has_value())
    parts.push_back(absl::StrFormat("area_gfx 0x%02X", *area_gfx));
  if (!note.empty())
    parts.push_back(note);
  return absl::StrJoin(parts, " | ");
}

bool ShapePreset::valid() const {
  if (id.empty() || id.size() > kMaxNameBytes || name.empty() ||
      name.size() > kMaxNameBytes) {
    return false;
  }
  if (width < 1 || width > kMaxDimension || height < 1 ||
      height > kMaxDimension) {
    return false;
  }
  if (tiles.size() != static_cast<size_t>(width) * height) {
    return false;
  }
  return AsBrush().valid();
}

absl::Status ShapePreset::SetCell(int x, int y, int tile_id) {
  if (x < 0 || x >= width || y < 0 || y >= height) {
    return absl::OutOfRangeError("Preset cell coordinates out of range");
  }
  if (!TileBrush::IsTransparent(tile_id) && (tile_id < 0 || tile_id > 0xFFFF)) {
    return absl::InvalidArgumentError("Invalid Tile16 ID for preset cell");
  }
  tiles[y * width + x] = tile_id;
  return absl::OkStatus();
}

absl::Status ShapePreset::ToggleTransparent(int x, int y,
                                            int opaque_fallback_tile) {
  if (x < 0 || x >= width || y < 0 || y >= height) {
    return absl::OutOfRangeError("Preset cell coordinates out of range");
  }
  const int index = y * width + x;
  if (TileBrush::IsTransparent(tiles[index])) {
    if (opaque_fallback_tile < 0 || opaque_fallback_tile > 0xFFFF) {
      return absl::InvalidArgumentError(
          "Restore cell requires a valid opaque Tile16 ID");
    }
    tiles[index] = opaque_fallback_tile;
    return absl::OkStatus();
  }
  const int previous = tiles[index];
  tiles[index] = TileBrush::kTransparentTile;
  if (!AsBrush().HasOpaqueTile()) {
    tiles[index] = previous;
    return absl::FailedPreconditionError(
        "Preset must retain at least one non-transparent tile");
  }
  return absl::OkStatus();
}

int ShapePreset::TransparentCount() const {
  return static_cast<int>(
      std::count_if(tiles.begin(), tiles.end(), TileBrush::IsTransparent));
}

std::vector<int> ShapePreset::UniqueOpaqueTiles() const {
  std::set<int> unique;
  for (int id : tiles) {
    if (!TileBrush::IsTransparent(id) && id >= 0 && id <= 0xFFFF) {
      unique.insert(id);
    }
  }
  return {unique.begin(), unique.end()};
}

TileBrush ShapePreset::AsBrush() const {
  TileBrush brush;
  brush.width = width;
  brush.height = height;
  brush.tile_ids = tiles;
  return brush;
}

absl::StatusOr<std::vector<ShapePreset>> ShapePresetLibrary::ParseList(
    absl::string_view contents) {
  if (contents.size() > kMaxPresetFileBytes) {
    return absl::DataLossError("Shape presets file exceeds the 1 MiB limit");
  }
  const auto root =
      Json::parse(contents.begin(), contents.end(), nullptr, false);
  if (!root.is_object() || !root.contains("version") ||
      !IsIntegerInRange(root["version"], 1, 1) || !root.contains("presets") ||
      !root["presets"].is_array()) {
    return InvalidPresets("root must be version 1 object with presets array");
  }
  if (root["presets"].size() > kMaxPresetsPerScope) {
    return InvalidPresets("preset count exceeds limit (256)");
  }

  std::vector<ShapePreset> parsed;
  parsed.reserve(root["presets"].size());
  std::unordered_set<std::string> seen_ids;
  for (const auto& entry : root["presets"]) {
    auto preset = ParsePresetObject(entry);
    if (!preset.ok())
      return preset.status();
    if (!seen_ids.insert(preset->id).second) {
      return InvalidPresets(
          absl::StrCat("duplicate preset id '", preset->id, "'"));
    }
    parsed.push_back(std::move(*preset));
  }
  return parsed;
}

std::string ShapePresetLibrary::SerializeList(
    const std::vector<ShapePreset>& presets) {
  Json root = {{"version", 1}, {"presets", Json::array()}};
  for (const auto& preset : presets) {
    Json rows = Json::array();
    for (int y = 0; y < preset.height; ++y) {
      Json row = Json::array();
      for (int x = 0; x < preset.width; ++x) {
        row.push_back(preset.at(x, y));
      }
      rows.push_back(std::move(row));
    }
    Json entry = {
        {"id", preset.id},          {"name", preset.name},
        {"width", preset.width},    {"height", preset.height},
        {"tiles", std::move(rows)}, {"tags", preset.tags},
    };
    if (!preset.compatibility.empty()) {
      Json compat = Json::object();
      if (preset.compatibility.world.has_value())
        compat["world"] = *preset.compatibility.world;
      if (preset.compatibility.area_gfx.has_value())
        compat["area_gfx"] = *preset.compatibility.area_gfx;
      if (!preset.compatibility.note.empty())
        compat["note"] = preset.compatibility.note;
      entry["compatibility"] = std::move(compat);
    }
    root["presets"].push_back(std::move(entry));
  }
  return root.dump(2) + '\n';
}

absl::StatusOr<ShapePreset> ShapePresetLibrary::MakeFromBrush(
    const TileBrush& brush, absl::string_view name,
    std::vector<std::string> tags, ShapePresetCompatibility compatibility,
    std::optional<int> mask_tile_id, absl::string_view id) {
  if (!brush.valid() || brush.width > ShapePreset::kMaxDimension ||
      brush.height > ShapePreset::kMaxDimension) {
    return absl::InvalidArgumentError(
        "Capture a valid brush up to 32 by 32 tiles");
  }
  const std::string trimmed_name(absl::StripAsciiWhitespace(name));
  if (trimmed_name.empty() || trimmed_name.size() > kMaxNameBytes) {
    return absl::InvalidArgumentError(
        "Preset name must contain 1 to 128 characters");
  }

  ShapePreset preset;
  preset.id = std::string(absl::StripAsciiWhitespace(id));
  preset.name = trimmed_name;
  preset.width = brush.width;
  preset.height = brush.height;
  preset.tiles = brush.tile_ids;
  if (mask_tile_id.has_value()) {
    for (int& cell : preset.tiles) {
      if (cell == *mask_tile_id)
        cell = TileBrush::kTransparentTile;
    }
  }
  preset.tags = NormalizeTags(std::move(tags));
  preset.compatibility = std::move(compatibility);
  if (preset.compatibility.note.size() > kMaxNoteBytes) {
    preset.compatibility.note.resize(kMaxNoteBytes);
  }
  if (!preset.AsBrush().valid()) {
    return absl::InvalidArgumentError(
        "Preset must retain at least one non-transparent tile");
  }
  return preset;
}

std::vector<std::string> ShapePresetLibrary::ParseTagsCsv(
    absl::string_view csv) {
  std::vector<std::string> raw;
  for (absl::string_view token : absl::StrSplit(csv, ',')) {
    raw.emplace_back(token);
  }
  return NormalizeTags(std::move(raw));
}

std::string ShapePresetLibrary::JoinTagsCsv(
    const std::vector<std::string>& tags) {
  return absl::StrJoin(tags, ", ");
}

ShapePresetLibraryState ShapePresetLibrary::state() const {
  return {stores_[0].presets, stores_[1].presets};
}

void ShapePresetLibrary::Restore(const ShapePresetLibraryState& state) {
  if (stores_[0].presets != state.project_presets) {
    stores_[0].presets = state.project_presets;
    if (!stores_[0].path.empty())
      stores_[0].dirty = true;
  }
  if (stores_[1].presets != state.global_presets) {
    stores_[1].presets = state.global_presets;
    if (!stores_[1].path.empty())
      stores_[1].dirty = true;
  }
}

const std::vector<ShapePreset>& ShapePresetLibrary::presets(
    ShapePresetScope scope) const {
  return Store(scope).presets;
}

const ShapePreset* ShapePresetLibrary::Find(ShapePresetScope scope,
                                            absl::string_view id) const {
  for (const auto& preset : Store(scope).presets) {
    if (preset.id == id)
      return &preset;
  }
  return nullptr;
}

absl::Status ShapePresetLibrary::LoadScope(ShapePresetScope scope,
                                           const std::filesystem::path& path) {
  auto& store = Store(scope);
  store.file_loaded = false;
  store.path = path;
  store.dirty = false;
  store.save_status = absl::OkStatus();

  if (path.empty()) {
    store.presets.clear();
    store.saved_contents.reset();
    store.load_status = absl::OkStatus();
    return absl::OkStatus();
  }

  const auto contents = ReadContents(path);
  if (!contents.ok()) {
    store.load_status = contents.status();
    return store.load_status;
  }
  if (*contents) {
    const auto parsed = ParseList(**contents);
    if (!parsed.ok()) {
      store.load_status = parsed.status();
      return store.load_status;
    }
    store.presets = *parsed;
  } else {
    store.presets.clear();
  }
  store.saved_contents = *contents;
  store.file_loaded = true;
  store.load_status = absl::OkStatus();
  return absl::OkStatus();
}

absl::Status ShapePresetLibrary::SaveScope(ShapePresetScope scope) {
  auto& store = Store(scope);
  if (store.path.empty()) {
    store.save_status = absl::FailedPreconditionError(
        "No destination file configured for shape presets");
    return store.save_status;
  }
  if (!store.file_loaded) {
    store.save_status = absl::FailedPreconditionError(
        "Shape presets file was not loaded safely; preserve and repair first");
    return store.save_status;
  }
#ifndef __EMSCRIPTEN__
  auto lock = core::AcquireSourceArtifactPublicationLock(
      {std::filesystem::absolute(store.path)});
  if (!lock.ok()) {
    store.save_status = lock.status();
    return store.save_status;
  }
#endif
  const auto contents = ReadContents(store.path);
  if (!contents.ok()) {
    store.save_status = contents.status();
    return store.save_status;
  }
  if (*contents != store.saved_contents) {
    store.save_status = absl::AbortedError(
        "Shape presets file changed on disk; unsaved changes retained");
    return store.save_status;
  }
  const std::string serialized = SerializeList(store.presets);
#ifndef __EMSCRIPTEN__
  const auto status = project::WriteProjectFileAtomically(
      store.path.string(), serialized, contents->has_value());
#else
  std::ofstream output(store.path, std::ios::binary | std::ios::trunc);
  output << serialized;
  output.flush();
  const auto status = output.good()
                          ? absl::OkStatus()
                          : absl::InternalError("Cannot save shape presets");
#endif
  if (!status.ok()) {
    store.save_status = status;
    return store.save_status;
  }
  store.saved_contents = serialized;
  store.dirty = false;
  store.save_status = absl::OkStatus();
  return absl::OkStatus();
}

absl::Status ShapePresetLibrary::FlushDirty() {
  for (ShapePresetScope scope :
       {ShapePresetScope::kProject, ShapePresetScope::kGlobal}) {
    auto& store = Store(scope);
    if (store.dirty && !store.path.empty()) {
      RETURN_IF_ERROR(SaveScope(scope));
    }
  }
  return absl::OkStatus();
}

void ShapePresetLibrary::ClearScope(ShapePresetScope scope) {
  Store(scope) = ScopeStore{};
}

bool ShapePresetLibrary::has_path(ShapePresetScope scope) const {
  return !Store(scope).path.empty();
}

const std::filesystem::path& ShapePresetLibrary::path(
    ShapePresetScope scope) const {
  return Store(scope).path;
}

bool ShapePresetLibrary::dirty(ShapePresetScope scope) const {
  return Store(scope).dirty;
}

bool ShapePresetLibrary::any_dirty() const {
  return stores_[0].dirty || stores_[1].dirty;
}

const absl::Status& ShapePresetLibrary::load_status(
    ShapePresetScope scope) const {
  return Store(scope).load_status;
}

const absl::Status& ShapePresetLibrary::save_status(
    ShapePresetScope scope) const {
  return Store(scope).save_status;
}

absl::StatusOr<std::string> ShapePresetLibrary::Upsert(ShapePresetScope scope,
                                                       ShapePreset preset) {
  auto& store = Store(scope);
  if (preset.id.empty()) {
    preset.id = MakeUniqueId(scope, preset.name);
  }
  preset.tags = NormalizeTags(std::move(preset.tags));
  if (!preset.valid()) {
    return absl::InvalidArgumentError("Shape preset is invalid");
  }
  for (auto& existing : store.presets) {
    if (existing.id == preset.id) {
      existing = std::move(preset);
      store.dirty = true;
      store.save_status = absl::OkStatus();
      return existing.id;
    }
  }
  if (store.presets.size() >= kMaxPresetsPerScope) {
    return absl::ResourceExhaustedError(
        "Shape preset library is full (256 presets per scope)");
  }
  const std::string assigned_id = preset.id;
  store.presets.push_back(std::move(preset));
  store.dirty = true;
  store.save_status = absl::OkStatus();
  return assigned_id;
}

absl::Status ShapePresetLibrary::Remove(ShapePresetScope scope,
                                        absl::string_view id) {
  auto& store = Store(scope);
  const size_t before = store.presets.size();
  store.presets.erase(std::remove_if(store.presets.begin(), store.presets.end(),
                                     [id](const ShapePreset& preset) {
                                       return preset.id == id;
                                     }),
                      store.presets.end());
  if (store.presets.size() == before) {
    return absl::NotFoundError("Shape preset not found");
  }
  store.dirty = true;
  store.save_status = absl::OkStatus();
  return absl::OkStatus();
}

absl::StatusOr<std::string> ShapePresetLibrary::Duplicate(
    ShapePresetScope scope, absl::string_view id) {
  const ShapePreset* source = Find(scope, id);
  if (!source)
    return absl::NotFoundError("Shape preset not found");
  ShapePreset copy = *source;
  copy.name = copy.name.substr(0, kMaxNameBytes - 5) + " copy";
  copy.id = MakeUniqueId(scope, copy.name);
  return Upsert(scope, std::move(copy));
}

absl::StatusOr<std::string> ShapePresetLibrary::TransferScope(
    ShapePresetScope from_scope, absl::string_view id,
    ShapePresetScope to_scope, bool remove_source) {
  if (from_scope == to_scope) {
    return absl::InvalidArgumentError("Source and destination scopes match");
  }
  const ShapePreset* source = Find(from_scope, id);
  if (!source)
    return absl::NotFoundError("Shape preset not found");
  ShapePreset copy = *source;
  if (Find(to_scope, copy.id) != nullptr) {
    copy.id = MakeUniqueId(to_scope, copy.name);
  }
  ASSIGN_OR_RETURN(const std::string new_id, Upsert(to_scope, std::move(copy)));
  if (remove_source) {
    RETURN_IF_ERROR(Remove(from_scope, id));
  }
  return new_id;
}

std::vector<ShapePresetEntryRef> ShapePresetLibrary::Filtered(
    std::optional<ShapePresetScope> scope_filter, absl::string_view tag_filter,
    absl::string_view query) const {
  std::vector<ShapePresetEntryRef> result;
  const std::string trimmed_tag(absl::StripAsciiWhitespace(tag_filter));
  const std::string trimmed_query(absl::StripAsciiWhitespace(query));

  const auto append_scope = [&](ShapePresetScope scope) {
    if (scope_filter.has_value() && *scope_filter != scope)
      return;
    for (const auto& preset : Store(scope).presets) {
      if (!trimmed_tag.empty()) {
        const bool has_tag = std::any_of(
            preset.tags.begin(), preset.tags.end(), [&](const std::string& t) {
              return absl::EqualsIgnoreCase(t, trimmed_tag);
            });
        if (!has_tag)
          continue;
      }
      if (!trimmed_query.empty()) {
        bool matches =
            ContainsAsciiCaseInsensitive(preset.name, trimmed_query) ||
            ContainsAsciiCaseInsensitive(preset.compatibility.note,
                                         trimmed_query);
        if (!matches) {
          matches = std::any_of(preset.tags.begin(), preset.tags.end(),
                                [&](const std::string& tag) {
                                  return ContainsAsciiCaseInsensitive(
                                      tag, trimmed_query);
                                });
        }
        if (!matches)
          continue;
      }
      result.push_back({scope, &preset});
    }
  };
  append_scope(ShapePresetScope::kProject);
  append_scope(ShapePresetScope::kGlobal);
  return result;
}

std::vector<std::string> ShapePresetLibrary::CollectTags(
    std::optional<ShapePresetScope> scope_filter) const {
  std::set<std::string> unique_tags;
  for (ShapePresetScope scope :
       {ShapePresetScope::kProject, ShapePresetScope::kGlobal}) {
    if (scope_filter.has_value() && *scope_filter != scope)
      continue;
    for (const auto& preset : Store(scope).presets) {
      for (const auto& tag : preset.tags)
        unique_tags.insert(absl::AsciiStrToLower(tag));
    }
  }
  return {unique_tags.begin(), unique_tags.end()};
}

ShapePresetLibrary::ScopeStore& ShapePresetLibrary::Store(
    ShapePresetScope scope) {
  return stores_[ScopeIndex(scope)];
}

const ShapePresetLibrary::ScopeStore& ShapePresetLibrary::Store(
    ShapePresetScope scope) const {
  return stores_[ScopeIndex(scope)];
}

std::string ShapePresetLibrary::MakeUniqueId(
    ShapePresetScope scope, absl::string_view seed_name) const {
  const std::string base = Slugify(seed_name);
  if (Find(scope, base) == nullptr)
    return base;
  for (int suffix = 2; suffix < 10000; ++suffix) {
    const std::string candidate = absl::StrCat(base, "-", suffix);
    if (Find(scope, candidate) == nullptr)
      return candidate;
  }
  return absl::StrCat(base, "-", Store(scope).presets.size() + 1);
}

}  // namespace yaze::editor
