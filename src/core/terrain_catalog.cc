#include "core/terrain_catalog.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>

#include "absl/strings/str_format.h"

namespace yaze::core {
namespace {
bool Text(const nlohmann::json& j, const char* key) {
  return j.contains(key) && j[key].is_string() &&
         !j[key].get_ref<const std::string&>().empty();
}
absl::Status Invalid(const char* message) {
  return absl::InvalidArgumentError(message);
}

void MergeTags(std::vector<std::string>* dst,
               const std::vector<std::string>& src) {
  for (const auto& tag : src) {
    if (std::find(dst->begin(), dst->end(), tag) == dst->end()) {
      dst->push_back(tag);
    }
  }
}

std::vector<std::string> ReadTags(const nlohmann::json& entry) {
  std::vector<std::string> tags;
  if (!entry.contains("tags") || !entry["tags"].is_array()) {
    return tags;
  }
  for (const auto& tag : entry["tags"]) {
    if (tag.is_string()) {
      tags.push_back(tag.get<std::string>());
    }
  }
  return tags;
}
}  // namespace

absl::StatusOr<TerrainCatalog> TerrainCatalog::Parse(std::string_view text) {
  TerrainCatalog result;
  try {
    auto j = nlohmann::json::parse(text);
    if (!j.is_object() || !j.contains("schema_version") ||
        !j["schema_version"].is_number_integer() || j["schema_version"] != 1 ||
        !Text(j, "game_id") || !j.contains("entries") ||
        !j["entries"].is_array()) {
      return Invalid(
          "Terrain catalog requires schema_version 1, game_id and entries "
          "array");
    }
    std::set<std::string> ids;
    for (const auto& entry : j["entries"]) {
      if (!entry.is_object() || !Text(entry, "id") || !Text(entry, "name") ||
          !Text(entry, "category") || !Text(entry, "review_state") ||
          !entry.contains("bindings") || !entry["bindings"].is_array()) {
        return Invalid(
            "Terrain entry requires id, name, category, review_state and "
            "bindings");
      }
      if (!ids.insert(entry["id"].get<std::string>()).second) {
        return Invalid("Duplicate terrain entry id");
      }
      const auto state = entry["review_state"].get<std::string>();
      if (state != "suggested" && state != "reviewed") {
        return Invalid("Terrain review_state must be suggested or reviewed");
      }
      if (entry.contains("tags")) {
        if (!entry["tags"].is_array())
          return Invalid("Terrain tags must be an array");
        for (const auto& tag : entry["tags"]) {
          if (!tag.is_string())
            return Invalid("Terrain tags must be strings");
        }
      }
      for (const auto& binding : entry["bindings"]) {
        if (!binding.is_object() || !Text(binding, "adapter") ||
            !Text(binding, "definition_fingerprint") ||
            !Text(binding, "profile_fingerprint") ||
            !binding.contains("tile_id") ||
            !binding["tile_id"].is_number_integer() || binding["tile_id"] < 0 ||
            binding["tile_id"] > 0x7fffffff) {
          return Invalid(
              "Terrain binding requires adapter, nonnegative tile_id and exact "
              "fingerprints");
        }
      }
    }
    result.document_ = std::move(j);
  } catch (const nlohmann::json::exception& e) {
    return absl::InvalidArgumentError(std::string("Invalid terrain catalog: ") +
                                      e.what());
  }
  return result;
}

std::vector<nlohmann::json> TerrainCatalog::Resolve(
    std::string_view adapter, int tile_id, std::string_view definition,
    std::string_view profile) const {
  std::vector<nlohmann::json> result;
  for (const auto& entry : document_["entries"]) {
    for (const auto& binding : entry["bindings"]) {
      if (std::string_view(binding["adapter"].get_ref<const std::string&>()) ==
              adapter &&
          binding["tile_id"] == tile_id &&
          std::string_view(binding["definition_fingerprint"]
                               .get_ref<const std::string&>()) == definition &&
          std::string_view(
              binding["profile_fingerprint"].get_ref<const std::string&>()) ==
              profile) {
        result.push_back(entry);
        break;
      }
    }
  }
  return result;
}

std::string TerrainFingerprint(std::string_view bytes) {
  uint64_t hash = 14695981039346656037ULL;
  for (unsigned char byte : bytes) {
    hash ^= byte;
    hash *= 1099511628211ULL;
  }
  std::ostringstream stream;
  stream << "fnv1a64:" << std::hex << std::setfill('0') << std::setw(16)
         << hash;
  return stream.str();
}

absl::StatusOr<TerrainCatalog> TerrainCatalog::LoadFromFile(
    const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot open terrain catalog: %s", path));
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  return Parse(ss.str());
}

std::map<int, TerrainTileAnnotation> TerrainCatalog::IndexByTileId(
    std::string_view adapter) const {
  std::map<int, TerrainTileAnnotation> index;
  if (!document_.contains("entries") || !document_["entries"].is_array()) {
    return index;
  }
  for (const auto& entry : document_["entries"]) {
    if (!entry.is_object() || !entry.contains("bindings") ||
        !entry["bindings"].is_array()) {
      continue;
    }
    TerrainTileAnnotation ann;
    if (Text(entry, "id")) {
      ann.entry_id = entry["id"].get<std::string>();
    }
    if (Text(entry, "name")) {
      ann.name = entry["name"].get<std::string>();
    }
    if (Text(entry, "category")) {
      ann.category = entry["category"].get<std::string>();
    }
    if (Text(entry, "review_state")) {
      ann.review_state = entry["review_state"].get<std::string>();
    }
    ann.tags = ReadTags(entry);
    for (const auto& binding : entry["bindings"]) {
      if (!binding.is_object() || !Text(binding, "adapter") ||
          !binding.contains("tile_id") ||
          !binding["tile_id"].is_number_integer()) {
        continue;
      }
      if (std::string_view(binding["adapter"].get_ref<const std::string&>()) !=
          adapter) {
        continue;
      }
      const int tile_id = binding["tile_id"].get<int>();
      auto it = index.find(tile_id);
      if (it == index.end()) {
        index.emplace(tile_id, ann);
        continue;
      }
      // Prefer reviewed annotations; always merge tags.
      if (it->second.review_state != "reviewed" &&
          ann.review_state == "reviewed") {
        auto merged_tags = it->second.tags;
        it->second = ann;
        MergeTags(&it->second.tags, merged_tags);
      } else {
        MergeTags(&it->second.tags, ann.tags);
        if (it->second.name.empty()) {
          it->second.name = ann.name;
        }
        if (it->second.entry_id.empty()) {
          it->second.entry_id = ann.entry_id;
        }
      }
    }
  }
  return index;
}

absl::Status TerrainCatalog::UpsertTileLabel(
    std::string_view adapter, int tile_id, std::string_view entry_id,
    std::string_view name, std::string_view category,
    std::string_view review_state, const std::vector<std::string>& tags,
    std::string_view definition_fingerprint,
    std::string_view profile_fingerprint) {
  if (tile_id < 0) {
    return Invalid("tile_id must be nonnegative");
  }
  if (entry_id.empty() || name.empty() || category.empty()) {
    return Invalid("entry_id, name, and category are required");
  }
  if (review_state != "suggested" && review_state != "reviewed") {
    return Invalid("review_state must be suggested or reviewed");
  }
  if (!document_.is_object()) {
    document_ = {{"schema_version", 1},
                 {"game_id", "project"},
                 {"entries", nlohmann::json::array()}};
  }
  if (!document_.contains("entries") || !document_["entries"].is_array()) {
    document_["entries"] = nlohmann::json::array();
  }

  const std::string def_fp =
      definition_fingerprint.empty()
          ? absl::StrFormat("inventory-authored:tile-%d", tile_id)
          : std::string(definition_fingerprint);
  const std::string prof_fp = profile_fingerprint.empty()
                                  ? "inventory-authored:unscoped"
                                  : std::string(profile_fingerprint);

  nlohmann::json* target = nullptr;
  for (auto& entry : document_["entries"]) {
    if (entry.is_object() && Text(entry, "id") &&
        entry["id"].get<std::string>() == entry_id) {
      target = &entry;
      break;
    }
  }
  if (target == nullptr) {
    document_["entries"].push_back(nlohmann::json::object());
    target = &document_["entries"].back();
    (*target)["id"] = std::string(entry_id);
    (*target)["bindings"] = nlohmann::json::array();
  }
  (*target)["name"] = std::string(name);
  (*target)["category"] = std::string(category);
  (*target)["review_state"] = std::string(review_state);
  (*target)["tags"] = tags;

  nlohmann::json* binding = nullptr;
  for (auto& b : (*target)["bindings"]) {
    if (b.is_object() && Text(b, "adapter") &&
        std::string_view(b["adapter"].get_ref<const std::string&>()) ==
            adapter &&
        b.contains("tile_id") && b["tile_id"].is_number_integer() &&
        b["tile_id"].get<int>() == tile_id) {
      binding = &b;
      break;
    }
  }
  if (binding == nullptr) {
    (*target)["bindings"].push_back({{"adapter", std::string(adapter)},
                                     {"tile_id", tile_id},
                                     {"definition_fingerprint", def_fp},
                                     {"profile_fingerprint", prof_fp}});
  } else {
    (*binding)["definition_fingerprint"] = def_fp;
    (*binding)["profile_fingerprint"] = prof_fp;
  }
  return absl::OkStatus();
}

absl::Status TerrainCatalog::SaveToFile(const std::string& path) const {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot write terrain catalog: %s", path));
  }
  out << document_.dump(2);
  out << '\n';
  if (!out) {
    return absl::InternalError(
        absl::StrFormat("Failed writing terrain catalog: %s", path));
  }
  return absl::OkStatus();
}
}  // namespace yaze::core
